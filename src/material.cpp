// SPDX-License-Identifier: GPL-2.0-or-later
// dwmx glass material. Effect graph (all on DWM's own compositor, sampled from what is behind the window):
//
//   backdrop -> GaussianBlur(quality, hard edges) -> Saturation -> luminosity lift (ColorMatrix)
//            -> SourceOver tint (Flood) -> SourceOver grain (tiled noise surface, Opacity)
//
// The effect description objects below are our own implementation of IGraphicsEffectD2D1Interop
// (what Win2D provides for apps), so the dll needs nothing but the OS.
#include <unknwn.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Effects.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.UI.Composition.h>
#include <windows.foundation.h>
#include <windows.graphics.effects.interop.h>
#include <windows.ui.composition.interop.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <initguid.h>
#include <d2d1effects.h>
#include <d2d1effects_1.h>
#include <d2d1effects_2.h>
#include <atomic>
#include <map>
#include <random>
#include <vector>
#include "material.h"

namespace wuc = winrt::Windows::UI::Composition;
namespace wf = winrt::Windows::Foundation;
namespace wge = winrt::Windows::Graphics::Effects;
using ABI::Windows::Graphics::Effects::IGraphicsEffectD2D1Interop;
using ABI::Windows::Graphics::Effects::GRAPHICS_EFFECT_PROPERTY_MAPPING;

static std::atomic<long> g_live;

namespace {

struct Effect : winrt::implements<Effect, wge::IGraphicsEffect, wge::IGraphicsEffectSource, IGraphicsEffectD2D1Interop> {
    GUID clsid;
    std::vector<wf::IInspectable> props;
    std::vector<wge::IGraphicsEffectSource> sources;
    winrt::hstring name;

    Effect(const GUID& id) : clsid(id) { ++g_live; }
    ~Effect() { --g_live; }

    winrt::hstring Name() { return name; }
    void Name(const winrt::hstring& n) { name = n; }

    HRESULT __stdcall GetEffectId(GUID* id) noexcept override { *id = clsid; return S_OK; }
    HRESULT __stdcall GetNamedPropertyMapping(LPCWSTR, UINT*, GRAPHICS_EFFECT_PROPERTY_MAPPING*) noexcept override { return E_INVALIDARG; }
    HRESULT __stdcall GetPropertyCount(UINT* n) noexcept override { *n = (UINT)props.size(); return S_OK; }
    HRESULT __stdcall GetProperty(UINT i, ABI::Windows::Foundation::IPropertyValue** v) noexcept override {
        if (i >= props.size()) return E_INVALIDARG;
        return ((::IUnknown*)winrt::get_abi(props[i]))->QueryInterface(__uuidof(ABI::Windows::Foundation::IPropertyValue), (void**)v);
    }
    HRESULT __stdcall GetSource(UINT i, ABI::Windows::Graphics::Effects::IGraphicsEffectSource** s) noexcept override {
        if (i >= sources.size()) return E_INVALIDARG;
        return ((::IUnknown*)winrt::get_abi(sources[i]))->QueryInterface(__uuidof(ABI::Windows::Graphics::Effects::IGraphicsEffectSource), (void**)s);
    }
    HRESULT __stdcall GetSourceCount(UINT* n) noexcept override { *n = (UINT)sources.size(); return S_OK; }
};

wf::IInspectable F(float v) { return wf::PropertyValue::CreateSingle(v); }
wf::IInspectable U(uint32_t v) { return wf::PropertyValue::CreateUInt32(v); }
wf::IInspectable B(bool v) { return wf::PropertyValue::CreateBoolean(v); }
wf::IInspectable Arr(std::initializer_list<float> v) { return wf::PropertyValue::CreateSingleArray(winrt::array_view<const float>(v.begin(), v.end())); }

wge::IGraphicsEffectSource Make(const GUID& id, std::initializer_list<wf::IInspectable> props, std::initializer_list<wge::IGraphicsEffectSource> srcs) {
    auto e = winrt::make_self<Effect>(id);
    e->props = props;
    e->sources = srcs;
    return e.as<wge::IGraphicsEffectSource>();
}

wge::IGraphicsEffectSource Param(const wchar_t* name) {
    return wuc::CompositionEffectSourceParameter(name);
}

float Ch(DWORD argb, int shift) { return ((argb >> shift) & 255) / 255.f; }

// ---- grain surface ----
struct Grain {
    winrt::com_ptr<ID3D11Device> d3d;
    winrt::com_ptr<ID2D1Device> d2d;
    wuc::CompositionGraphicsDevice device{ nullptr };
    wuc::CompositionSurfaceBrush brush{ nullptr };
};

wuc::CompositionSurfaceBrush MakeGrain(const wuc::Compositor& comp, Grain& g) {
    if (g.brush) return g.brush;
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION, g.d3d.put(), nullptr, nullptr)) &&
        FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION, g.d3d.put(), nullptr, nullptr)))
        return nullptr;
    winrt::com_ptr<ID2D1Factory1> fac;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), fac.put_void()))) return nullptr;
    auto dxgi = g.d3d.as<IDXGIDevice>();
    if (FAILED(fac->CreateDevice(dxgi.get(), g.d2d.put()))) return nullptr;
    auto interop = comp.as<ABI::Windows::UI::Composition::ICompositorInterop>();
    winrt::com_ptr<ABI::Windows::UI::Composition::ICompositionGraphicsDevice> dev;
    if (FAILED(interop->CreateGraphicsDevice(g.d2d.get(), dev.put()))) return nullptr;
    g.device = dev.as<wuc::CompositionGraphicsDevice>();

    const int N = 128;
    auto surface = g.device.CreateDrawingSurface({ (float)N, (float)N },
        winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized,
        winrt::Windows::Graphics::DirectX::DirectXAlphaMode::Premultiplied);
    auto si = surface.as<ABI::Windows::UI::Composition::ICompositionDrawingSurfaceInterop>();
    winrt::com_ptr<ID2D1DeviceContext> dc;
    POINT off{};
    if (FAILED(si->BeginDraw(nullptr, __uuidof(ID2D1DeviceContext), dc.put_void(), &off))) return nullptr;
    // Neutral-gray noise: lighter and darker than mid gray, so it reads as grain, not as a brightness shift.
    std::vector<uint32_t> px(N * N);
    std::mt19937 rng(1234);
    for (auto& p : px) { uint32_t v = 96 + rng() % 64; p = 0xFF000000u | (v << 16) | (v << 8) | v; }
    winrt::com_ptr<ID2D1Bitmap1> bmp;
    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    HRESULT hr = dc->CreateBitmap({ (UINT)N, (UINT)N }, px.data(), N * 4, bp, bmp.put());
    if (SUCCEEDED(hr)) dc->DrawBitmap(bmp.get(), D2D1::RectF((float)off.x, (float)off.y, (float)off.x + N, (float)off.y + N));
    si->EndDraw();
    if (FAILED(hr)) return nullptr;
    g.brush = comp.CreateSurfaceBrush(surface);
    g.brush.Stretch(wuc::CompositionStretch::None);
    return g.brush;
}

struct Entry {
    bool dark;
    MaterialParams p;
    wuc::CompositionEffectBrush brush{ nullptr };
};

struct Cache {
    wuc::Compositor comp{ nullptr };
    wuc::CompositionBackdropBrush backdrop{ nullptr };
    Grain grain;
    std::vector<Entry> entries;
} *g_cache;

wuc::CompositionEffectBrush Build(Cache& c, bool dark, const MaterialParams& p) {
    auto blur = Make(CLSID_D2D1GaussianBlur, { F(p.blur), U(D2D1_GAUSSIANBLUR_OPTIMIZATION_QUALITY), U(D2D1_BORDER_MODE_HARD) }, { Param(L"backdrop") });
    auto sat = Make(CLSID_D2D1Saturation, { F(p.saturation) }, { blur });
    float l = p.luminosity, base = dark ? 0.06f : 0.97f, k = 1 - l, o = base * l;
    auto lum = Make(CLSID_D2D1ColorMatrix, {
        Arr({ k,0,0,0,  0,k,0,0,  0,0,k,0,  0,0,0,1,  o,o,o,0 }),
        U(D2D1_COLORMATRIX_ALPHA_MODE_PREMULTIPLIED), B(true) }, { sat });
    DWORD t = dark ? p.tintDark : p.tintLight;
    auto tint = Make(CLSID_D2D1Flood, { Arr({ Ch(t, 16), Ch(t, 8), Ch(t, 0), Ch(t, 24) }) }, {});
    auto top = Make(CLSID_D2D1Composite, { U(D2D1_COMPOSITE_MODE_SOURCE_OVER) }, { lum, tint });
    wuc::CompositionSurfaceBrush grain = p.grain > 0 ? MakeGrain(c.comp, c.grain) : nullptr;
    if (grain) {
        auto tiled = Make(CLSID_D2D1Border, { U(D2D1_BORDER_EDGE_MODE_WRAP), U(D2D1_BORDER_EDGE_MODE_WRAP) }, { Param(L"grain") });
        auto faint = Make(CLSID_D2D1Opacity, { F(p.grain) }, { tiled });
        top = Make(CLSID_D2D1Composite, { U(D2D1_COMPOSITE_MODE_SOURCE_OVER) }, { top, faint });
    }
    auto factory = c.comp.CreateEffectFactory(top.as<wge::IGraphicsEffect>());
    auto brush = factory.CreateBrush();
    brush.SetSourceParameter(L"backdrop", c.backdrop);
    if (grain) brush.SetSourceParameter(L"grain", grain);
    return brush;
}

} // namespace

void* MaterialGetBrush(void* stockBrush, bool dark, const MaterialParams& p) {
    try {
        if (!stockBrush) return nullptr;
        wuc::CompositionBrush sb{ nullptr };
        winrt::copy_from_abi(sb, stockBrush);
        auto comp = sb.Compositor();
        if (!g_cache) g_cache = new Cache;
        Cache& c = *g_cache;
        if (c.comp != comp) {   // first use, or DWM recreated its compositor
            c.entries.clear();
            c.grain = {};
            c.comp = comp;
            c.backdrop = comp.CreateBackdropBrush();
        }
        for (auto& e : c.entries) if (e.dark == dark && e.p == p) return winrt::get_abi(e.brush);
        Entry e{ dark, p, Build(c, dark, p) };
        c.entries.push_back(e);
        if (c.entries.size() > 32) c.entries.erase(c.entries.begin());
        return winrt::get_abi(c.entries.back().brush);
    } catch (...) {
        return nullptr;
    }
}

long MaterialLiveObjects() { return g_live.load(); }

void MaterialShutdown() {
    try { delete g_cache; } catch (...) {}
    g_cache = nullptr;
}
