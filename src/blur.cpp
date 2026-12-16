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

struct Region { float w, h; };   // used area at the top-left of a texture, in pixels

// One pass: sample `srv` (texture sw x sh, used region sr) into viewport (0,0,dw,dh) of `rtv`.
void Pass(ID3D11DeviceContext* c, ID3D11PixelShader* ps, ID3D11ShaderResourceView* srv, UINT sw, UINT sh, Region sr, ID3D11RenderTargetView* rtv, float dw, float dh, float offset) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(c->Map(K.cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        float* f = (float*)m.pData;
        float tx = 1.f / sw, ty = 1.f / sh;
        f[0] = tx; f[1] = ty; f[2] = offset; f[3] = 0;
        f[4] = tx * 0.5f; f[5] = ty * 0.5f; f[6] = sr.w * tx - tx * 0.5f; f[7] = sr.h * ty - ty * 0.5f;
        f[8] = 0; f[9] = 0; f[10] = sr.w * tx; f[11] = sr.h * ty;
        c->Unmap(K.cb, 0);
    }
    D3D11_VIEWPORT vp{ 0, 0, dw, dh, 0, 1 };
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

// Whole `src` texture -> region (0,0,ow,oh) of `out`, blur reach ~ `sigma` source pixels.
bool RunKawase(ID3D11DeviceContext* c, ID3D11ShaderResourceView* src, Region sreg, ID3D11RenderTargetView* out, float ow, float oh, float sigma, int* itersOut, float* offsetOut) {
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
    while (n > 1 && (sreg.w / (1 << n) < 2 || sreg.h / (1 << n) < 2)) n--;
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
    ID3D11ShaderResourceView* cur = src; UINT cw = sd.Width, ch = sd.Height; Region cr = sreg;
    std::vector<Region> regs; std::vector<Level*> lv;
    for (int i = 0; i < n && ok; i++) {
        Region nr{ max(1.f, ceilf(cr.w * 0.5f)), max(1.f, ceilf(cr.h * 0.5f)) };
        Level* l = GetLevel(i, (UINT)nr.w, (UINT)nr.h, fmt);
        if (!l) { ok = false; break; }
        Pass(c, K.down, cur, cw, ch, cr, l->rtv, nr.w, nr.h, offset);
        cur = l->srv; cw = l->w; ch = l->h; cr = nr;
        regs.push_back(nr); lv.push_back(l);
    }
    // Back up while the current level is still smaller than the output, then straight into the output.
    for (int i = (int)lv.size() - 2; i >= 0 && ok; i--) {
        if (cr.w >= ow && cr.h >= oh) break;
        Pass(c, K.up, cur, cw, ch, cr, lv[i]->rtv, regs[i].w, regs[i].h, offset);
        cur = lv[i]->srv; cw = lv[i]->w; ch = lv[i]->h; cr = regs[i];
    }
    if (ok) Pass(c, K.up, cur, cw, ch, cr, out, ow, oh, offset);
    c->ClearState();
    c1->SwapDeviceContextState(prev, nullptr);
    if (prev) prev->Release();
    c1->Release();
    return ok;
}

// ---------- recording the graph ----------
struct GraphRun {
    ID3D11DeviceContext* ctx = nullptr;
    ID3D11ShaderResourceView* src = nullptr;   // input of the first draw
    ID3D11RenderTargetView* out = nullptr;     // target of the last draw
    UINT srcW = 0, srcH = 0, outW = 0, outH = 0;
    float regW = 0, regH = 0;                  // used region of the last target
    float prescale = 1;
    int draws = 0;
    bool log = false;
};
thread_local GraphRun* t_run;

void TexSize(ID3D11View* v, UINT* w, UINT* h) {
    *w = *h = 0; if (!v) return;
    ID3D11Resource* r = nullptr; v->GetResource(&r);
    ID3D11Texture2D* t = nullptr;
    if (r && SUCCEEDED(r->QueryInterface(&t))) { D3D11_TEXTURE2D_DESC d; t->GetDesc(&d); *w = d.Width; *h = d.Height; t->Release(); }
    if (r) r->Release();
}

void Record(ID3D11DeviceContext* c) {
    GraphRun* g = t_run;
    if (!g) return;
    ID3D11ShaderResourceView* srv = nullptr; c->PSGetShaderResources(0, 1, &srv);
    ID3D11RenderTargetView* rtv = nullptr; c->OMGetRenderTargets(1, &rtv, nullptr);
    UINT iw, ih, ow, oh; TexSize(srv, &iw, &ih); TexSize(rtv, &ow, &oh);
    if (g->log) {
        D3D11_VIEWPORT vp{}; UINT nvp = 1; c->RSGetViewports(&nvp, &vp);
        Log(L"    draw #%d in %ux%u -> out %ux%u vp %.0fx%.0f", g->draws + 1, iw, ih, ow, oh, vp.Width, vp.Height);
    }
    if (g->draws == 0) {
        g->ctx = c; g->src = srv; srv = nullptr; g->srcW = iw; g->srcH = ih;
        g->regW = iw * g->prescale; g->regH = ih * g->prescale;   // the first draw applies the prescale
    } else {
        if (ow * 2 <= iw + 2) g->regW *= 0.5f;                     // later draws halve a dimension or keep it
        if (oh * 2 <= ih + 2) g->regH *= 0.5f;
    }
    SafeRelease(g->out);
    g->out = rtv; rtv = nullptr;
    g->outW = ow; g->outH = oh;
    g->draws++;
    if (srv) srv->Release();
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

HRESULT __fastcall Hk_Render(void* graph, void* dctx, void* src, void* dst) {
    if (!g_on || *(void**)graph != S.BlurVtbl) return o_Render(graph, dctx, src, dst);
    BlurConfig c = Cfg();
    if (!c.enabled) return o_Render(graph, dctx, src, dst);
    GraphRun run;
    float sigma = 0;
    __try {
        float* gp = (float*)((char*)graph + 0x620);
        sigma = gp[0];
        run.prescale = gp[4] > 0 && gp[4] <= 1 ? gp[4] : 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return o_Render(graph, dctx, src, dst); }
    run.log = c.log && GetTickCount() - g_lastLog > 2000;
    if (run.log) g_lastLog = GetTickCount();
    // Everything drawn before the graph must already be on the context, so the graph's draws are what we see.
    ((Flush_t)S.FlushD2D)(dctx);
    t_run = &run;
    HRESULT hr = o_Render(graph, dctx, src, dst);
    ((Flush_t)S.FlushD2D)(dctx);
    t_run = nullptr;
    if (SUCCEEDED(hr) && run.draws > 0 && run.src && run.out && run.regW >= 1 && run.regH >= 1) {
        float fullSigma = sigma / run.prescale * c.strength;
        int iters = 0; float offset = 0;
        bool ok = false;
        __try { ok = RunKawase(run.ctx, run.src, Region{ (float)run.srcW, (float)run.srcH }, run.out, run.regW, run.regH, fullSigma, &iters, &offset); }
        __except (EXCEPTION_EXECUTE_HANDLER) { Log(L"blur: kawase faulted; disabled"); g_on = false; }
        if (run.log) Log(L"blur graph: %d draws, src %ux%u, sigma %.1f -> kawase %s (%d levels, offset %.2f) into %.1fx%.1f of %ux%u",
                         run.draws, run.srcW, run.srcH, fullSigma, ok ? L"ok" : L"FAILED", iters, offset, run.regW, run.regH, run.outW, run.outH);
    }
    SafeRelease(run.src);
    SafeRelease(run.out);
    return hr;
}

} // namespace

bool BlurStart(const wchar_t* ini, BlurHook hook) {
    HMODULE core = GetModuleHandleW(L"dwmcore.dll");
    if (!core) { Log(L"blur: dwmcore.dll not loaded"); return false; }
    auto nt = (IMAGE_NT_HEADERS*)((char*)core + ((IMAGE_DOS_HEADER*)core)->e_lfanew);
    wchar_t sect[64];
    swprintf(sect, 64, L"dwmcore.dll-%08X-%08X", nt->FileHeader.TimeDateStamp, nt->OptionalHeader.SizeOfImage);
    S.Render = Sym(core, sect, ini, L"CExternalEffectGraph::Render");
    S.BlurVtbl = Sym(core, sect, ini, L"CBlurRenderingGraph::`vftable'");
    S.FlushD2D = Sym(core, sect, ini, L"CDrawingContext::FlushD2D");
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
    return true;
}

void BlurSetConfig(const BlurConfig& c) {
    AcquireSRWLockExclusive(&g_cfgLock);
    g_cfg = c;
    ReleaseSRWLockExclusive(&g_cfgLock);
}

// Hooks are removed by the engine; GPU objects stay with the device (released when DWM's device goes away).
void BlurStop() { g_on = false; }
