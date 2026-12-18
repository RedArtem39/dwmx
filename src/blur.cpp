// SPDX-License-Identifier: GPL-2.0-or-later
// Dual Kawase blur for dwmcore.
//
// dwmcore blurs every backdrop (acrylic, Mica, blur brushes) with a CBlurRenderingGraph: one draw that shrinks the
// source by a "prescale" (~1/4.5) with a single bilinear tap, then a horizontal and a vertical Gaussian that each
// halve again. The result is 1/9 resolution and aliases when content moves.
//
// We let the graph run (it allocates and wires its output the way dwmcore expects), record its D3D11 draws to learn
// the full-resolution source and the final target, and then overwrite that target with a Dual Kawase blur computed
// from the full-resolution source: progressive 5-tap downsamples and 8-tap upsamples on dwmcore's own device, issued
// in order on the same immediate context, in a private ID3DDeviceContextState so dwmcore's pipeline state is untouched.
#include "blur.h"
#include <intrin.h>
#include <d3d11_1.h>
#include <cmath>
#include <cstdio>
#include <vector>

void Log(const wchar_t* fmt, ...);

namespace {

struct Syms {
    void* Render;            // CExternalEffectGraph::Render(graph, CDrawingContext*, src, dst)
    void* BlurVtbl;          // CBlurRenderingGraph::`vftable'
    void* FlushD2D;          // CDrawingContext::FlushD2D(ctx): executes pending batched draws
    void* GetSize;           // CDrawListBitmap::GetSize(bitmap, UINT[2]): its texture size
} S;

using Render_t = HRESULT(__fastcall*)(void* graph, void* dctx, void* src, void* dst);
using Flush_t = HRESULT(__fastcall*)(void* dctx);
using Draw_t = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT);
using DrawIndexed_t = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, INT);
using DrawInst_t = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, UINT);
using DrawIdxInst_t = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, INT, UINT);

Render_t o_Render;
Draw_t o_Draw; DrawIndexed_t o_DrawIndexed; DrawInst_t o_DrawInst; DrawIdxInst_t o_DrawIdxInst;
volatile bool g_on;
BlurConfig g_cfg;
SRWLOCK g_cfgLock = SRWLOCK_INIT;
DWORD g_lastLog;

BlurConfig Cfg() { AcquireSRWLockShared(&g_cfgLock); BlurConfig c = g_cfg; ReleaseSRWLockShared(&g_cfgLock); return c; }
template <class T> void SafeRelease(T*& p) { if (p) { p->Release(); p = nullptr; } }

// ---------- Dual Kawase ----------
const char* kShader = R"(
cbuffer P : register(b0) {
    float2 texel;      // 1 / source texture size
    float offset;
    float pad;
    float4 clampUv;    // usable source region in uv, inset by half a texel
    float4 srcUv;      // source region over the viewport: uv = srcUv.xy + t * srcUv.zw
};
Texture2D tex : register(t0);
SamplerState smp : register(s0);
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V VS(uint id : SV_VertexID) {
    V o; float2 t = float2((id << 1) & 2, id & 2);
    o.pos = float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = srcUv.xy + t * srcUv.zw;
    return o;
}
float4 S(float2 uv) { return tex.SampleLevel(smp, clamp(uv, clampUv.xy, clampUv.zw), 0); }
float4 Down(V i) : SV_Target {
    float2 h = texel * 0.5 * offset;
    float4 c = S(i.uv) * 4;
    c += S(i.uv - h) + S(i.uv + h) + S(i.uv + float2(h.x, -h.y)) + S(i.uv - float2(h.x, -h.y));
    return c / 8;
}
float4 Up(V i) : SV_Target {
    float2 h = texel * 0.5 * offset;
    float4 c = S(i.uv + float2(-h.x * 2, 0));
    c += S(i.uv + float2(-h.x, h.y)) * 2;
    c += S(i.uv + float2(0, h.y * 2));
    c += S(i.uv + float2(h.x, h.y)) * 2;
    c += S(i.uv + float2(h.x * 2, 0));
    c += S(i.uv + float2(h.x, -h.y)) * 2;
    c += S(i.uv + float2(0, -h.y * 2));
    c += S(i.uv + float2(-h.x, -h.y)) * 2;
    return c / 12;
}
)";

struct Level { ID3D11Texture2D* tex = nullptr; ID3D11ShaderResourceView* srv = nullptr; ID3D11RenderTargetView* rtv = nullptr; UINT w = 0, h = 0; DXGI_FORMAT fmt{}; };
struct Kawase {
    ID3D11Device* dev = nullptr;              // identity only
    ID3D11Device1* dev1 = nullptr;
    ID3DDeviceContextState* state = nullptr;
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* down = nullptr, * up = nullptr;
    ID3D11SamplerState* smp = nullptr;
    ID3D11Buffer* cb = nullptr;
    std::vector<Level> levels;
    bool failed = false;
} K;

void FreeLevels() { for (auto& l : K.levels) { SafeRelease(l.rtv); SafeRelease(l.srv); SafeRelease(l.tex); } K.levels.clear(); }
void FreeKawase() {
    FreeLevels();
    SafeRelease(K.cb); SafeRelease(K.smp); SafeRelease(K.up); SafeRelease(K.down); SafeRelease(K.vs);
    SafeRelease(K.state); SafeRelease(K.dev1);
    K.dev = nullptr;
}

bool EnsureKawase(ID3D11Device* dev) {
    if (K.dev == dev && K.vs) return true;
    if (K.failed && K.dev == dev) return false;
    FreeKawase();
    K.dev = dev; K.failed = true;
    using Compile_t = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
    HMODULE dc = LoadLibraryW(L"d3dcompiler_47.dll");
    auto compile = dc ? (Compile_t)GetProcAddress(dc, "D3DCompile") : nullptr;
    if (!compile) { Log(L"blur: no d3dcompiler_47"); return false; }
    auto build = [&](const char* entry, const char* target, ID3DBlob** out) {
        ID3DBlob* err = nullptr;
        HRESULT hr = compile(kShader, strlen(kShader), "kawase", nullptr, nullptr, entry, target, 1 << 15 /*OPTIMIZATION_LEVEL3*/, 0, out, &err);
        if (FAILED(hr)) Log(L"blur: compile %S failed: %S", entry, err ? (const char*)err->GetBufferPointer() : "?");
        if (err) err->Release();
        return SUCCEEDED(hr);
    };
    ID3DBlob *bvs = nullptr, *bdn = nullptr, *bup = nullptr;
    bool ok = build("VS", "vs_4_0", &bvs) && build("Down", "ps_4_0", &bdn) && build("Up", "ps_4_0", &bup);
    HRESULT h1 = S_OK, h2 = S_OK, h3 = S_OK;
    if (ok) {
        h1 = dev->CreateVertexShader(bvs->GetBufferPointer(), bvs->GetBufferSize(), nullptr, &K.vs);
        h2 = dev->CreatePixelShader(bdn->GetBufferPointer(), bdn->GetBufferSize(), nullptr, &K.down);
        h3 = dev->CreatePixelShader(bup->GetBufferPointer(), bup->GetBufferSize(), nullptr, &K.up);
        ok = SUCCEEDED(h1) && SUCCEEDED(h2) && SUCCEEDED(h3);
        if (!ok) Log(L"blur: shaders %08X %08X %08X (fl %x)", h1, h2, h3, dev->GetFeatureLevel());
    }
    SafeRelease(bvs); SafeRelease(bdn); SafeRelease(bup);
    if (ok) {
        D3D11_SAMPLER_DESC sd{}; sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD = D3D11_FLOAT32_MAX;
        D3D11_BUFFER_DESC bd{ 64, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE };
        h1 = dev->CreateSamplerState(&sd, &K.smp); h2 = dev->CreateBuffer(&bd, nullptr, &K.cb); h3 = dev->QueryInterface(&K.dev1);
        ok = SUCCEEDED(h1) && SUCCEEDED(h2) && SUCCEEDED(h3);
        if (!ok) Log(L"blur: sampler/cb/dev1 %08X %08X %08X", h1, h2, h3);
    }
    if (ok) {
        D3D_FEATURE_LEVEL fl = dev->GetFeatureLevel(), chosen;
        h1 = K.dev1->CreateDeviceContextState(0, &fl, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device1), &chosen, &K.state);
        if (FAILED(h1)) h1 = K.dev1->CreateDeviceContextState(D3D11_1_CREATE_DEVICE_CONTEXT_STATE_SINGLETHREADED, &fl, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device1), &chosen, &K.state);
        ok = SUCCEEDED(h1);
        if (!ok) Log(L"blur: context state %08X (fl %x, flags %x)", h1, fl, dev->GetCreationFlags());
    }
    if (!ok) { Log(L"blur: kawase setup failed"); FreeKawase(); K.dev = dev; return false; }
    K.failed = false;
    Log(L"blur: kawase ready");
    return true;
}

Level* GetLevel(size_t i, UINT w, UINT h, DXGI_FORMAT fmt) {
    if (K.levels.size() <= i) K.levels.resize(i + 1);
    Level& l = K.levels[i];
    if (l.tex && l.w >= w && l.h >= h && l.fmt == fmt) return &l;
    SafeRelease(l.rtv); SafeRelease(l.srv); SafeRelease(l.tex);
    // Slack so windows resizing by a few pixels do not reallocate every frame.
    D3D11_TEXTURE2D_DESC d{}; d.Width = (w + 63) & ~63u; d.Height = (h + 63) & ~63u; d.MipLevels = 1; d.ArraySize = 1;
    d.Format = fmt; d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (FAILED(K.dev->CreateTexture2D(&d, nullptr, &l.tex)) || FAILED(K.dev->CreateShaderResourceView(l.tex, nullptr, &l.srv)) || FAILED(K.dev->CreateRenderTargetView(l.tex, nullptr, &l.rtv))) {
        SafeRelease(l.rtv); SafeRelease(l.srv); SafeRelease(l.tex); return nullptr;
    }
    l.w = d.Width; l.h = d.Height; l.fmt = fmt;
    return &l;
}

struct Rc { float x, y, w, h; };   // in pixels

// One pass: the part `map` of `srv` (texture sw x sh) is drawn over viewport `vp` of `rtv`; samples stay inside `valid`.
void Pass(ID3D11DeviceContext* c, ID3D11PixelShader* ps, ID3D11ShaderResourceView* srv, UINT sw, UINT sh, Rc map, Rc valid, ID3D11RenderTargetView* rtv, Rc v, float offset) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(c->Map(K.cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        float* f = (float*)m.pData;
        float tx = 1.f / sw, ty = 1.f / sh;
        f[0] = tx; f[1] = ty; f[2] = offset; f[3] = 0;
        f[4] = (valid.x + 0.5f) * tx; f[5] = (valid.y + 0.5f) * ty; f[6] = (valid.x + valid.w - 0.5f) * tx; f[7] = (valid.y + valid.h - 0.5f) * ty;
        f[8] = map.x * tx; f[9] = map.y * ty; f[10] = map.w * tx; f[11] = map.h * ty;
        c->Unmap(K.cb, 0);
    }
    D3D11_VIEWPORT vp{ v.x, v.y, v.w, v.h, 0, 1 };
    c->RSSetViewports(1, &vp);
    c->OMSetRenderTargets(1, &rtv, nullptr);
    c->PSSetShader(ps, nullptr, 0);
    c->PSSetShaderResources(0, 1, &srv);
    o_Draw(c, 3, 0);
    ID3D11ShaderResourceView* none = nullptr;
    c->PSSetShaderResources(0, 1, &none);
}

DXGI_FORMAT Typed(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    default: return f;
    }
}

// Source area `sr` of `src` -> area `dr` of `out` (an `outW` x `outH` texture), blur reach ~ `sigma` source pixels.
bool RunKawase(ID3D11DeviceContext* c, ID3D11ShaderResourceView* src, Rc sr, ID3D11RenderTargetView* out, UINT outW, UINT outH, Rc dr, float sigma, int* itersOut, float* offsetOut) {
    ID3D11Resource* r = nullptr; src->GetResource(&r);
    ID3D11Texture2D* st = nullptr;
    if (!r || FAILED(r->QueryInterface(&st))) { if (r) r->Release(); return false; }
    D3D11_TEXTURE2D_DESC sd; st->GetDesc(&sd); st->Release(); r->Release();
    ID3D11Device* dev = nullptr; c->GetDevice(&dev);
    bool ok = dev && EnsureKawase(dev);
    if (dev) dev->Release();
    if (!ok) return false;
    // Each level doubles the reach; the offset fine-tunes between levels.
    int n = 1; while (n < 8 && (1 << (n + 1)) * 1.25f < sigma) n++;
    while (n > 1 && (sr.w / (1 << n) < 2 || sr.h / (1 << n) < 2)) n--;
    float offset = sigma / ((1 << n) * 1.25f);
    offset = offset < 1 ? 1 : offset > 3 ? 3 : offset;
    *itersOut = n; *offsetOut = offset;
    DXGI_FORMAT fmt = Typed(sd.Format);

    ID3D11DeviceContext1* c1 = nullptr;
    if (FAILED(c->QueryInterface(&c1))) return false;
    ID3DDeviceContextState* prev = nullptr;
    c1->SwapDeviceContextState(K.state, &prev);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(K.vs, nullptr, 0);
    c->VSSetConstantBuffers(0, 1, &K.cb);
    c->PSSetConstantBuffers(0, 1, &K.cb);
    c->PSSetSamplers(0, 1, &K.smp);
    ID3D11ShaderResourceView* cur = src; UINT cw = sd.Width, ch = sd.Height; Rc cr = sr;   // current texture + its content
    std::vector<Rc> regs; std::vector<Level*> lv;
    for (int i = 0; i < n && ok; i++) {
        Rc nr{ 0, 0, max(1.f, ceilf(cr.w * 0.5f)), max(1.f, ceilf(cr.h * 0.5f)) };
        Level* l = GetLevel(i, (UINT)nr.w, (UINT)nr.h, fmt);
        if (!l) { ok = false; break; }
        Pass(c, K.down, cur, cw, ch, cr, cr, l->rtv, nr, offset);
        cur = l->srv; cw = l->w; ch = l->h; cr = nr;
        regs.push_back(nr); lv.push_back(l);
    }
    // Back up while the current level is still smaller than the output, then straight into the output.
    for (int i = (int)lv.size() - 2; i >= 0 && ok; i--) {
        if (cr.w >= dr.w && cr.h >= dr.h) break;
        Pass(c, K.up, cur, cw, ch, cr, cr, lv[i]->rtv, regs[i], offset);
        cur = lv[i]->srv; cw = lv[i]->w; ch = lv[i]->h; cr = regs[i];
    }
    if (ok) {
        // Cover the output area plus a pixel of margin (the area has fractional edges), mapping the same content.
        float x0 = max(0.f, floorf(dr.x) - 1), y0 = max(0.f, floorf(dr.y) - 1);
        float x1 = min((float)outW, ceilf(dr.x + dr.w) + 1), y1 = min((float)outH, ceilf(dr.y + dr.h) + 1);
        float kx = cr.w / dr.w, ky = cr.h / dr.h;
        Rc map{ cr.x + (x0 - dr.x) * kx, cr.y + (y0 - dr.y) * ky, (x1 - x0) * kx, (y1 - y0) * ky };
        Pass(c, K.up, cur, cw, ch, map, cr, out, Rc{ x0, y0, x1 - x0, y1 - y0 }, offset);
    }
    c->ClearState();
    c1->SwapDeviceContextState(prev, nullptr);
    if (prev) prev->Release();
    c1->Release();
    return ok;
}

// ---------- recording the graph ----------
struct DrawRec {
    ID3D11ShaderResourceView* srv = nullptr; ID3D11RenderTargetView* rtv = nullptr;
    ID3D11Resource* in = nullptr; ID3D11Resource* out = nullptr;   // identity only (not held)
    UINT iw = 0, ih = 0, ow = 0, oh = 0;
};
struct GraphRun {
    std::vector<DrawRec> draws;   // everything drawn on this thread during Render: may include the backdrop itself
    ID3D11DeviceContext* ctx = nullptr;
    bool log = false;
    ~GraphRun() { for (auto& d : draws) { SafeRelease(d.srv); SafeRelease(d.rtv); } }
};
thread_local GraphRun* t_run;

void TexSize(ID3D11View* v, UINT* w, UINT* h, ID3D11Resource** res) {
    *w = *h = 0; *res = nullptr; if (!v) return;
    ID3D11Resource* r = nullptr; v->GetResource(&r);
    ID3D11Texture2D* t = nullptr;
    if (r && SUCCEEDED(r->QueryInterface(&t))) { D3D11_TEXTURE2D_DESC d; t->GetDesc(&d); *w = d.Width; *h = d.Height; t->Release(); }
    *res = r;
    if (r) r->Release();
}

void Record(ID3D11DeviceContext* c) {
    GraphRun* g = t_run;
    if (!g || g->draws.size() > 256) return;
    DrawRec d;
    c->PSGetShaderResources(0, 1, &d.srv);
    c->OMGetRenderTargets(1, &d.rtv, nullptr);
    TexSize(d.srv, &d.iw, &d.ih, &d.in); TexSize(d.rtv, &d.ow, &d.oh, &d.out);
    if (g->log) Log(L"    draw #%zu in %ux%u -> out %ux%u", g->draws.size() + 1, d.iw, d.ih, d.ow, d.oh);
    g->ctx = c;
    g->draws.push_back(d);
}

void STDMETHODCALLTYPE Hk_Draw(ID3D11DeviceContext* c, UINT n, UINT s) { if (t_run) Record(c); o_Draw(c, n, s); }
void STDMETHODCALLTYPE Hk_DrawIndexed(ID3D11DeviceContext* c, UINT n, UINT s, INT b) { if (t_run) Record(c); o_DrawIndexed(c, n, s, b); }
void STDMETHODCALLTYPE Hk_DrawInst(ID3D11DeviceContext* c, UINT a, UINT b, UINT d, UINT e) { if (t_run) Record(c); o_DrawInst(c, a, b, d, e); }
void STDMETHODCALLTYPE Hk_DrawIdxInst(ID3D11DeviceContext* c, UINT a, UINT b, INT d, UINT e) { if (t_run) Record(c); o_DrawIdxInst(c, a, b, d, e); }

void* Sym(HMODULE m, const wchar_t* sect, const wchar_t* ini, const wchar_t* name) {
    wchar_t buf[64];
    GetPrivateProfileStringW(sect, name, L"", buf, 64, ini);
    if (!buf[0]) { Log(L"blur: missing symbol %s", name); return nullptr; }
    return (char*)m + wcstoull(buf, nullptr, 16);
}

struct Stats { LONG other, blur, ok, failed, noDraws, noSrc, noOut, smallReg, badHr; };
Stats g_st;
DWORD g_stLast;
void StatsTick() {
    if (!Cfg().log || GetTickCount() - g_stLast < 1000) return;
    g_stLast = GetTickCount();
    Stats s = g_st; g_st = {};
    Log(L"blur stats/s: other graphs %ld, blur %ld: kawase ok %ld, failed %ld, skipped: no draws %ld, no src %ld, no out %ld, small region %ld, render hr %ld",
        s.other, s.blur, s.ok, s.failed, s.noDraws, s.noSrc, s.noOut, s.smallReg, s.badHr);
}

using GetSize_t = void*(__fastcall*)(void* bitmap, UINT* size);

// Content rects of DWM's src/dst bitmaps (+0x54, what ExecuteBlur maps between) and the src texture size.
bool ReadRects(void* src, void* dst, Rc* sr, Rc* dr, UINT* srcSize) {
    __try {
        float* s4 = (float*)((char*)src + 0x54); float* d4 = (float*)((char*)dst + 0x54);
        *sr = { s4[0], s4[1], s4[2] - s4[0], s4[3] - s4[1] }; *dr = { d4[0], d4[1], d4[2] - d4[0], d4[3] - d4[1] };
        if (S.GetSize) ((GetSize_t)S.GetSize)(src, srcSize);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    return sr->w >= 1 && sr->h >= 1 && sr->x >= 0 && sr->y >= 0 && dr->w >= 1 && dr->h >= 1 && dr->x >= 0 && dr->y >= 0;
}

// The graph's sigma (+0x620, prescaled) and prescale (+0x630).
bool ReadGraph(void* graph, float* sigma, float* prescale) {
    __try {
        float* gp = (float*)((char*)graph + 0x620);
        *sigma = gp[0];
        *prescale = gp[4] > 0 && gp[4] <= 1 ? gp[4] : 1;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool SafeKawase(ID3D11DeviceContext* c, ID3D11ShaderResourceView* src, Rc sr, ID3D11RenderTargetView* out, UINT ow, UINT oh, Rc dr, float sigma, int* iters, float* offset) {
    __try { return RunKawase(c, src, sr, out, ow, oh, dr, sigma, iters, offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { Log(L"blur: kawase faulted; disabled"); g_on = false; return false; }
}

HRESULT __fastcall Hk_Render(void* graph, void* dctx, void* src, void* dst) {
    if (g_on) StatsTick();
    if (g_on && *(void**)graph != S.BlurVtbl) g_st.other++;
    if (!g_on || *(void**)graph != S.BlurVtbl) return o_Render(graph, dctx, src, dst);
    g_st.blur++;
    BlurConfig c = Cfg();
    if (!c.enabled) return o_Render(graph, dctx, src, dst);
    float sigma = 0, prescale = 1;
    if (!ReadGraph(graph, &sigma, &prescale)) return o_Render(graph, dctx, src, dst);
    GraphRun run;
    run.log = c.log && (c.logAll || GetTickCount() - g_lastLog > 2000);
    if (run.log) g_lastLog = GetTickCount();
    // Everything drawn before the graph must already be on the context, so the graph's draws are what we see.
    ((Flush_t)S.FlushD2D)(dctx);
    t_run = &run;
    HRESULT hr = o_Render(graph, dctx, src, dst);
    ((Flush_t)S.FlushD2D)(dctx);
    t_run = nullptr;
    // The blur is the chain of draws at the end, each reading what the one before wrote; anything earlier is
    // DWM rendering the backdrop itself into the source.
    // The source is the texture of DWM's src bitmap: walk the chain back to the draw that reads a texture of its size.
    Rc sr{}, dr{};
    UINT srcSize[2]{};
    bool rects = ReadRects(src, dst, &sr, &dr, srcSize);
    int last = (int)run.draws.size() - 1, first = last;
    auto isSource = [&](int i) { return srcSize[0] && run.draws[i].iw == srcSize[0] && run.draws[i].ih == srcSize[1]; };
    while (first > 0 && !isSource(first) && run.draws[first].in && run.draws[first].in == run.draws[first - 1].out) first--;
    if (last >= 0 && srcSize[0] && !isSource(first)) rects = false;   // could not find the source: leave DWM's blur
    if (rects && last >= 0) {
        const DrawRec& a = run.draws[first]; const DrawRec& b = run.draws[last];
        rects = sr.x + sr.w <= a.iw + 0.5f && sr.y + sr.h <= a.ih + 0.5f && dr.x + dr.w <= b.ow + 0.5f && dr.y + dr.h <= b.oh + 0.5f;
    }
    if (FAILED(hr)) g_st.badHr++;
    else if (last < 0) g_st.noDraws++;
    else if (!run.draws[first].srv) g_st.noSrc++;
    else if (!run.draws[last].rtv) g_st.noOut++;
    else if (!rects) g_st.smallReg++;
    else {
        const DrawRec& a = run.draws[first]; const DrawRec& b = run.draws[last];
        float fullSigma = sigma / prescale * c.strength;
        int iters = 0; float offset = 0;
        bool ok = false;
        ok = SafeKawase(run.ctx, a.srv, sr, b.rtv, b.ow, b.oh, dr, fullSigma, &iters, &offset);
        if (ok) g_st.ok++; else g_st.failed++;
        if (run.log) Log(L"blur graph: draws %d..%d of %zu, src %ux%u area %.1f,%.1f %.1fx%.1f, sigma %.1f -> kawase %s (%d levels, offset %.2f) into %.1f,%.1f %.1fx%.1f of %ux%u",
                         first + 1, last + 1, run.draws.size(), a.iw, a.ih, sr.x, sr.y, sr.w, sr.h, fullSigma, ok ? L"ok" : L"FAILED", iters, offset, dr.x, dr.y, dr.w, dr.h, b.ow, b.oh);
    }
    return hr;
}

// Probe ([blur] probe = 1, read at load): counts where dwmcore gives up on a backdrop and uses transparent black.
// Runs on the render thread: counters only, no locks, no logging.
using Fallback_t = void(__fastcall*)(void*, void*, void*);
Fallback_t o_Fallback;
char* g_core;
struct ProbeSlot { volatile LONG rva, hits; } g_probe[8];
void __fastcall Hk_Fallback(void* a, void* scale, void* input) {
    LONG rva = (LONG)((char*)_ReturnAddress() - g_core);
    for (ProbeSlot& p : g_probe) {
        LONG was = InterlockedCompareExchange(&p.rva, rva, 0);
        if (was == 0 || was == rva) { InterlockedIncrement(&p.hits); break; }
    }
    o_Fallback(a, scale, input);
}

// Who asks for a backdrop, for which visual tree, and what comes back. Plain reads of what DWM itself just used.
struct InputSlot { volatile LONG64 key; volatile LONG hits, empty, cached; float m[9], rc[4]; void* bitmap; } g_inputs[24];
InputSlot* SlotFor(LONG from, void* tree) {
    LONG vt = (LONG)(*(char**)tree - g_core);
    LONG64 key = ((LONG64)from << 32) | (ULONG)vt;
    for (InputSlot& s : g_inputs) {
        LONG64 was = InterlockedCompareExchange64(&s.key, key, 0);
        if (was == 0 || was == key) { InterlockedIncrement(&s.hits); return &s; }
    }
    return nullptr;
}
using WbtInput_t = HRESULT(__fastcall*)(char* dctx, void* scale, char* input);
WbtInput_t o_WbtInput;
HRESULT __fastcall Hk_WbtInput(char* dctx, void* scale, char* input) {
    LONG from = (LONG)((char*)_ReturnAddress() - g_core);
    HRESULT hr = o_WbtInput(dctx, scale, input);
    if (InputSlot* s = SlotFor(from, *(void**)(dctx + 0x1f08))) {
        if (!*(void**)input) InterlockedIncrement(&s->empty);
        if (char* v = *(char**)(dctx + 0xc90)) if (**(DWORD**)(v + 0xe8) & 0x200000) InterlockedIncrement(&s->cached);
        s->bitmap = *(void**)input;
        memcpy(s->m, input + 0x30, sizeof s->m);
        memcpy(s->rc, input + 0x54, sizeof s->rc);
    }
    return hr;
}
// Jelly: a wobbling window is drawn from a copy (CCachedVisualImage) whose own tree has nothing behind the window, so
// a backdrop brush (Terminal's acrylic) blurs emptiness. The visuals are shared with the desktop tree, and each keeps
// the backdrop it has on the desktop: hand that one out. CVisual embeds its desktop tree data, whose vector at +0x90
// owns the backdrop images; they are freed on this same thread, and the caller takes its own reference to the bitmap.
using CanUse_t = bool(__fastcall*)(void* bvi);
CanUse_t g_canUse;
void* g_desktopTreeVtbl;
bool g_jellyFix, g_probeOn;
volatile LONG64 g_jellyUntil;
volatile LONG g_jellyHits, g_jellyMiss;
char* JellyBackdrop(void* visual, void* tree, char* own) {
    if (!g_jellyFix || !g_on || (LONG64)GetTickCount64() > g_jellyUntil || *(void**)tree == g_desktopTreeVtbl) return nullptr;
    char** b = *(char***)((char*)visual + 0x148 + 0x90);
    char** e = *(char***)((char*)visual + 0x148 + 0x98);
    if (!b || e <= b || !*b || *b == own || !g_canUse(*b)) { InterlockedIncrement(&g_jellyMiss); return nullptr; }
    return *b;
}

using GetBvi_t = char*(__fastcall*)(void* visual, char** path);
GetBvi_t o_GetBvi;
char* __fastcall Hk_GetBvi(void* visual, char** path) {
    LONG from = (LONG)((char*)_ReturnAddress() - g_core);
    char* bvi = o_GetBvi(visual, path);
    if (char* real = JellyBackdrop(visual, *(void**)(path[1] - 8), bvi)) { InterlockedIncrement(&g_jellyHits); return real; }
    if (!g_probeOn) return bvi;
    if (InputSlot* s = SlotFor(from, *(void**)(path[1] - 8))) {
        if (!bvi) InterlockedIncrement(&s->empty);
        else {
            s->bitmap = bvi;
            memcpy(s->m, bvi + 0x60, 16);
            memcpy(s->rc, bvi + 0x828, 16);
        }
    }
    return bvi;
}

} // namespace

// Engine worker thread.
void BlurProbeTick() {
    if (g_jellyFix && Cfg().log) {
        LONG h = InterlockedExchange(&g_jellyHits, 0), m = InterlockedExchange(&g_jellyMiss, 0);
        if (h || m) Log(L"jelly backdrop: given %ld, missing %ld", h, m);
    }
    if (!g_probeOn) return;
    for (ProbeSlot& p : g_probe)
        if (LONG n = InterlockedExchange(&p.hits, 0)) Log(L"blur probe: no backdrop at dwmcore+%lx x%ld", p.rva, n);
    for (InputSlot& s : g_inputs)
        if (LONG n = InterlockedExchange(&s.hits, 0))
            Log(L"blur probe: from %lx tree vt %lx x%ld empty %ld cached %ld last %p m %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f rc %.1f,%.1f,%.1f,%.1f",
                (LONG)(s.key >> 32), (LONG)s.key, n, InterlockedExchange(&s.empty, 0), InterlockedExchange(&s.cached, 0), s.bitmap,
                s.m[0], s.m[1], s.m[2], s.m[3], s.m[4], s.m[5], s.m[6], s.m[7], s.rc[0], s.rc[1], s.rc[2], s.rc[3]);
}

void BlurJellyAlive() { InterlockedExchange64(&g_jellyUntil, (LONG64)GetTickCount64() + 500); }

bool BlurStart(const wchar_t* ini, BlurHook hook) {
    HMODULE core = GetModuleHandleW(L"dwmcore.dll");
    if (!core) { Log(L"blur: dwmcore.dll not loaded"); return false; }
    auto nt = (IMAGE_NT_HEADERS*)((char*)core + ((IMAGE_DOS_HEADER*)core)->e_lfanew);
    wchar_t sect[64];
    swprintf(sect, 64, L"dwmcore.dll-%08X-%08X", nt->FileHeader.TimeDateStamp, nt->OptionalHeader.SizeOfImage);
    S.Render = Sym(core, sect, ini, L"CExternalEffectGraph::Render");
    S.BlurVtbl = Sym(core, sect, ini, L"CBlurRenderingGraph::`vftable'");
    S.FlushD2D = Sym(core, sect, ini, L"CDrawingContext::FlushD2D");
    S.GetSize = Sym(core, sect, ini, L"CDrawListBitmap::GetSize");   // optional: without it the chain rule alone picks the source
    if (!S.Render || !S.BlurVtbl || !S.FlushD2D) return false;
    // D3D11 draw entry points are shared by every immediate context in the process; t_run filters them.
    {
        ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) { Log(L"blur: no d3d11 device"); return false; }
        void** vt = *(void***)ctx;
        bool ok = hook(vt[12], (void*)Hk_DrawIndexed, (void**)&o_DrawIndexed, L"DrawIndexed")
               && hook(vt[13], (void*)Hk_Draw, (void**)&o_Draw, L"Draw")
               && hook(vt[20], (void*)Hk_DrawIdxInst, (void**)&o_DrawIdxInst, L"DrawIndexedInstanced")
               && hook(vt[21], (void*)Hk_DrawInst, (void**)&o_DrawInst, L"DrawInstanced");
        ctx->Release(); dev->Release();
        if (!ok) return false;
    }
    if (!hook(S.Render, (void*)Hk_Render, (void**)&o_Render, L"ExternalEffectGraph::Render")) return false;
    g_on = true;
    wchar_t cfg[MAX_PATH];
    wcscpy_s(cfg, ini);
    wcscpy_s(wcsrchr(cfg, L'\\') + 1, 16, L"dwmx.ini");
    g_core = (char*)core;
    g_probeOn = GetPrivateProfileIntW(L"blur", L"probe", 0, cfg) != 0;
    if (g_probeOn) {
        if (void* f = Sym(core, sect, ini, L"CDrawingContext::SetEffectInputToTransparentBlack")) hook(f, (void*)Hk_Fallback, (void**)&o_Fallback, L"SetEffectInputToTransparentBlack");
        if (void* f = Sym(core, sect, ini, L"CDrawingContext::GetWindowBackgroundTreatmentEffectInput")) hook(f, (void*)Hk_WbtInput, (void**)&o_WbtInput, L"GetWindowBackgroundTreatmentEffectInput");
        Log(L"blur probe on");
    }
    g_canUse = (CanUse_t)Sym(core, sect, ini, L"CBackdropVisualImage::CanUseAsEffectInput");
    g_desktopTreeVtbl = Sym(core, sect, ini, L"CDesktopTree::`vftable'");
    bool want = g_canUse && g_desktopTreeVtbl && GetPrivateProfileIntW(L"blur", L"jelly", 1, cfg) != 0;
    if (want || g_probeOn)
        if (void* f = Sym(core, sect, ini, L"CVisual::GetBackdropVisualImage"))
            if (hook(f, (void*)Hk_GetBvi, (void**)&o_GetBvi, L"GetBackdropVisualImage")) { g_jellyFix = want; Log(L"jelly backdrop %s", want ? L"on" : L"off"); }
    return true;
}

void BlurSetConfig(const BlurConfig& c) {
    AcquireSRWLockExclusive(&g_cfgLock);
    g_cfg = c;
    ReleaseSRWLockExclusive(&g_cfgLock);
}

// Hooks are removed by the engine; GPU objects stay with the device (released when DWM's device goes away).
void BlurStop() { g_on = false; }
