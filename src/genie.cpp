// Window mesh warping inside DWM (genie minimize/restore; the base for wobbly windows).
//
// uDWM draws an animating window through CTopLevelWindow3D: its render data is
//   PushTransform(matrix) PushTransform(scale 1/w,1/h) DrawBitmap(CVI of the window) Pop Pop
// where the CVI (cached visual image) is a copy of the window's visual tree. We replace the DrawBitmap with
// DrawMesh2D(grid, same CVI) - the primitive uDWM itself uses for touch-drag feedback - and move the grid's
// vertices every frame. The matrix is pinned to the window's rest placement, so CVI pixels map 1:1 to the screen
// with an offset: screen = cvi + (L, T).
#include "genie.h"
#include <cmath>
#include <utility>
#include <vector>
#include <unordered_map>

void Log(const wchar_t* fmt, ...);

namespace {

struct Vec3 { float x, y, z; };
struct M4 { float m[4][4]; };
struct P3 { float x, y, z; };
struct P2 { float x, y; };
struct RectF { float l, t, r, b; };

using CreateTransformMatrix_t = void(__fastcall*)(void* t3d, M4* out, Vec3* pivot, Vec3* rot, Vec3* tr, Vec3* origin, Vec3* scale);
using EnsureSecondary_t = HRESULT(__fastcall*)(void* t3d, bool flag);
using GetAnimationIds_t = HRESULT(__fastcall*)(void* unused, int type, int* storyboard, int* target);
using SendSetOpacity_t = HRESULT(__fastcall*)(void* visual, double opacity);
using EnsureRenderData_t = HRESULT(__fastcall*)(void* t3d);
using DrawBitmapCreate_t = HRESULT(__fastcall*)(void* image, void** out);
using CviUpdate_t = HRESULT(__fastcall*)(void* cvi, const RectF* rect, void* a3, void* a4, void* a5, void* a6, int a7);
using SetClip_t = HRESULT(__fastcall*)(void* visualProxy, void* geometry);
using CreateProxy_t = HRESULT(__fastcall*)(void* compositor, void** out);
using MeshUpdate_t = HRESULT(__fastcall*)(void* mesh, void* unused, const P3* pos, const P2* uv, UINT count, const UINT* idx, UINT idxCount);
using GroupUpdate_t = HRESULT(__fastcall*)(void* group, void* child);
using DrawMeshCreate_t = HRESULT(__fastcall*)(void* geometryGroup, void* image, void** out);
using ClearInstructions_t = void(__fastcall*)(void* rdv);
using Release_t = ULONG(__fastcall*)(void* obj);

GenieSyms S;
CreateTransformMatrix_t o_CreateTransformMatrix;
EnsureSecondary_t o_EnsureSecondary;
GetAnimationIds_t o_GetAnimationIds;
SendSetOpacity_t o_SendSetOpacity;
EnsureRenderData_t o_EnsureRenderData;
DrawBitmapCreate_t o_DrawBitmapCreate;
CviUpdate_t o_CviUpdate;
SetClip_t o_SetClip;

volatile bool g_on;
GenieConfig g_cfg;
SRWLOCK g_cfgLock = SRWLOCK_INIT;
thread_local void* t_lastT3d;     // set by EnsureSecondaryWindowRepresentation, consumed by GetAnimationIds
thread_local void* t_ensure;      // CTopLevelWindow3D inside EnsureRenderData

enum { ANIM_MINIMIZE = 3, ANIM_RESTORE = 5 };

struct Warp {
    int type = 0;
    LARGE_INTEGER t0{};
    DWORD duration = 500;
    bool haveRest = false;
    M4 rest{};
    float L = 0, T = 0;            // screen = cvi + (L, T)
    RectF cvi{};                   // CVI image rect (texture pixels)
    void* mesh = nullptr;          // CMeshGeometry2dProxy*
    void* group = nullptr;         // CGeometry2dGroupProxy*
    bool drawn = false;            // our DrawMesh2D is in the render data
    double opacity = 1;
};
std::unordered_map<void*, Warp> g_warps;      // CTopLevelWindow3D* -> state (DWM UI thread only)
std::unordered_map<void*, RectF> g_cviRects;  // CCachedVisualImageProxy* -> image rect
std::vector<P3> g_pos;
std::vector<P2> g_uv;
std::vector<UINT> g_idx;

GenieConfig Cfg() { AcquireSRWLockShared(&g_cfgLock); GenieConfig c = g_cfg; ReleaseSRWLockShared(&g_cfgLock); return c; }

double NowMs(const LARGE_INTEGER& since) {
    LARGE_INTEGER f, n; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&n);
    return (n.QuadPart - since.QuadPart) * 1000.0 / f.QuadPart;
}
float Clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
float Smooth(float v) { v = Clamp01(v); return v * v * (3 - 2 * v); }
float Lerp(float a, float b, float t) { return a + (b - a) * t; }
float SmoothEdge(float v) { v = Clamp01(v); return v * v * v * (v * (v * 6 - 15) + 10); }   // smootherstep
void* Compositor() { return *(void**)((char*)*S.DesktopManagerInstance + 0x30); }
void Rel(void*& p) { if (p) { ((Release_t)S.Release)(p); p = nullptr; } }

// Genie: the window pours through a funnel that narrows from the window to the taskbar button.
// Computed in a frame whose "along" axis points from the window toward the button.
struct Frame {
    bool vertical = true, flip = false;
    float A(float x, float y) const { float a = vertical ? y : x; return flip ? -a : a; }
    float C(float x, float y) const { return vertical ? x : y; }
    void Out(float a, float c, float* x, float* y) const { if (flip) a = -a; if (vertical) { *x = c; *y = a; } else { *x = a; *y = c; } }
};

void BuildIndices(int n) {
    if (g_idx.size() == (size_t)n * n * 6) return;
    int vn = n + 1;
    g_idx.clear();
    for (int j = 0; j < n; j++) for (int i = 0; i < n; i++) {
        UINT a = j * vn + i, b = a + 1, c = a + vn, d = c + 1;
        g_idx.insert(g_idx.end(), { a, b, c, b, d, c });
    }
}

// p = 0: the window as is; p = 1: inside the button.
void BuildGrid(int n, const Warp& w, const RECT& button, float p, const GenieConfig& cfg) {
    int vn = n + 1;
    g_pos.resize(vn * vn); g_uv.resize(vn * vn);
    BuildIndices(n);
    bool flat = p <= 0 || IsRectEmpty(&button);
    float sx0 = w.L + w.cvi.l, sy0 = w.T + w.cvi.t, sx1 = w.L + w.cvi.r, sy1 = w.T + w.cvi.b;   // window on screen
    float bcx = (button.left + button.right) * 0.5f, bcy = (button.top + button.bottom) * 0.5f;
    float wcx = (sx0 + sx1) * 0.5f, wcy = (sy0 + sy1) * 0.5f;
    Frame f;
    f.vertical = fabsf(bcy - wcy) >= fabsf(bcx - wcx) * 0.5f;   // taskbar at the bottom/top unless clearly sideways
    f.flip = f.vertical ? bcy < wcy : bcx < wcx;
    float wa0 = f.A(sx0, sy0), wa1 = f.A(sx1, sy1); if (wa0 > wa1) std::swap(wa0, wa1);
    float wc0 = f.C(sx0, sy0), wc1 = f.C(sx1, sy1);
    float ba0 = f.A((float)button.left, (float)button.top), ba1 = f.A((float)button.right, (float)button.bottom); if (ba0 > ba1) std::swap(ba0, ba1);
    float bc0 = f.C((float)button.left, (float)button.top), bc1 = f.C((float)button.right, (float)button.bottom);
    // Phase 1 (bend): the near edge stretches to the button and narrows, the sides become S-curves.
    // Phase 2 (pour): the far edge runs down the same channel into the button.
    float bend = Smooth(p / cfg.neckPhase);
    float pour = Smooth((p - cfg.neckPhase * 0.55f) / (1 - cfg.neckPhase * 0.55f));
    float sink = (ba0 + ba1) * 0.5f;                       // everything ends in the middle of the button
    float nearEdge = Lerp(wa1, sink, bend), farEdge = Lerp(wa0, sink, pour);
    if (farEdge > nearEdge) farEdge = nearEdge;
    float channel = ba0 - wa0; if (channel < 1) channel = 1;
    for (int j = 0; j < vn; j++) {
        for (int i = 0; i < vn; i++) {
            float u = (float)i / n, v = (float)j / n;
            float tx = Lerp(w.cvi.l, w.cvi.r, u), ty = Lerp(w.cvi.t, w.cvi.b, v);
            g_uv[j * vn + i] = (cfg.test & 15) == 2 ? P2{ u, v } : P2{ tx, ty };
            if (flat) { g_pos[j * vn + i] = { tx, ty, 0 }; continue; }
            float sx = w.L + tx, sy = w.T + ty;
            float a = f.A(sx, sy), c = f.C(sx, sy);
            float along = (a - wa0) / (wa1 - wa0);             // 0 far edge .. 1 near edge (toward the button)
            float rowA = Lerp(farEdge, nearEdge, along);
            float k = SmoothEdge((rowA - wa0) / channel);      // S-curve of the channel walls
            float lo = Lerp(wc0, Lerp(wc0, bc0, k), bend), hi = Lerp(wc1, Lerp(wc1, bc1, k), bend);
            float cc = Lerp(lo, hi, (c - wc0) / (wc1 - wc0));
            float ox, oy; f.Out(rowA, cc, &ox, &oy);
            g_pos[j * vn + i] = { ox - w.L, oy - w.T, 0 };
        }
    }
}

void EndWarp(Warp& w) { Rel(w.group); Rel(w.mesh); }

HRESULT EnsureMesh(Warp& w) {
    if (w.mesh) return S_OK;
    void* comp = Compositor();
    HRESULT hr = ((CreateProxy_t)S.CreateMeshGeometry2dProxy)(comp, &w.mesh);
    if (SUCCEEDED(hr)) hr = ((CreateProxy_t)S.CreateGeometry2dGroupProxy)(comp, &w.group);
    if (SUCCEEDED(hr)) hr = ((GroupUpdate_t)S.Geometry2dGroupUpdate)(w.group, w.mesh);
    if (FAILED(hr)) EndWarp(w);
    return hr;
}

HRESULT PushMesh(Warp& w, const RECT& button, float p, const GenieConfig& c) {
    BuildGrid(c.grid, w, button, p, c);
    return ((MeshUpdate_t)S.MeshGeometry2dUpdate)(w.mesh, nullptr, g_pos.data(), g_uv.data(), (UINT)g_pos.size(), g_idx.data(), (UINT)g_idx.size());
}

HRESULT __fastcall Hk_EnsureSecondary(void* t3d, bool flag) {
    t_lastT3d = t3d;
    return o_EnsureSecondary(t3d, flag);
}

HRESULT __fastcall Hk_GetAnimationIds(void* unused, int type, int* sb, int* tgt) {
    HRESULT hr = o_GetAnimationIds(unused, type, sb, tgt);
    void* t3d = t_lastT3d;
    t_lastT3d = nullptr;
    if (!g_on || !t3d) return hr;
    __try {
        auto it = g_warps.find(t3d);
        if (it != g_warps.end()) { EndWarp(it->second); g_warps.erase(it); }
        GenieConfig c = Cfg();
        if (!c.enabled || (type != ANIM_MINIMIZE && type != ANIM_RESTORE)) return hr;
        Warp w;
        w.type = type;
        QueryPerformanceCounter(&w.t0);
        w.duration = c.duration;
        g_warps[t3d] = w;
        if (!(c.test & 128)) ((ClearInstructions_t)S.ClearInstructions)(t3d);   // rebuild: our DrawMesh2D replaces the DrawBitmap
        if (c.log) Log(L"genie start %p type=%d", t3d, type);
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log(L"genie start faulted; disabled"); g_on = false; }
    return hr;
}

HRESULT __fastcall Hk_EnsureRenderData(void* t3d) {
    void* prev = t_ensure;
    t_ensure = t3d;
    HRESULT hr = o_EnsureRenderData(t3d);
    t_ensure = prev;
    return hr;
}

HRESULT __fastcall Hk_CviUpdate(void* cvi, const RectF* rect, void* a3, void* a4, void* a5, void* a6, int a7) {
    if (rect) g_cviRects[cvi] = *rect;
    return o_CviUpdate(cvi, rect, a3, a4, a5, a6, a7);
}

HRESULT __fastcall Hk_DrawBitmapCreate(void* image, void** out) {
    void* t3d = t_ensure;
    auto it = (g_on && t3d) ? g_warps.find(t3d) : g_warps.end();
    if (it == g_warps.end()) return o_DrawBitmapCreate(image, out);
    Warp& w = it->second;
    __try {
        auto r = g_cviRects.find(image);
        if (r == g_cviRects.end()) { Log(L"genie: unknown CVI %p", image); g_warps.erase(it); return o_DrawBitmapCreate(image, out); }
        w.cvi = r->second;
        GenieConfig c = Cfg();
        HRESULT hr = EnsureMesh(w);
        if (SUCCEEDED(hr)) { RECT none{}; hr = PushMesh(w, none, 0, c); }
        if (SUCCEEDED(hr)) hr = (c.test & 15) == 3 ? o_DrawBitmapCreate(image, out) : ((DrawMeshCreate_t)S.DrawMesh2DCreate)(w.group, image, out);
        if (c.log) Log(L"genie mesh %p cvi=%.0f,%.0f,%.0f,%.0f hr=%08X", t3d, w.cvi.l, w.cvi.t, w.cvi.r, w.cvi.b, hr);
        if (SUCCEEDED(hr)) { w.drawn = true; return hr; }
        EndWarp(w); g_warps.erase(it);
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log(L"genie mesh faulted; disabled"); g_on = false; }
    return o_DrawBitmapCreate(image, out);
}

void __fastcall Hk_CreateTransformMatrix(void* t3d, M4* out, Vec3* pivot, Vec3* rot, Vec3* tr, Vec3* origin, Vec3* scale) {
    auto it = g_on ? g_warps.find(t3d) : g_warps.end();
    if (it == g_warps.end() || !it->second.drawn) { o_CreateTransformMatrix(t3d, out, pivot, rot, tr, origin, scale); return; }
    Warp& w = it->second;
    __try {
        if (!w.haveRest) {
            // Minimize: DWM's own first frame is the window. Restore: the window is back, neutral arguments.
            if (w.type == ANIM_MINIMIZE) o_CreateTransformMatrix(t3d, &w.rest, pivot, rot, tr, origin, scale);
            else {
                Vec3 z1{}, z2{}, z3{}, z4{}, one{ 1, 1, 1 };
                o_CreateTransformMatrix(t3d, &w.rest, &z1, &z2, &z3, &z4, &one);
            }
            w.L = w.rest.m[3][0]; w.T = w.rest.m[3][1];
            w.haveRest = true;
        }
        GenieConfig c = Cfg();
        if (c.test & 16) o_CreateTransformMatrix(t3d, out, pivot, rot, tr, origin, scale); else *out = w.rest;
        RECT button = *(RECT*)((char*)t3d + 0x100);
        float t = (float)(NowMs(w.t0) / max(w.duration, 1ul));
        float p = w.type == ANIM_MINIMIZE ? Clamp01(t) : 1 - Clamp01(t);
        if (c.test) p = 0;
        HRESULT hr = PushMesh(w, button, p, c);
        if (FAILED(hr)) Log(L"genie mesh update hr=%08X", hr);
        w.opacity = 1 - Smooth((p - 0.85f) / 0.15f);
        if (c.log) Log(L"genie %p p=%.2f LT=%.0f,%.0f button=%d,%d,%d,%d", t3d, p, w.L, w.T, button.left, button.top, button.right, button.bottom);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log(L"genie frame faulted; disabled");
        g_on = false;
        o_CreateTransformMatrix(t3d, out, pivot, rot, tr, origin, scale);
    }
}

// DWM fades the window during minimize/restore; the genie keeps it opaque until it is inside the button.
HRESULT __fastcall Hk_SendSetOpacity(void* visual, double opacity) {
    auto it = g_on ? g_warps.find(visual) : g_warps.end();
    if (it != g_warps.end() && it->second.drawn && !(Cfg().test & 32)) opacity = it->second.opacity;
    return o_SendSetOpacity(visual, opacity);
}

// DWM also clips the window to a rectangle that shrinks toward the button; the mesh shapes itself.
HRESULT __fastcall Hk_SetClip(void* proxy, void* geometry) {
    if (g_on && geometry && !(Cfg().test & 64)) {
        for (auto& [t3d, w] : g_warps)
            if (w.drawn && *(void**)((char*)t3d + 0x10) == proxy) { geometry = nullptr; break; }
    }
    return o_SetClip(proxy, geometry);
}

} // namespace

bool GenieStart(const GenieSyms& syms, GenieHook hook) {
    S = syms;
    for (void** p = (void**)&S; p < (void**)(&S + 1); p++) if (!*p) { Log(L"genie: symbols incomplete (#%d)", (int)(p - (void**)&S)); return false; }
    // Debug: [animations] genie_nohook = bitmask of hooks to leave out.
    wchar_t ini[MAX_PATH]; ExpandEnvironmentStringsW(L"%ProgramData%\\dwmx\\dwmx.ini", ini, MAX_PATH);
    int skip = GetPrivateProfileIntW(L"animations", L"genie_nohook", 0, ini);
    struct { void* t; void* d; void** o; const wchar_t* n; } hs[] = {
        { S.CreateTransformMatrix, (void*)Hk_CreateTransformMatrix, (void**)&o_CreateTransformMatrix, L"CreateTransformMatrix" },
        { S.EnsureSecondaryWindowRepresentation, (void*)Hk_EnsureSecondary, (void**)&o_EnsureSecondary, L"EnsureSecondary" },
        { S.GetAnimationIds, (void*)Hk_GetAnimationIds, (void**)&o_GetAnimationIds, L"GetAnimationIds" },
        { S.SendSetOpacity, (void*)Hk_SendSetOpacity, (void**)&o_SendSetOpacity, L"SendSetOpacity" },
        { S.EnsureRenderData, (void*)Hk_EnsureRenderData, (void**)&o_EnsureRenderData, L"EnsureRenderData" },
        { S.DrawBitmapCreate, (void*)Hk_DrawBitmapCreate, (void**)&o_DrawBitmapCreate, L"DrawBitmapCreate" },
        { S.CviUpdate, (void*)Hk_CviUpdate, (void**)&o_CviUpdate, L"CviUpdate" },
        { S.SetClip, (void*)Hk_SetClip, (void**)&o_SetClip, L"SetClip" },
    };
    bool ok = true;
    for (int i = 0; i < (int)(sizeof(hs) / sizeof(hs[0])); i++) {
        if (skip & (1 << i)) { *hs[i].o = hs[i].t; Log(L"genie: %s not hooked (debug)", hs[i].n); continue; }
        ok = ok && hook(hs[i].t, hs[i].d, hs[i].o, hs[i].n);
    }
    g_on = ok;
    return ok;
}

void GenieSetConfig(const GenieConfig& c) {
    AcquireSRWLockExclusive(&g_cfgLock);
    g_cfg = c;
    if (g_cfg.grid < 1) g_cfg.grid = 1;
    if (g_cfg.grid > 64) g_cfg.grid = 64;
    ReleaseSRWLockExclusive(&g_cfgLock);
}

// Called with hooks still active, before they are removed. Render data that still holds our DrawMesh2D keeps
// its own references to the mesh; it is dropped with the window's next render data rebuild.
void GenieStop() {
    g_on = false;
    for (auto& [t3d, w] : g_warps) EndWarp(w);
    g_warps.clear();
}
