// SPDX-License-Identifier: GPL-2.0-or-later
// Draws the portals that closing windows fall into: one click-through, never focused window per portal, composed by DWM with
// per-pixel alpha (DirectComposition swap chain, one pixel shader). Sleeps on an event while there is nothing to draw.
#include "portal.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <dxgi1_3.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <string>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dcomp.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "user32.lib")

using Microsoft::WRL::ComPtr;

namespace {

const char kShader[] = R"(
cbuffer C : register(b0) { float2 center; float radius, time; float3 color; float open; float hole, seed, power, pad; };
float4 vs(uint i : SV_VertexID) : SV_Position { return float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0, 1); }

float hash(float2 p) { float3 q = frac(p.xyx * .1031); q += dot(q, q.yzx + 33.33); return frac((q.x + q.y) * q.z); }
float noise(float2 p) {
    float2 i = floor(p), f = p - i; f = f * f * (3 - 2 * f);
    return lerp(lerp(hash(i), hash(i + float2(1, 0)), f.x), lerp(hash(i + float2(0, 1)), hash(i + 1), f.x), f.y);
}
float fbm(float2 p) { float v = 0, a = .5; for (int i = 0; i < 4; i++) { v += a * noise(p); p = mul(float2x2(1.6, 1.2, -1.2, 1.6), p) + 7.3; a *= .5; } return v; }
float2 dir(float a) { return float2(cos(a), sin(a)); }

float4 ps(float4 pos : SV_Position) : SV_Target {
    if (open < .004) return 0;
    float2 p = (pos.xy - center) / radius;
    float r = length(p), a = atan2(p.y, p.x), px = 1 / radius;
    // The edge breathes a little; everything is measured from it.
    float edge = open * (1 + .05 * (fbm(dir(a - time * .7) * 2.2 + seed) - .5));
    float d = r - edge, n = saturate(r / edge);
    float3 hot = lerp(color, 1, .72), deep = color * color * .55;

    // Inside: matter on a spiral, quicker and tighter toward a dark middle.
    float spin = a + 2.6 * log(n + .06) + time * 1.5;
    float arms = fbm(dir(spin) * (1.2 + n * 2.6) + seed);
    float fine = fbm(dir(spin * 1 + 1.7) * (3.5 + n * 7) + seed + 11);
    float flow = smoothstep(.30, .80, arms * .65 + fine * .45);
    float3 inside = deep * .10 + color * flow * (.10 + .75 * n * n) + hot * pow(flow, 4) * .55 * n;
    inside += color * exp(d * 9 / max(open, .2)) * .55;
    inside *= smoothstep(.02, .62, n) * .92 + .08;
    float body = smoothstep(px * 1.5, -px * 1.5, d);
    // While the window is still falling in it has to stay visible: open in the middle, closing behind it.
    float cover = body * lerp(1, smoothstep(hole * .55, hole + .12, n), saturate(hole * 8)) * lerp(.97, 1, n);

    // The rim: a thin uneven line with streaks torn off along the rotation.
    float ring = fbm(dir(a + time * 2.1) * 3.4 + seed + 5);
    float line1 = exp(-abs(d) * (34 + 30 * ring)) * (.45 + 1.1 * ring);
    float out1 = max(d, 0);
    float streak = fbm(float2(0, 0) + dir(a + time * 1.3 - out1 * 5) * 6.5 + seed + 23);
    float wisps = smoothstep(.46, .85, streak) * exp(-out1 * 9) * step(0, d);
    float halo = exp(-out1 * 5.5) * .20 * step(0, d);
    float fadeOut = smoothstep(1.5, 1.15, r);
    float3 light = (hot * line1 + color * (wisps * .9 + halo)) * fadeOut * saturate(open * 3);

    float la = saturate(max(light.r, max(light.g, light.b)));
    float3 c = inside * cover * (1 - la * .5) + light;
    float al = saturate(cover + la * (1 - cover));
    c = min(c, al);                                                       // premultiplied
    c += (hash(pos.xy + seed) - .5) / 255 * al;
    return float4(saturate(c), al) * power;
}
)";

struct Constants { float cx, cy, radius, time, r, g, b, open, hole, seed, power, pad; };
constexpr wchar_t kClass[] = L"dwmx.portal";
constexpr float kMargin = 1.5f;        // the canvas reaches this many radii from the centre
constexpr double kShut = 420;          // ms to collapse

struct Portal {
    HWND hwnd = nullptr;
    ComPtr<IDXGISwapChain1> chain;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual> visual;
    PortalRequest q{};
    int size = 0;
    float radius = 0, seed = 0;
    bool busy = false, shown = false;
};
Portal g_portals[12];
ComPtr<ID3D11Device> g_dev;
ComPtr<ID3D11DeviceContext> g_ctx;
ComPtr<IDCompositionDevice> g_comp;
ComPtr<ID3D11VertexShader> g_vs;
ComPtr<ID3D11PixelShader> g_ps;
ComPtr<ID3D11Buffer> g_cb;

void Reset() {
    for (auto& p : g_portals) { if (p.hwnd) DestroyWindow(p.hwnd); p = {}; }
    g_cb.Reset(); g_ps.Reset(); g_vs.Reset(); g_comp.Reset(); g_ctx.Reset(); g_dev.Reset();
}

bool Device() {
    if (g_dev) return true;
    static ComPtr<ID3DBlob> vs, ps;
    if (!ps) {
        HMODULE dc = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        auto compile = dc ? (pD3DCompile)GetProcAddress(dc, "D3DCompile") : nullptr;
        if (!compile) return false;
        ComPtr<ID3DBlob> err;
        if (FAILED(compile(kShader, sizeof kShader - 1, nullptr, nullptr, nullptr, "vs", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vs, &err)) ||
            FAILED(compile(kShader, sizeof kShader - 1, nullptr, nullptr, nullptr, "ps", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &ps, &err))) {
            if (err) OutputDebugStringA((const char*)err->GetBufferPointer()), fputs((const char*)err->GetBufferPointer(), stderr);
            return false;
        }
    }
    ComPtr<IDXGIDevice> dxgi;
    D3D11_BUFFER_DESC bd{ sizeof(Constants), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER };
    if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_SINGLETHREADED, nullptr, 0, D3D11_SDK_VERSION, &g_dev, nullptr, &g_ctx)) &&
        SUCCEEDED(g_dev.As(&dxgi)) && SUCCEEDED(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&g_comp))) &&
        SUCCEEDED(g_dev->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &g_vs)) &&
        SUCCEEDED(g_dev->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &g_ps)) &&
        SUCCEEDED(g_dev->CreateBuffer(&bd, nullptr, &g_cb))) return true;
    Reset();
    return false;
}

LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(h, m, w, l);
}

double Since(LONG64 t0) {
    LARGE_INTEGER f, n; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&n);
    return (n.QuadPart - t0) * 1000.0 / f.QuadPart;
}

bool Begin(const PortalRequest& q) {
    LONG w = q.window.right - q.window.left, h = q.window.bottom - q.window.top;
    if (w <= 0 || h <= 0 || w > 32767 || h > 32767) return false;     // anyone may write the section
    double age = Since(q.t0);
    if (age < -100 || age > 1000) return false;
    if (!Device()) return false;
    Portal* p = nullptr;
    for (auto& x : g_portals) if (!x.busy) { p = &x; break; }
    if (!p) return false;
    POINT c{ q.window.left + w / 2, q.window.top + h / 2 };
    UINT dpi = 96;
    if (HMODULE sh = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
        if (auto get = (HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*))GetProcAddress(sh, "GetDpiForMonitor")) { UINT y; get(MonitorFromPoint(c, MONITOR_DEFAULTTONEAREST), 0, &dpi, &y); }
    float k = dpi / 96.f;
    p->radius = std::clamp(min(w, h) * .36f, 64 * k, 300 * k);
    int size = (int)ceilf(p->radius * kMargin) * 2;
    if (!p->hwnd) {
        p->hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                  kClass, L"", WS_POPUP, 0, 0, size, size, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!p->hwnd) return false;
        BOOL off = TRUE; DwmSetWindowAttribute(p->hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &off, sizeof off);
        if (FAILED(g_comp->CreateTargetForHwnd(p->hwnd, TRUE, &p->target)) || FAILED(g_comp->CreateVisual(&p->visual))) { Reset(); return false; }
        p->target->SetRoot(p->visual.Get());
    }
    if (size != p->size || !p->chain) {
        p->rtv.Reset();
        HRESULT hr;
        if (p->chain) hr = p->chain->ResizeBuffers(0, size, size, DXGI_FORMAT_UNKNOWN, 0);
        else {
            ComPtr<IDXGIDevice> dd; ComPtr<IDXGIAdapter> ad; ComPtr<IDXGIFactory2> fac;
            g_dev.As(&dd); dd->GetAdapter(&ad); ad->GetParent(IID_PPV_ARGS(&fac));
            DXGI_SWAP_CHAIN_DESC1 sd{};
            sd.Width = sd.Height = size; sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            sd.BufferCount = 2; sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL; sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
            hr = fac ? fac->CreateSwapChainForComposition(g_dev.Get(), &sd, nullptr, &p->chain) : E_FAIL;
            if (SUCCEEDED(hr)) { p->visual->SetContent(p->chain.Get()); g_comp->Commit(); }
        }
        ComPtr<ID3D11Texture2D> back;
        if (SUCCEEDED(hr)) hr = p->chain->GetBuffer(0, IID_PPV_ARGS(&back));
        if (SUCCEEDED(hr)) hr = g_dev->CreateRenderTargetView(back.Get(), nullptr, &p->rtv);
        if (FAILED(hr)) { Reset(); return false; }
        p->size = size;
    }
    p->q = q;
    p->q.pull = min(q.pull, 10000ul); p->q.hold = min(q.hold, 60000ul);
    p->seed = (float)(q.t0 % 97) * 1.37f;
    p->busy = true; p->shown = false;
    SetWindowPos(p->hwnd, HWND_TOPMOST, c.x - size / 2, c.y - size / 2, size, size, SWP_NOACTIVATE | SWP_NOREDRAW);
    return true;
}

float Smooth(double v) { float x = (float)std::clamp(v, 0.0, 1.0); return x * x * (3 - 2 * x); }

HRESULT Draw(Portal& p, bool sync) {
    double t = Since(p.q.t0), pull = max((double)p.q.pull, 1.0), end = pull + p.q.hold;
    if (t > end + kShut) {
        ShowWindow(p.hwnd, SW_HIDE);
        p.busy = p.shown = false;
        return S_OK;
    }
    float x = (float)std::clamp(t / (pull * .75), 0.0, 1.0) - 1;       // opens with a small overshoot
    float open = 1 + 2.1f * x * x * x + 1.1f * x * x;
    if (t > end) { float s = (float)((t - end) / kShut); open *= 1 + .10f * sinf(min(s / .35f, 1.f) * 3.14159f) - Smooth((s - .12) / .88); }
    Constants c{};
    c.cx = c.cy = p.size * .5f; c.radius = p.radius; c.time = (float)(t / 1000);
    c.r = (p.q.color >> 16 & 255) / 255.f; c.g = (p.q.color >> 8 & 255) / 255.f; c.b = (p.q.color & 255) / 255.f;
    c.open = max(open, 0.f); c.hole = 1 - Smooth((t / pull - .30) / .68); c.seed = p.seed;
    c.power = Smooth(t / 90) * (t > end ? 1 - Smooth((t - end - kShut * .75) / (kShut * .25)) : 1);
    g_ctx->UpdateSubresource(g_cb.Get(), 0, nullptr, &c, 0, 0);
    D3D11_VIEWPORT vp{ 0, 0, (float)p.size, (float)p.size, 0, 1 };
    g_ctx->OMSetRenderTargets(1, p.rtv.GetAddressOf(), nullptr);
    g_ctx->RSSetViewports(1, &vp);
    g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_ctx->VSSetShader(g_vs.Get(), nullptr, 0); g_ctx->PSSetShader(g_ps.Get(), nullptr, 0);
    g_ctx->PSSetConstantBuffers(0, 1, g_cb.GetAddressOf());
    g_ctx->Draw(3, 0);
    HRESULT hr = p.chain->Present(sync ? 1 : 0, 0);
    if (!p.shown) { p.shown = true; ShowWindow(p.hwnd, SW_SHOWNOACTIVATE); }
    return hr;
}

} // namespace

bool PortalWanted() {
    wchar_t ini[MAX_PATH], v[16];
    ExpandEnvironmentStringsW(L"%ProgramData%\\dwmx\\dwmx.ini", ini, MAX_PATH);
    GetPrivateProfileStringW(L"animations", L"close", L"", v, 16, ini);
    return _wcsnicmp(v, L"portal", 6) == 0;
}

int PortalHost(bool always) {
    CreateMutexW(nullptr, TRUE, DWMX_PORTAL_HOST);
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc{}; wc.lpfnWndProc = Proc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = kClass;
    RegisterClassW(&wc);
    HANDLE ev = nullptr; const PortalShared* sh = nullptr;
    LONG seen = 0;
    ULONGLONG checked = GetTickCount64();
    for (;;) {
        if (!sh) {                                                        // the engine may start later than we do
            if (HANDLE m = OpenFileMappingW(FILE_MAP_READ, FALSE, DWMX_PORTAL_SECTION)) { sh = (const PortalShared*)MapViewOfFile(m, FILE_MAP_READ, 0, 0, sizeof(PortalShared)); CloseHandle(m); }
            if (sh) { ev = OpenEventW(SYNCHRONIZE, FALSE, DWMX_PORTAL_EVENT); seen = sh->head; Device(); }
        }
        bool busy = false;
        for (auto& p : g_portals) busy |= p.busy;
        if (!busy) {
            if (ev) MsgWaitForMultipleObjects(1, &ev, FALSE, 3000, QS_ALLINPUT); else Sleep(1000);
            if (GetTickCount64() - checked > 2500) {
                checked = GetTickCount64();
                if (!always && !PortalWanted()) { Reset(); return 0; }
            }
        }
        for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) DispatchMessageW(&m);
        if (!sh) continue;
        LONG head = sh->head;
        if (head - seen > 16 || head < seen) seen = head - 1;
        for (; seen != head; seen++) { MemoryBarrier(); PortalRequest q = sh->q[(ULONG)seen % 16]; Begin(q); }
        Portal* last = nullptr;
        for (auto& p : g_portals) if (p.busy) last = &p;
        for (auto& p : g_portals) {
            if (!p.busy) continue;
            HRESULT hr = Draw(p, &p == last);
            if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) { Reset(); break; }
            if (hr == DXGI_STATUS_OCCLUDED) Sleep(8);                     // display off: Present does not wait
        }
    }
}
