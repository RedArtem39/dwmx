// SPDX-License-Identifier: GPL-2.0-or-later
// Layout animations for a tiling window manager (protocol: include/dwmx_tile.h).
//
// uDWM applies a window's new position and size inside CWindowList::MoveSize under its global lock and calls
// CTopLevelWindow::OnOffsetUpdated / OnWindowSizeUpdated there. We update the window's transform in the same calls, so
// the new rect and the transform that hides the jump always reach the screen in one frame. After that the window sits
// on DWM's own per-frame list (RegisterForGlobalTimeChangeNotification) until its springs settle.
//
// Everything below runs with DWM's own lock held, taken by uDWM or by TileKick. There is no lock of ours, nothing
// waits, and dwmcore is not touched.
#include "tile.h"
#include "spring.h"
#include "../include/dwmx_tile.h"
#include <cmath>

void Log(const wchar_t* fmt, ...);   // engine.cpp

namespace {

using TlwVoid_t = ULONG_PTR(__fastcall*)(void* tlw, void* a2, void* a3, void* a4);
using WdDestroyed_t = void(__fastcall*)(void* list, void* wd);
using GlobalTime_t = ULONG_PTR(__fastcall*)(void* visual);
using CreateProxy_t = HRESULT(__fastcall*)(void* compositor, void** out);
using MatrixUpdate_t = HRESULT(__fastcall*)(void* matrix, const float* m3x2);
using SetTransform_t = HRESULT(__fastcall*)(void* visualProxy, void* transform);
using FindWD_t = void*(__fastcall*)(void* list, HWND hwnd);
using StartAnim_t = HRESULT(__fastcall*)(void* dm);
using Release_t = ULONG(__fastcall*)(void* obj);

// uDWM structures, same build as the rest of dwmx.
constexpr size_t TLW_PROXY = 0x10, TLW_OWN_TRANSFORM = 0x38, TLW_WD = 0x2c8;
constexpr size_t WD_HWND = 0x28, WD_RECT = 0x30, WD_TLW = 0x1b8, WD_T3D = 0x1c0, T3D_TIMELINE = 0x140;
constexpr size_t DM_COMPOSITOR = 0x30, DM_WINDOWLIST = 0x1a8;
constexpr ULONGLONG HOLD_MAX = 600, AWAY_MAX = 700;   // ms; a dead window manager can't leave windows off screen

TileSyms S;
TlwVoid_t o_Offset, o_Size, o_Time;
WdDestroyed_t o_WdDestroyed;
volatile bool g_on;
DwmxTileShared* g_sh;
HANDLE g_event;

struct Anim {
    HWND hwnd = nullptr;                // null = free entry
    LONG id = 0;                        // last command taken
    char* tlw = nullptr; char* wd = nullptr;   // set while on the frame list
    void* matrix = nullptr;             // CMatrixTransformProxy* on the window
    ULONGLONG armUntil = 0;
    RECT from{};
    bool rectLive = false;              // e[] is where the window is drawn, on its way to its real rect
    Spring e[4];                        // left, top, right, bottom
    bool slideLive = false, hold = false;
    Spring s[2];
    float sTo[2]{};
    ULONGLONG holdUntil = 0, awaySince = 0;
    float w = 18, z = 1, sw = 18, sz = 1;
    LARGE_INTEGER last{};
    bool Live() const { return rectLive || slideLive; }
};
Anim g_a[DWMX_TILE_SLOTS];
int g_used;                             // entries 0..g_used-1 may be taken

template <class T> T& At(void* p, size_t off) { return *(T*)((char*)p + off); }

Anim* Find(HWND h) { for (int i = 0; i < g_used; i++) if (g_a[i].hwnd == h) return &g_a[i]; return nullptr; }
Anim* Add(HWND h) {
    for (int i = 0; i < DWMX_TILE_SLOTS; i++) if (!g_a[i].hwnd) {
        g_a[i] = Anim{}; g_a[i].hwnd = h;
        if (i >= g_used) g_used = i + 1;
        return &g_a[i];
    }
    return nullptr;
}

float Clamp(float v, float lo, float hi, float def) { return std::isfinite(v) ? (v < lo ? lo : v > hi ? hi : v) : def; }

bool ReadSlot(HWND h, DwmxTileSlot* out) {
    LONG n = g_sh->count;
    if (n > DWMX_TILE_SLOTS) n = DWMX_TILE_SLOTS;
    for (LONG i = 0; i < n; i++) {
        DwmxTileSlot& sl = g_sh->slots[i];
        if (sl.hwnd != (LONG64)h) continue;
        for (int k = 0; k < 64; k++) {              // a writer that died in the middle must not hold DWM
            LONG a = sl.seq;
            if (a & 1) { YieldProcessor(); continue; }
            MemoryBarrier();
            memcpy(out, (const void*)&sl, sizeof *out);
            MemoryBarrier();
            if (sl.seq == a) return out->hwnd == (LONG64)h;
        }
        return false;
    }
    return false;
}

void SetMatrix(Anim& a, const float (&m)[6]) { if (a.matrix) ((MatrixUpdate_t)S.MatrixTransformUpdate)(a.matrix, m); }

// Off the frame list, window drawn exactly where it is.
void Finish(Anim& a) {
    if (a.matrix) {
        const float id[6] = { 1, 0, 0, 1, 0, 0 };
        SetMatrix(a, id);
        ((Release_t)S.Release)(a.matrix);
        a.matrix = nullptr;
    }
    a.rectLive = a.slideLive = a.hold = false;
    if (a.tlw) { void* t = a.tlw; a.tlw = a.wd = nullptr; ((GlobalTime_t)S.UnregisterGlobalTime)(t); }
}

// DWM is showing its own animated copy of the window (open, close, minimize, dwmx jelly).
bool Busy(char* wd) { void* t3d = At<void*>(wd, WD_T3D); return t3d && At<void*>(t3d, T3D_TIMELINE); }

bool Begin(Anim& a, char* tlw, char* wd) {
    if (a.tlw == tlw && a.matrix) return true;
    if (a.tlw) Finish(a);
    if (At<void*>(tlw, TLW_OWN_TRANSFORM)) return false;      // DWM transforms this window itself
    void* dm = *S.DesktopManagerInstance;
    if (FAILED(((CreateProxy_t)S.CreateMatrixTransformProxy)(At<void*>(dm, DM_COMPOSITOR), &a.matrix)) || !a.matrix) { a.matrix = nullptr; return false; }
    if (FAILED((HRESULT)((GlobalTime_t)S.RegisterGlobalTime)(tlw))) { ((Release_t)S.Release)(a.matrix); a.matrix = nullptr; return false; }
    a.tlw = tlw; a.wd = wd;                                   // the frame list holds a reference to tlw
    const float id[6] = { 1, 0, 0, 1, 0, 0 };
    SetMatrix(a, id);
    if (FAILED(((SetTransform_t)S.SetTransform)(At<void*>(tlw, TLW_PROXY), a.matrix))) { Finish(a); return false; }
    QueryPerformanceCounter(&a.last);
    ((StartAnim_t)S.PostStartAnimations)(dm);
    return true;
}

void Push(Anim& a) {
    const RECT& r = At<RECT>(a.wd, WD_RECT);
    float w = (float)(r.right - r.left), h = (float)(r.bottom - r.top);
    float m[6] = { 1, 0, 0, 1, a.slideLive ? a.s[0].x : 0, a.slideLive ? a.s[1].x : 0 };
    if (a.rectLive && w > 0 && h > 0) {
        m[0] = fmaxf(a.e[2].x - a.e[0].x, 8) / w;   // never close to a line: dwmcore can't draw effects without an area
        m[3] = fmaxf(a.e[3].x - a.e[1].x, 8) / h;
        m[4] += a.e[0].x - r.left;
        m[5] += a.e[1].x - r.top;
    }
    SetMatrix(a, m);
}

void SetEdges(Anim& a, const RECT& r) { const LONG v[4] = { r.left, r.top, r.right, r.bottom }; for (int i = 0; i < 4; i++) a.e[i].Snap((float)v[i]); }

// Takes a new command, if there is one. Returns the window's entry (null: not ours).
Anim* Take(HWND h) {
    Anim* a = Find(h);
    DwmxTileSlot c;
    if (!ReadSlot(h, &c) || (a && a->id == c.id)) return a;
    if (!a && !(a = Add(h))) return nullptr;
    a->id = c.id;
    a->w = Clamp(c.omega, 4, 80, 18); a->z = Clamp(c.zeta, 0.3f, 1, 1);
    a->sw = Clamp(c.slideOmega, 4, 80, 18); a->sz = Clamp(c.slideZeta, 0.3f, 1, 1);
    ULONGLONG now = GetTickCount64();
    if (c.flags & DWMXT_CANCEL) { a->armUntil = 0; Finish(*a); }
    if (c.flags & DWMXT_ARM) { a->armUntil = c.armUntil < now + 2000 ? c.armUntil : now + 2000; a->from = c.from; }
    if (c.flags & DWMXT_SLIDE) {
        const float lim = 40000;
        if (!a->slideLive) { a->s[0].Snap(0); a->s[1].Snap(0); }
        if (c.flags & DWMXT_SLIDE_SET) { a->s[0].Snap(Clamp(c.slideFromX, -lim, lim, 0)); a->s[1].Snap(Clamp(c.slideFromY, -lim, lim, 0)); }
        a->sTo[0] = Clamp(c.slideToX, -lim, lim, 0); a->sTo[1] = Clamp(c.slideToY, -lim, lim, 0);
        a->hold = (c.flags & DWMXT_HOLD) != 0;
        a->holdUntil = now + HOLD_MAX;
        a->awaySince = 0;
        a->slideLive = true;
    }
    return a;
}

// Called whenever uDWM gave the window a new rect, still inside its lock.
void RectChanged(char* tlw) {
    if (g_sh->count <= 0) return;
    char* wd = At<char*>(tlw, TLW_WD);
    if (!wd || At<char*>(wd, WD_TLW) != tlw) return;
    Anim* a = Take(At<HWND>(wd, WD_HWND));
    if (!a) return;
    const RECT& r = At<RECT>(wd, WD_RECT);
    if (GetTickCount64() < a->armUntil) {
        if (!a->rectLive && a->from.right > a->from.left && a->from.bottom > a->from.top && !EqualRect(&a->from, &r) && !Busy(wd)) {
            SetEdges(*a, a->from);
            a->rectLive = true;
        }
    } else a->rectLive = false;                               // moved by someone else (a drag): follow at once
    if (!a->Live()) { if (a->tlw) Finish(*a); return; }
    if (Begin(*a, tlw, wd)) Push(*a);
    else a->rectLive = a->slideLive = false;
}

void Frame(char* tlw) {
    Anim* a = nullptr;
    for (int i = 0; i < g_used; i++) if (g_a[i].hwnd && g_a[i].tlw == tlw) { a = &g_a[i]; break; }
    if (!a) return;
    if (At<char*>(tlw, TLW_WD) != a->wd || At<char*>(a->wd, WD_TLW) != tlw) { Finish(*a); return; }
    LARGE_INTEGER now, f; QueryPerformanceCounter(&now); QueryPerformanceFrequency(&f);
    float dt = (float)((now.QuadPart - a->last.QuadPart) / (double)f.QuadPart);
    a->last = now;
    if (dt > 0.05f) dt = 0.05f;
    if (a->rectLive) {
        const RECT& r = At<RECT>(a->wd, WD_RECT);
        const float to[4] = { (float)r.left, (float)r.top, (float)r.right, (float)r.bottom };
        bool done = true;
        for (int i = 0; i < 4; i++) { a->e[i].Step(to[i], a->w, a->z, dt); done &= a->e[i].Settled(to[i]); }
        if (done || Busy(a->wd)) a->rectLive = false;
    }
    if (a->slideLive) {
        ULONGLONG t = GetTickCount64();
        if (a->hold && t > a->holdUntil) a->hold = false;
        if (!a->hold) {
            bool done = true;
            for (int i = 0; i < 2; i++) { a->s[i].Step(a->sTo[i], a->sw, a->sz, dt); done &= a->s[i].Settled(a->sTo[i]); }
            if (done) {
                bool home = a->sTo[0] == 0 && a->sTo[1] == 0;
                if (!a->awaySince) a->awaySince = t;
                if (home || t - a->awaySince > AWAY_MAX) a->slideLive = false;   // hidden by the WM long before this
            }
        }
    }
    if (a->Live()) Push(*a); else Finish(*a);
}

void Off(const wchar_t* where) { g_on = false; if (g_sh) g_sh->enginePid = 0; Log(L"tile: %s faulted; disabled", where); }

ULONG_PTR __fastcall Hk_Offset(void* tlw, void* a2, void* a3, void* a4) {
    ULONG_PTR r = o_Offset(tlw, a2, a3, a4);
    if (g_on) __try { RectChanged((char*)tlw); } __except (EXCEPTION_EXECUTE_HANDLER) { Off(L"offset"); }
    return r;
}
ULONG_PTR __fastcall Hk_Size(void* tlw, void* a2, void* a3, void* a4) {
    ULONG_PTR r = o_Size(tlw, a2, a3, a4);
    if (g_on) __try { RectChanged((char*)tlw); } __except (EXCEPTION_EXECUTE_HANDLER) { Off(L"size"); }
    return r;
}
ULONG_PTR __fastcall Hk_Time(void* tlw, void* a2, void* a3, void* a4) {
    ULONG_PTR r = o_Time(tlw, a2, a3, a4);
    if (g_on) __try { Frame((char*)tlw); } __except (EXCEPTION_EXECUTE_HANDLER) { Off(L"frame"); }
    return r;
}
void __fastcall Hk_WdDestroyed(void* list, void* wd) {
    if (g_on) __try {
        Anim* a = wd ? Find(At<HWND>(wd, WD_HWND)) : nullptr;
        if (a) { Finish(*a); a->hwnd = nullptr; }
    } __except (EXCEPTION_EXECUTE_HANDLER) { Off(L"destroy"); }
    o_WdDestroyed(list, wd);
}

void KickLocked() {
    void* dm = *S.DesktopManagerInstance;
    void* list = dm ? At<void*>(dm, DM_WINDOWLIST) : nullptr;
    if (!list) return;
    LONG n = g_sh->count;
    if (n > DWMX_TILE_SLOTS) n = DWMX_TILE_SLOTS;
    for (LONG i = 0; i < n; i++) {
        DwmxTileSlot& sl = g_sh->slots[i];
        HWND h = (HWND)sl.hwnd;
        if (!h) continue;
        Anim* a = Find(h);
        if (a && a->id == sl.id) continue;
        char* wd = (char*)((FindWD_t)S.FindWindowDataByHwnd)(list, h);
        char* tlw = wd ? At<char*>(wd, WD_TLW) : nullptr;
        if (!tlw) continue;                                   // not drawn yet: taken when DWM first places it
        a = Take(h);
        if (!a || !a->Live()) continue;
        if (Begin(*a, tlw, wd)) Push(*a); else a->rectLive = a->slideLive = false;
    }
}

} // namespace

bool TileStart(const TileSyms& syms, SECURITY_ATTRIBUTES* sa, TileHook hook) {
    S = syms;
    for (void** p = (void**)&S; p < (void**)(&S + 1); p++) if (!*p) { Log(L"tile: symbols incomplete (#%d)", (int)(p - (void**)&S)); return false; }
    HANDLE sec = CreateFileMappingW(INVALID_HANDLE_VALUE, sa, PAGE_READWRITE, 0, sizeof(DwmxTileShared), DWMX_TILE_SECTION);
    g_event = CreateEventW(sa, FALSE, FALSE, DWMX_TILE_EVENT);
    g_sh = sec ? (DwmxTileShared*)MapViewOfFile(sec, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(DwmxTileShared)) : nullptr;
    if (!g_sh || !g_event) { Log(L"tile: shared state: %lu", GetLastError()); return false; }
    g_sh->version = DWMX_TILE_VERSION;
    g_sh->magic = DWMX_TILE_MAGIC;
    // Commands left over from before this engine: don't replay them.
    LONG n = g_sh->count;
    for (LONG i = 0; i < n && i < DWMX_TILE_SLOTS; i++) if (HWND h = (HWND)g_sh->slots[i].hwnd) if (Anim* a = Add(h)) a->id = g_sh->slots[i].id;
    bool ok = hook(S.TlwOnOffsetUpdated, (void*)Hk_Offset, (void**)&o_Offset, L"Tlw::OnOffsetUpdated")
           && hook(S.TlwOnWindowSizeUpdated, (void*)Hk_Size, (void**)&o_Size, L"Tlw::OnWindowSizeUpdated")
           && hook(S.TlwOnGlobalTimeUpdated, (void*)Hk_Time, (void**)&o_Time, L"Tlw::OnGlobalTimeUpdated")
           && hook(S.OnWindowDataDestroyed, (void*)Hk_WdDestroyed, (void**)&o_WdDestroyed, L"OnWindowDataDestroyed");
    g_on = ok;
    g_sh->enginePid = ok ? (LONG)GetCurrentProcessId() : 0;
    return ok;
}

HANDLE TileEvent() { return g_event; }

void TileKick() {
    if (!g_on) return;
    EnterCriticalSection(S.DwmLock);
    __try { KickLocked(); } __except (EXCEPTION_EXECUTE_HANDLER) { Off(L"kick"); }
    LeaveCriticalSection(S.DwmLock);
}

void TileStop() {
    if (!g_sh) return;
    g_sh->enginePid = 0;
    if (!g_on) return;
    EnterCriticalSection(S.DwmLock);
    g_on = false;
    __try { for (int i = 0; i < g_used; i++) if (g_a[i].hwnd) Finish(g_a[i]); } __except (EXCEPTION_EXECUTE_HANDLER) { Log(L"tile: stop faulted"); }
    LeaveCriticalSection(S.DwmLock);
}
