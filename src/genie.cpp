// SPDX-License-Identifier: GPL-2.0-or-later
// Window mesh warping inside DWM (genie minimize/restore; the base for wobbly windows).
//
// uDWM draws an animating window through CTopLevelWindow3D: its render data is
//   PushTransform(matrix) PushTransform(scale 1/w,1/h) DrawBitmap(CVI of the window) Pop Pop
// where the CVI (cached visual image) is a copy of the window's visual tree. We replace the DrawBitmap with
// DrawMesh2D(grid, same CVI) - the primitive uDWM itself uses for touch-drag feedback - and move the grid's
// vertices every frame. The matrix is pinned to the window's rest placement, so CVI pixels map 1:1 to the screen
// with an offset: screen = cvi + (L, T).
#include "genie.h"
#include "blur.h"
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
using OffsetUpdated_t = HRESULT(__fastcall*)(void* t3d, bool flag);
using StartAnimation_t = HRESULT(__fastcall*)(void* t3d, int type);
using ValidateVisual_t = HRESULT(__fastcall*)(void* t3d);
using GlobalTime_t = HRESULT(__fastcall*)(void* visual);
using TlwShowWindow_t = HRESULT(__fastcall*)(void* tlw, bool show);
using StopAnimation_t = HRESULT(__fastcall*)(void* t3d);
using Unhide_t = void(__fastcall*)(void* visual);
using MatrixUpdate_t = HRESULT(__fastcall*)(void* matrix, const float* m3x2);
using SetTransform_t = HRESULT(__fastcall*)(void* visualProxy, void* transform);
using BackdropType_t = int(__fastcall*)(void* tlw);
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
OffsetUpdated_t o_OffsetUpdated;
ValidateVisual_t o_ValidateVisual;

volatile bool g_on;
GenieConfig g_cfg;
SRWLOCK g_cfgLock = SRWLOCK_INIT;
thread_local void* t_lastT3d;     // set by EnsureSecondaryWindowRepresentation, consumed by GetAnimationIds
thread_local void* t_ensure;      // CTopLevelWindow3D inside EnsureRenderData

enum { ANIM_MINIMIZE = 3, ANIM_RESTORE = 5, ANIM_MOVE_START = 10, ANIM_MOVE_END = 11 };
enum { KIND_GENIE = 0, KIND_WOBBLE = 1 };
constexpr int WN = 4;                 // wobble control cells per side
constexpr int WV = WN + 1;

struct Wobble {
    float dx[WV * WV]{}, dy[WV * WV]{}, vx[WV * WV]{}, vy[WV * WV]{};
    int anchor = -1;               // control point that follows the cursor (-1 after the drag)
    bool haveLT = false;
    float lastL = 0, lastT = 0;
    LARGE_INTEGER last{};
    int w0 = 0, h0 = 0;            // window size when the drag began (a change means a resize)
    bool endRequested = false, ending = false, finished = false;
    bool registered = false;       // on DWM's global frame timer
    LARGE_INTEGER settle0{};
    bool haveOrigin = false, loggedOrigin = false;
    bool stopNow = false;          // resized: stop DWM's move animation on the next validate
    float ox = 0, oy = 0;
    bool real = false;             // window with blur: the real window is shown and transformed, the image is not
    char* tlw = nullptr;           // its CTopLevelWindow, once shown
    void* matrix = nullptr;        // CMatrixTransformProxy* on it
    bool live = false;             // window with blur, jelly: keep the backdrop inside the image live (KeepLive)
    char* ghost = nullptr;         // CTopLevelWindow kept in the desktop tree at GHOST opacity
    void* image = nullptr;         // our references: the image being drawn and the visual it shows
    void* root = nullptr;
    int pin = -1;                  // the grabbed control point, kept under the cursor
    float liftX = 0, liftY = 0;    // DWM's move-storyboard translation baked into the matrix          // CVI texel (0,0) relative to DWM's matrix origin, from DWM's own window rect
};

struct Warp {
    int kind = KIND_GENIE;
    Wobble wob;
    HWND hwnd = nullptr;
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
struct CviSource { void* root; ULONGLONG at; };
std::unordered_map<void*, CviSource> g_cviRoots;   // CCachedVisualImageProxy* -> the visual it shows (no reference)
constexpr double GHOST = 0.004;               // below one 8-bit step: drawn by dwmcore, invisible on screen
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


// ---- wobbly windows ----

HWND HwndOf(void* t3d) {
    __try {
        char* wd = *(char**)((char*)t3d + 0x120);
        return wd ? *(HWND*)(wd + 0x28) : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

bool InMoveDrag(HWND h) {
    if (!h) return false;
    if (GetPropW(h, L"dwmx.testdrag")) return true;   // dwmxtest wobble drives a drag without the mouse
    GUITHREADINFO gi{ sizeof(gi) };
    if (!GetGUIThreadInfo(GetWindowThreadProcessId(h, nullptr), &gi) || !(gi.flags & GUI_INMOVESIZE) || !gi.hwndMoveSize) return false;
    return gi.hwndMoveSize == h || GetAncestor(gi.hwndMoveSize, GA_ROOT) == h;
}

void StepWobble(Wobble& b, float dL, float dT, float dt, const GenieConfig& c) {
    // The window moved by (dL, dT): free points stay where they were in screen space.
    for (int i = 0; i < WV * WV; i++) if (i != b.anchor) { b.dx[i] -= dL; b.dy[i] -= dT; }
    const float h = 1.f / 480;
    int steps = (int)(dt / h) + 1; if (steps > 48) steps = 48;
    float hh = dt / steps;
    float ax[WV * WV], ay[WV * WV];
    for (int s = 0; s < steps; s++) {
        for (int j = 0; j < WV; j++) for (int i = 0; i < WV; i++) {
            int k = j * WV + i;
            float fx = -c.wobblyRestore * b.dx[k] - c.wobblyDamping * b.vx[k];
            float fy = -c.wobblyRestore * b.dy[k] - c.wobblyDamping * b.vy[k];
            const int nb[4][2] = { { i - 1, j }, { i + 1, j }, { i, j - 1 }, { i, j + 1 } };
            for (auto& q : nb) {
                if (q[0] < 0 || q[0] >= WV || q[1] < 0 || q[1] >= WV) continue;
                int m = q[1] * WV + q[0];
                fx += c.wobblyStiffness * (b.dx[m] - b.dx[k]);
                fy += c.wobblyStiffness * (b.dy[m] - b.dy[k]);
            }
            ax[k] = fx; ay[k] = fy;
        }
        for (int k = 0; k < WV * WV; k++) {
            if (k == b.anchor) { b.dx[k] = b.dy[k] = b.vx[k] = b.vy[k] = 0; continue; }
            b.vx[k] += ax[k] * hh; b.vy[k] += ay[k] * hh;
            b.dx[k] += b.vx[k] * hh; b.dy[k] += b.vy[k] * hh;
        }
    }
}

float CatmullRom(float p0, float p1, float p2, float p3, float t) {
    return 0.5f * ((2 * p1) + (-p0 + p2) * t + (2 * p0 - 5 * p1 + 4 * p2 - p3) * t * t + (-p0 + 3 * p1 - 3 * p2 + p3) * t * t * t);
}

float SampleField(const float* f, float u, float v) {
    float gx = u * WN, gy = v * WN;
    int ix = (int)gx, iy = (int)gy;
    if (ix > WN - 1) ix = WN - 1;
    if (iy > WN - 1) iy = WN - 1;
    float fx = gx - ix, fy = gy - iy;
    auto at = [&](int x, int y) { x = x < 0 ? 0 : x > WN ? WN : x; y = y < 0 ? 0 : y > WN ? WN : y; return f[y * WV + x]; };
    float r[4];
    for (int m = 0; m < 4; m++) r[m] = CatmullRom(at(ix - 1, iy - 1 + m), at(ix, iy - 1 + m), at(ix + 1, iy - 1 + m), at(ix + 2, iy - 1 + m), fx);
    return CatmullRom(r[0], r[1], r[2], r[3], fy);
}

void BuildWobbleGrid(int n, const Warp& w, float fade) {
    int vn = n + 1;
    g_pos.resize(vn * vn); g_uv.resize(vn * vn);
    BuildIndices(n);
    for (int j = 0; j < vn; j++) for (int i = 0; i < vn; i++) {
        // The image's texels run from (0,0) to its size; (cvi.l, cvi.t) is only where its corner sits relative to the
        // window. Cover all of it: starting at cvi.l cut the shadow off by its margin on the right and at the bottom.
        // The springs keep their old mapping, so every point of the window moves exactly as before.
        float cw = w.cvi.r - w.cvi.l, ch = w.cvi.b - w.cvi.t;
        float tx = cw * i / n, ty = ch * j / n;
        float u = cw > 0 ? Clamp01((tx - w.cvi.l) / cw) : 0, v = ch > 0 ? Clamp01((ty - w.cvi.t) / ch) : 0;
        // DWM's move storyboard lifts the window by its translation (0,4) in this matrix; the real window has no
        // lift, so take it out or the window jumps by it when DWM swaps the real window back in.
        float px = tx - w.wob.liftX, py = ty - w.wob.liftY;
        g_uv[j * vn + i] = { tx, ty };
        g_pos[j * vn + i] = { px + SampleField(w.wob.dx, u, v) * fade, py + SampleField(w.wob.dy, u, v) * fade, 0 };
    }
}


void* g_wobblePending;   // t3d we are starting a move animation for
std::unordered_map<void*, RECT> g_lastRect;   // t3d -> DWM's window rect at its last offset change

// ---- wobble of a window with blur ----
// A backdrop (Mica, Acrylic, an app's own host-backdrop brush) is only right while dwmcore draws the real window on the
// desktop: in the cached image it is missing or stale. So for such windows the image is kept but fully transparent
// (DWM's animation machinery and our springs run on it unchanged), and the real window is shown and follows the springs
// through an ordinary 2D transform. That can stretch, lean and lag, not bend. uDWM calls on its UI thread only.
char* TlwOf(void* t3d) {
    char* wd = *(char**)((char*)t3d + 0x120);
    return wd ? *(char**)(wd + 0x1b8) : nullptr;
}

bool HasGlass(void* t3d, HWND h) {
    char* tlw = TlwOf(t3d);
    if (!tlw || *(void**)(tlw + 0x38)) return false;               // DWM already transforms this window: leave that alone
    int set = *(int*)(*(char**)((char*)t3d + 0x120) + 0xcc);        // DWMWA_SYSTEMBACKDROP_TYPE as the app set it, 0 = auto
    int type = ((BackdropType_t)S.GetBackdropType)(tlw);
    void* accent = *(void**)(tlw + 0x100);                         // CAccent: SetWindowCompositionAttribute blur
    LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    if (Cfg().log) Log(L"wobble glass? hwnd=%p set=%d type=%d accent=%p ex=%08X", h, set, type, accent, (UINT)ex);
    // Auto reports Mica (2) for every ordinary window with a frame: that is its title bar, not glass.
    if (set > 1 || type > 2) return true;
    if (accent) return true;
    return (ex & WS_EX_NOREDIRECTIONBITMAP) != 0;                   // composes itself (Terminal, WinUI): may hold its own acrylic
}

// DWM hides the real window for the animation, again on every validate: undo the visibility part exactly the way its
// ShowWindow(true) does, so its own bookkeeping stays right.
void ShowReal(void* t3d, Warp& w) {
    char* tlw = TlwOf(t3d);
    if (!w.drawn || !tlw || !(tlw[0xc8] & 1) || *(int*)(tlw + 0x28) <= 0) return;
    if (!w.wob.tlw) { w.wob.tlw = tlw; o_SendSetOpacity(t3d, 0); }
    ((Unhide_t)S.VisualUnhide)(tlw);
    tlw[0xc8] &= ~1;
}

// The 2D transform closest to the spring field (least squares over the control points), in window pixels.
void PushReal(void* t3d, Warp& w, float fade) {
    Wobble& b = w.wob;
    char* tlw = TlwOf(t3d);
    if (!tlw) return;
    if (!b.matrix) {
        if (FAILED(((CreateProxy_t)S.CreateMatrixTransformProxy)(Compositor(), &b.matrix)) || !b.matrix) return;
        if (FAILED(((SetTransform_t)S.SetTransform)(*(void**)(tlw + 0x10), b.matrix))) { Rel(b.matrix); return; }
    }
    float ax = 0, bx = 0, cx = 0, ay = 0, by = 0, cy = 0, uu = 0;
    for (int j = 0; j < WV; j++) for (int i = 0; i < WV; i++) {
        int k = j * WV + i; float u = (float)i / WN - .5f, v = (float)j / WN - .5f;
        ax += b.dx[k]; bx += b.dx[k] * u; cx += b.dx[k] * v;
        ay += b.dy[k]; by += b.dy[k] * u; cy += b.dy[k] * v;
        uu += u * u;
    }
    const float n = WV * WV;
    ax /= n; ay /= n; bx /= uu; cx /= uu; by /= uu; cy /= uu;
    // The grabbed point stays under the cursor; after release that hold fades out instead of letting go at once.
    if (b.pin >= 0) {
        float u = (float)(b.pin % WV) / WN - .5f, v = (float)(b.pin / WV) / WN - .5f;
        float hold = b.ending ? expf(-(float)NowMs(b.settle0) / 120.f) : 1.f;
        ax -= (ax + bx * u + cx * v - b.dx[b.pin]) * hold; ay -= (ay + by * u + cy * v - b.dy[b.pin]) * hold;
    }
    float iw = 1 / max(w.cvi.r - w.cvi.l, 1.f), ih = 1 / max(w.cvi.b - w.cvi.t, 1.f);
    float u0 = -w.cvi.l * iw - .5f, v0 = -w.cvi.t * ih - .5f;      // the window's (0,0) in the field
    float m[6] = { 1 + bx * iw * fade, by * iw * fade, cx * ih * fade, 1 + cy * ih * fade,
                   (ax + bx * u0 + cx * v0) * fade, (ay + by * u0 + cy * v0) * fade };
    ((MatrixUpdate_t)S.MatrixTransformUpdate)(b.matrix, m);
}

// Live blur inside the jelly. The image gets the backdrop the window has on the desktop (blur.cpp, JellyBackdrop), but
// DWM hides the real window for the move animation, so dwmcore stops refreshing that backdrop, and it draws the image
// only once. So: undo the visibility part of the hide, with the window at an opacity nobody can see, and send the image
// its own parameters again each frame, which marks it for redrawing. uDWM calls on its UI thread only.
void KeepLive(void* t3d, Warp& w) {
    char* tlw = TlwOf(t3d);
    if (!w.drawn || !tlw || !(tlw[0xc8] & 1) || *(int*)(tlw + 0x28) <= 0) return;
    if (!w.wob.ghost) { w.wob.ghost = tlw; o_SendSetOpacity(tlw, GHOST); }
    ((Unhide_t)S.VisualUnhide)(tlw);
    tlw[0xc8] &= ~1;
}

void RedrawImage(Warp& w) {
    if (!w.wob.image || !w.wob.root) return;
    UINT noSize[2]{};
    HRESULT hr = o_CviUpdate(w.wob.image, &w.cvi, noSize, nullptr, nullptr, w.wob.root, 0);   // as CreateCVIForAnimation does
    if (FAILED(hr)) { Log(L"wobble image redraw hr=%08X", hr); Rel(w.wob.image); Rel(w.wob.root); }
}

void EndWarp(void* t3d, Warp& w) {
    if (w.wob.ghost) {
        // DWM has shown the real window again by now: same batch, so it appears as the image goes.
        if (TlwOf(t3d) == w.wob.ghost) o_SendSetOpacity(w.wob.ghost, *(double*)(w.wob.ghost + 0x78));
        w.wob.ghost = nullptr;
    }
    Rel(w.wob.image); Rel(w.wob.root);
    if (w.kind == KIND_WOBBLE && w.wob.registered) { ((GlobalTime_t)S.UnregisterGlobalTime)(t3d); w.wob.registered = false; }
    // We may have sent our own opacity to this visual (genie fade, wobble hand-off); DWM only re-sends when its
    // stored value changes, so put DWM's value back or the next animation of this window would be invisible.
    if (w.kind == KIND_GENIE && w.drawn) o_SendSetOpacity(t3d, *(double*)((char*)t3d + 0x78));
    if (w.wob.real) {
        // Order matters only within this batch: image visible again (DWM drops it), real window undistorted.
        if (w.wob.matrix && TlwOf(t3d) == w.wob.tlw) { const float id[6] = { 1, 0, 0, 1, 0, 0 }; ((MatrixUpdate_t)S.MatrixTransformUpdate)(w.wob.matrix, id); }
        Rel(w.wob.matrix);
        w.wob.tlw = nullptr;
        o_SendSetOpacity(t3d, *(double*)((char*)t3d + 0x78));
    }
    Rel(w.group); Rel(w.mesh);
}

HRESULT EnsureMesh(Warp& w) {
    if (w.mesh) return S_OK;
    void* comp = Compositor();
    HRESULT hr = ((CreateProxy_t)S.CreateMeshGeometry2dProxy)(comp, &w.mesh);
    if (SUCCEEDED(hr)) hr = ((CreateProxy_t)S.CreateGeometry2dGroupProxy)(comp, &w.group);
    if (SUCCEEDED(hr)) hr = ((GroupUpdate_t)S.Geometry2dGroupUpdate)(w.group, w.mesh);
    if (FAILED(hr)) { Rel(w.group); Rel(w.mesh); }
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
        GenieConfig c = Cfg();
        if (type == ANIM_MOVE_END && it != g_warps.end() && it->second.kind == KIND_WOBBLE && c.wobbly) {
            // The drag is over: keep the jelly, let go of the anchor and settle within storyboard 99.
            Wobble& b = it->second.wob;
            b.ending = true; b.anchor = -1;
            QueryPerformanceCounter(&b.settle0);
            ((ClearInstructions_t)S.ClearInstructions)(t3d);
            if (c.log) Log(L"wobble settle %p", t3d);
            return hr;
        }
        if (it != g_warps.end()) { EndWarp(t3d, it->second); g_warps.erase(it); }
        bool wobble = type == ANIM_MOVE_START && c.wobbly && t3d == g_wobblePending;
        if (!wobble && (!c.enabled || (type != ANIM_MINIMIZE && type != ANIM_RESTORE))) return hr;
        Warp w;
        w.type = type;
        QueryPerformanceCounter(&w.t0);
        w.duration = c.duration;
        if (wobble) {
            w.kind = KIND_WOBBLE;
            w.hwnd = HwndOf(t3d);
            RECT r{}; GetWindowRect(w.hwnd, &r);
            w.wob.w0 = r.right - r.left; w.wob.h0 = r.bottom - r.top;
            POINT cur{}; GetCursorPos(&cur);
            float gu = r.right > r.left ? (float)(cur.x - r.left) / (r.right - r.left) : 0.5f;
            float gv = r.bottom > r.top ? (float)(cur.y - r.top) / (r.bottom - r.top) : 0.f;
            int ai = (int)(Clamp01(gu) * WN + 0.5f), aj = (int)(Clamp01(gv) * WN + 0.5f);
            w.wob.anchor = aj * WV + ai;
            w.wob.pin = w.wob.anchor;
            w.wob.real = c.wobblyRealGlass && HasGlass(t3d, w.hwnd);
            w.wob.live = !w.wob.real && c.wobblyLiveBlur && HasGlass(t3d, w.hwnd);
            if (c.log) Log(L"wobble %s hwnd=%p", w.wob.real ? L"real window (glass)" : w.wob.live ? L"mesh, live blur" : L"mesh", w.hwnd);
        }
        g_warps[t3d] = w;
        if (!(c.test & 128)) ((ClearInstructions_t)S.ClearInstructions)(t3d);   // rebuild: our DrawMesh2D replaces the DrawBitmap
        if (c.log) Log(L"%s start %p type=%d", wobble ? L"wobble" : L"genie", t3d, type);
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
    if (g_on) g_cviRoots[cvi] = { a6, GetTickCount64() };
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
        if (SUCCEEDED(hr) && w.kind == KIND_WOBBLE && w.wob.live && !w.wob.image) {
            // Only an image DWM made for this very animation: then its visual is certainly still alive.
            auto src = g_cviRoots.find(image);
            if (src != g_cviRoots.end() && src->second.root && GetTickCount64() - src->second.at < 500) {
                w.wob.image = image; w.wob.root = src->second.root;
                InterlockedIncrement((LONG*)((char*)w.wob.image + 8));    // CBaseObject::AddRef
                InterlockedIncrement((LONG*)((char*)w.wob.root + 8));
            } else { w.wob.live = false; Log(L"wobble: image source unknown, blur stays a snapshot"); }
        }
        if (SUCCEEDED(hr)) { w.drawn = true; return hr; }
        EndWarp(t3d, w); g_warps.erase(it);
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log(L"genie mesh faulted; disabled"); g_on = false; }
    return o_DrawBitmapCreate(image, out);
}

void __fastcall Hk_CreateTransformMatrix(void* t3d, M4* out, Vec3* pivot, Vec3* rot, Vec3* tr, Vec3* origin, Vec3* scale) {
    auto it = g_on ? g_warps.find(t3d) : g_warps.end();
    if (it == g_warps.end() || !it->second.drawn) { o_CreateTransformMatrix(t3d, out, pivot, rot, tr, origin, scale); return; }
    Warp& w = it->second;
    if (w.kind == KIND_WOBBLE) {
        __try {
            o_CreateTransformMatrix(t3d, out, pivot, rot, tr, origin, scale);   // neutral storyboard: the window where it is
            GenieConfig c = Cfg();
            Wobble& b = w.wob;
            float L = out->m[3][0], T = out->m[3][1];
            if (tr) { b.liftX = tr->x; b.liftY = tr->y; }
            L -= b.liftX; T -= b.liftY;   // the window's real position drives the springs, not the lift
            w.L = L; w.T = T;
            LARGE_INTEGER now; QueryPerformanceCounter(&now);
            float dt = 0, dL = 0, dT = 0;
            if (b.haveLT) {
                LARGE_INTEGER f; QueryPerformanceFrequency(&f);
                dt = (float)((now.QuadPart - b.last.QuadPart) / (double)f.QuadPart);
                if (dt > 0.05f) dt = 0.05f;
                dL = L - b.lastL; dT = T - b.lastT;
            }
            b.haveLT = true; b.lastL = L; b.lastT = T; b.last = now;
            if (char* wd = *(char**)((char*)t3d + 0x120)) {   // DWM's window rect, the one this matrix was built from
                b.ox = *(int*)(wd + 0x30) - L; b.oy = *(int*)(wd + 0x34) - T; b.haveOrigin = true;
                if (c.log && (b.ending || !b.loggedOrigin)) { static int n; if (++n % 8 == 0 || !b.loggedOrigin) Log(L"wobble mtx L,T=%.2f,%.2f m00=%.3f m11=%.3f m01=%.3f m10=%.3f wd=%d,%d tr=%.2f,%.2f org=%.2f,%.2f sc=%.3f,%.3f end=%d", L, T, out->m[0][0], out->m[1][1], out->m[0][1], out->m[1][0], *(int*)(wd + 0x30), *(int*)(wd + 0x34), tr ? tr->x : -1.f, tr ? tr->y : -1.f, origin ? origin->x : -1.f, origin ? origin->y : -1.f, scale ? scale->x : -1.f, scale ? scale->y : -1.f, (int)b.ending); }
                if (c.log && !b.loggedOrigin) { b.loggedOrigin = true; { float* vo = (float*)((char*)t3d + 0x40); Log(L"wobble origin L,T=%.2f,%.2f wd=%d,%d,%d,%d cvi=%.2f,%.2f,%.2f,%.2f vis=%.2f,%.2f,%.2f,%.2f,%.2f,%.2f", L, T, *(int*)(wd + 0x30), *(int*)(wd + 0x34), *(int*)(wd + 0x38), *(int*)(wd + 0x3c), w.cvi.l, w.cvi.t, w.cvi.r, w.cvi.b, vo[0], vo[1], vo[2], vo[3], vo[4], vo[5]); } }
            }
            if (!b.ending) {
                RECT r{}; GetWindowRect(w.hwnd, &r);
                bool resized = (r.right - r.left) != b.w0 || (r.bottom - r.top) != b.h0;
                if (resized) {
                    // A resize is not a drag: hand the window straight back to DWM, flat, now (the cached image
                    // would not follow the new size, and the real window stays hidden until the animation ends).
                    memset(b.dx, 0, sizeof b.dx); memset(b.dy, 0, sizeof b.dy); memset(b.vx, 0, sizeof b.vx); memset(b.vy, 0, sizeof b.vy); dL = dT = 0;
                    b.finished = true;
                    b.stopNow = true;
                }
                if (resized || !InMoveDrag(w.hwnd)) {
                    // Let go: the anchor is released and the jelly settles.
                    b.ending = true; b.anchor = -1;
                    QueryPerformanceCounter(&b.settle0);
                    if (c.log) Log(L"wobble settle %p", t3d);
                }
            }
            if (dt > 0) StepWobble(b, dL, dT, dt, c);
            float fade = 1;
            if (b.ending && dt > 0) {
                // Calm down smoothly: an exponential pull toward rest that grows over time (no snap at the end),
                // and finish only once the window really is still, so handing it back to DWM is invisible.
                float e = (float)NowMs(b.settle0) / 1000.f;
                float calm = expf(-dt * Lerp(0.f, 7.f, Clamp01(e / 0.9f)));
                float maxD = 0, maxV = 0;
                for (int k = 0; k < WV * WV; k++) {
                    b.dx[k] *= calm; b.dy[k] *= calm; b.vx[k] *= calm; b.vy[k] *= calm;
                    maxD = max(maxD, max(fabsf(b.dx[k]), fabsf(b.dy[k])));
                    maxV = max(maxV, max(fabsf(b.vx[k]), fabsf(b.vy[k])));
                }
                bool still = maxD < 0.35f && maxV < 6.f;
                // Safety net only: a window that somehow never calms is eased flat over 300 ms.
                float cap = c.wobblySettle / 1000.f;
                if (e > cap) { fade = 1 - Smooth((e - cap) / 0.3f); if (fade <= 0) still = true; }
                if (still) {
                    // Flat now, pixel-identical to the window: DWM's own end of the move animation swaps in the
                    // real window seamlessly. (Showing the real window ourselves first makes DWM's swap drop a frame.)
                    memset(b.dx, 0, sizeof b.dx); memset(b.dy, 0, sizeof b.dy);
                    fade = 0;
                    b.finished = true;
                }
            }
            BlurJellyAlive();
            BuildWobbleGrid(c.grid, w, fade);
            HRESULT hr = ((MeshUpdate_t)S.MeshGeometry2dUpdate)(w.mesh, nullptr, g_pos.data(), g_uv.data(), (UINT)g_pos.size(), g_idx.data(), (UINT)g_idx.size());
            if (FAILED(hr)) Log(L"wobble mesh update hr=%08X", hr);
            if (b.real) PushReal(t3d, w, fade);
            if (b.live) RedrawImage(w);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            Log(L"wobble frame faulted; disabled");
            g_on = false;
            o_CreateTransformMatrix(t3d, out, pivot, rot, tr, origin, scale);
        }
        return;
    }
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
    if (it != g_warps.end() && it->second.drawn && it->second.kind == KIND_GENIE && !(Cfg().test & 32)) opacity = it->second.opacity;
    if (it != g_warps.end() && it->second.wob.real && it->second.wob.tlw) opacity = 0;   // the real window is on screen instead
    if (g_on && it == g_warps.end())
        for (auto& [t3d, w] : g_warps) if (w.wob.ghost == visual) { opacity = GHOST; break; }
    return o_SendSetOpacity(visual, opacity);
}

// DWM also clips the window to a rectangle that shrinks toward the button; the mesh shapes itself.
// Every move of a window lands here. While the user drags it (move-size loop) we put it on the mesh by starting
// DWM's own move animation; while it wobbles, DWM keeps the cached offset frozen, so we keep it current.
HRESULT __fastcall Hk_OffsetUpdated(void* t3d, bool flag) {
    if (g_on) __try {
        // Resized while jelly (dragging or still settling): the cached image can't follow the new size, so give the
        // window back to DWM before it processes this change.
        auto it = g_warps.find(t3d);
        if (it != g_warps.end() && it->second.kind == KIND_WOBBLE && S.StopAnimation) {
            RECT r{};
            if (GetWindowRect(it->second.hwnd, &r) && (r.right - r.left != it->second.wob.w0 || r.bottom - r.top != it->second.wob.h0)) {
                if (it->second.wob.registered) { ((GlobalTime_t)S.UnregisterGlobalTime)(t3d); it->second.wob.registered = false; }
                it->second.wob.finished = true;
                HRESULT st = ((StopAnimation_t)S.StopAnimation)(t3d);
                if (Cfg().log) Log(L"wobble stopped (resize) %p hr=%08X", t3d, st);
                it = g_warps.find(t3d);
                if (it != g_warps.end() && *(void**)((char*)t3d + 0x140) == nullptr) { EndWarp(t3d, it->second); g_warps.erase(it); }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log(L"wobble stop faulted; disabled"); g_on = false; }
    HRESULT hr = o_OffsetUpdated(t3d, flag);
    if (!g_on) return hr;
    __try {
        auto it = g_warps.find(t3d);
        if (it != g_warps.end() && it->second.kind == KIND_WOBBLE) {
            char* wd = *(char**)((char*)t3d + 0x120);
            if (wd) memcpy((char*)t3d + 0x110, wd + 0x30, 16);
            Warp& w = it->second;
            Wobble& b = w.wob;
            int* wr = wd ? (int*)(wd + 0x30) : nullptr;
            bool sameSize = wr && wr[2] - wr[0] == b.w0 && wr[3] - wr[1] == b.h0;
            if (b.ending && !b.finished && sameSize && InMoveDrag(w.hwnd)) {
                // Grabbed again while it was still settling: back to dragging, keeping the jelly's current state.
                b.ending = b.finished = b.endRequested = false;
                RECT r{}; GetWindowRect(w.hwnd, &r);
                b.w0 = r.right - r.left; b.h0 = r.bottom - r.top;
                POINT cur{}; GetCursorPos(&cur);
                float gu = r.right > r.left ? (float)(cur.x - r.left) / (r.right - r.left) : 0.5f;
                float gv = r.bottom > r.top ? (float)(cur.y - r.top) / (r.bottom - r.top) : 0.f;
                b.anchor = (int)(Clamp01(gv) * WN + 0.5f) * WV + (int)(Clamp01(gu) * WN + 0.5f);
                if (Cfg().log) Log(L"wobble regrab %p", t3d);
            }
            return hr;
        }
        GenieConfig c = Cfg();
        if (!c.wobbly || it != g_warps.end()) return hr;
        // Move-size loops are both drags and resizes; only a move keeps the size. Remember each window's size so the
        // first offset change of a resize (left/top edge) is recognized and left alone.
        // The real window rect (user32), not DWM's: DWM applies a left/top-edge resize as a move, then a resize.
        HWND hw = HwndOf(t3d);
        RECT now{};
        if (!hw || !GetWindowRect(hw, &now)) return hr;
        auto ls = g_lastRect.find(t3d);
        bool known = ls != g_lastRect.end();
        RECT prev = known ? ls->second : now;
        g_lastRect[t3d] = now;
        bool moved = now.left != prev.left || now.top != prev.top;
        bool sameSize = now.right - now.left == prev.right - prev.left && now.bottom - now.top == prev.bottom - prev.top;
        if (!known || !moved || !sameSize) return hr;
        if (*(int*)((char*)t3d + 0x154) != 0 || *((char*)t3d + 0xf8) != 0) return hr;   // DWM is animating it
        HWND h = hw;
        if (!InMoveDrag(h)) return hr;
        BlurJellyAlive();
        g_wobblePending = t3d;
        HRESULT sh = ((StartAnimation_t)S.StartAnimation)(t3d, ANIM_MOVE_START);
        g_wobblePending = nullptr;
        auto wi = g_warps.find(t3d);
        if (SUCCEEDED(sh) && wi != g_warps.end() && wi->second.kind == KIND_WOBBLE) {
            // The move storyboard runs inside dwmcore; DWM's frame timer gives us a frame callback on the UI thread.
            if (SUCCEEDED(((GlobalTime_t)S.RegisterGlobalTime)(t3d))) wi->second.wob.registered = true;
        }
        if (c.log) Log(L"wobble begin %p hwnd=%p hr=%08X", t3d, h, sh);
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log(L"wobble begin faulted; disabled"); g_on = false; }
    return hr;
}

// Per frame for a window on DWM's frame timer. The move animation (type 10) has a hard-coded ~250 ms timeline in
// DWM; while the window wobbles we keep that timeline from completing, so DWM keeps the window on our mesh and
// keeps calling UpdateAnimatedResources. Once settled we let it complete and DWM ends the animation itself.
HRESULT __fastcall Hk_ValidateVisual(void* t3d) {
    if (!g_on) return o_ValidateVisual(t3d);
    __try {
        auto it = g_warps.find(t3d);
        if (it != g_warps.end() && it->second.kind == KIND_WOBBLE && !it->second.wob.finished) {
            char* tl = *(char**)((char*)t3d + 0x140);
            if (tl) tl[0x48] = 0;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log(L"wobble keepalive faulted; disabled"); g_on = false; }
    HRESULT hr = o_ValidateVisual(t3d);
    if (!g_on) return hr;
    __try {
        auto it = g_warps.find(t3d);
        if (it != g_warps.end() && it->second.kind == KIND_WOBBLE && it->second.wob.stopNow && S.StopAnimation) {
            it->second.wob.stopNow = false;
            if (it->second.wob.registered) { ((GlobalTime_t)S.UnregisterGlobalTime)(t3d); it->second.wob.registered = false; }
            HRESULT st = ((StopAnimation_t)S.StopAnimation)(t3d);
            if (Cfg().log) Log(L"wobble stopped (resize) %p hr=%08X", t3d, st);
            it = g_warps.find(t3d);
        }
        if (it != g_warps.end() && it->second.kind == KIND_WOBBLE && *(void**)((char*)t3d + 0x140) == nullptr) {
            if (Cfg().log) Log(L"wobble done %p", t3d);
            EndWarp(t3d, it->second);
            g_warps.erase(it);
        } else if (it != g_warps.end() && it->second.wob.real) ShowReal(t3d, it->second);
        else if (it != g_warps.end() && it->second.wob.live) KeepLive(t3d, it->second);
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log(L"wobble validate faulted; disabled"); g_on = false; }
    return hr;
}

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
        { S.OnOffsetUpdated, (void*)Hk_OffsetUpdated, (void**)&o_OffsetUpdated, L"OnOffsetUpdated" },
        { S.ValidateVisual, (void*)Hk_ValidateVisual, (void**)&o_ValidateVisual, L"ValidateVisual" },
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
    // Windows still on a wobble mesh: flatten them and finish their move animation the stock way.
    EnterCriticalSection(S.DwmLock);
    __try {
        g_on = false;
        for (auto& [t3d, w] : g_warps) {
            if (w.kind != KIND_WOBBLE || !w.mesh) continue;
            BuildWobbleGrid(Cfg().grid, w, 0);
            ((MeshUpdate_t)S.MeshGeometry2dUpdate)(w.mesh, nullptr, g_pos.data(), g_uv.data(), (UINT)g_pos.size(), g_idx.data(), (UINT)g_idx.size());

        }
        for (auto& [t3d, w] : g_warps) EndWarp(t3d, w);
        g_warps.clear();
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log(L"genie stop faulted"); }
    LeaveCriticalSection(S.DwmLock);
}
