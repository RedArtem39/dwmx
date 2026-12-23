// SPDX-License-Identifier: GPL-2.0-or-later
// Runs src/tile.cpp against a fake uDWM: same structure offsets, recorded calls. Never touches dwm.exe.
//   cl /std:c++20 /EHsc /utf-8 /DUNICODE /D_UNICODE tests\tiletest.cpp src\tile.cpp user32.lib
#include "../src/tile.h"
#include "../include/dwmx_tile.h"
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <vector>

static int g_faults;
void Log(const wchar_t* f, ...) { va_list a; va_start(a, f); vwprintf(f, a); va_end(a); wprintf(L"\n"); if (wcsstr(f, L"faulted")) g_faults++; }

struct Matrix { float m[6]; int refs; };
struct Win { alignas(16) char tlw[0x400], wd[0x400], t3d[0x200]; };
static std::vector<void*> g_time;                 // DWM's frame list
static std::vector<Win*> g_wins;
static Matrix* g_set[64]; static char g_proxy[64];
static int g_matrices;
static void* (*g_dummy);
template <class T> T& At(void* p, size_t o) { return *(T*)((char*)p + o); }

static ULONG_PTR __fastcall Nop(void*, void*, void*, void*) { return 0; }
static void __fastcall NopWd(void*, void*) {}
static ULONG_PTR __fastcall Reg(void* v) { g_time.push_back(v); return 0; }
static ULONG_PTR __fastcall Unreg(void* v) { auto i = std::find(g_time.begin(), g_time.end(), v); if (i == g_time.end()) return 0; g_time.erase(i); return 1; }
static int g_wakes;
static HRESULT __fastcall Wake(void*) { g_wakes++; return S_OK; }
static HRESULT __fastcall NewMatrix(void*, void** out) { *out = new Matrix{ {}, 1 }; g_matrices++; return S_OK; }
static HRESULT __fastcall UpdMatrix(void* m, const float* f) { memcpy(((Matrix*)m)->m, f, 24); return S_OK; }
static float g_last[64][6];
static HRESULT __fastcall SetTr(void* proxy, void* m) { g_set[(char*)proxy - g_proxy] = (Matrix*)m; return S_OK; }
static ULONG __fastcall Rel(void* o) { auto m = (Matrix*)o; for (int i = 0; i < 64; i++) if (g_set[i] == m) { memcpy(g_last[i], m->m, 24); g_set[i] = nullptr; } delete m; g_matrices--; return 0; }
static void* __fastcall FindWd(void*, HWND h) { for (auto w : g_wins) if (At<HWND>(w->wd, 0x28) == h) return w->wd; return nullptr; }
static void* d_off, *d_size, *d_time, *d_destroy;
static bool Hook(void* t, void* d, void** o, const wchar_t* n) { *o = t; (wcsstr(n, L"Offset") ? d_off : wcsstr(n, L"SizeUp") ? d_size : wcsstr(n, L"Global") ? d_time : d_destroy) = d; return true; }
using Fn = ULONG_PTR(__fastcall*)(void*, void*, void*, void*);

static DwmxTileShared* sh; static LONG g_id = 100;
static int g_bad;
#define CHECK(c, ...) do { if (!(c)) { g_bad++; printf("FAIL line %d: %s  ", __LINE__, #c); printf(__VA_ARGS__); printf("\n"); } } while (0)

static Win* NewWin(HWND h, RECT r) {
    auto w = new Win{}; int i = (int)g_wins.size(); g_wins.push_back(w);
    At<void*>(w->tlw, 0x10) = g_proxy + i; At<void*>(w->tlw, 0x2c8) = w->wd;
    At<HWND>(w->wd, 0x28) = h; At<RECT>(w->wd, 0x30) = r; At<void*>(w->wd, 0x1b8) = w->tlw; At<void*>(w->wd, 0x1c0) = w->t3d;
    float id[6] = { 1, 0, 0, 1, 0, 0 }; memcpy(g_last[i], id, 24);
    return w;
}
static int Idx(Win* w) { return (int)(std::find(g_wins.begin(), g_wins.end(), w) - g_wins.begin()); }
static const float* M(Win* w) { int i = Idx(w); return g_set[i] ? g_set[i]->m : g_last[i]; }
struct R { float l, t, r, b; };
static R Shown(Win* w) { RECT& r = At<RECT>(w->wd, 0x30); const float* m = M(w); float x = r.left + m[4], y = r.top + m[5]; return { x, y, x + (r.right - r.left) * m[0], y + (r.bottom - r.top) * m[3] }; }
static void Move(Win* w, RECT to) {               // CWindowList::MoveSize: position first, then size
    RECT& r = At<RECT>(w->wd, 0x30);
    OffsetRect(&r, to.left - r.left, to.top - r.top); ((Fn)d_off)(w->tlw, 0, 0, 0);
    r = to; ((Fn)d_size)(w->tlw, 0, 0, 0);
}
static void Frame(int n = 1, int ms = 6) { for (int i = 0; i < n; i++) { Sleep(ms); auto l = g_time; for (void* t : l) ((Fn)d_time)(t, 0, 0, 0); } }
static void Cmd(HWND h, DWORD flags, RECT from = {}, float fx = 0, float tx = 0) {
    int i = 0; while (i < sh->count && sh->slots[i].hwnd != (LONG64)h) i++;
    if (i == sh->count) sh->count++;
    auto& s = sh->slots[i]; s.seq++; s.hwnd = (LONG64)h; s.flags = flags; s.from = from; s.armUntil = GetTickCount64() + 400;
    s.slideFromX = fx; s.slideToX = tx; s.slideFromY = s.slideToY = 0; s.omega = 30; s.zeta = .85f; s.slideOmega = 30; s.slideZeta = 1; s.id = ++g_id; s.seq++;
}
static bool Near(R a, RECT b, float e = 1) { return fabsf(a.l - b.left) < e && fabsf(a.t - b.top) < e && fabsf(a.r - b.right) < e && fabsf(a.b - b.bottom) < e; }
static bool Identity(Win* w) { const float* m = M(w); return m[0] == 1 && m[3] == 1 && m[4] == 0 && m[5] == 0; }

int main() {
    static char dm[0x500]; static void* dmp = dm; static CRITICAL_SECTION cs; InitializeCriticalSection(&cs);
    At<void*>(dm, 0x30) = dm; At<void*>(dm, 0x1a8) = dm;
    TileSyms s{ (void*)Nop, (void*)Nop, (void*)Nop, (void*)NopWd, (void*)Reg, (void*)Unreg, (void*)Wake, (void*)NewMatrix, (void*)UpdMatrix, (void*)SetTr, (void*)FindWd, (void*)Rel, &dmp, &cs };
    if (HANDLE live = OpenFileMappingW(FILE_MAP_READ, FALSE, DWMX_TILE_SECTION)) { CloseHandle(live); printf("a real engine is running, not touching its section\n"); return 2; }
    if (!TileStart(s, nullptr, Hook)) return 1;
    sh = (DwmxTileShared*)MapViewOfFile(OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, DWMX_TILE_SECTION), FILE_MAP_ALL_ACCESS, 0, 0, 0);
    RECT A{ 0, 0, 1000, 800 }, B{ 1000, 0, 1500, 400 }, C{ 200, 300, 900, 700 };
    HWND h1 = (HWND)0x1111, h2 = (HWND)0x2222, h3 = (HWND)0x3333;

    Win* a = NewWin(h1, A);
    Move(a, B); CHECK(Identity(a) && g_time.empty(), "a window without commands is left alone");
    Move(a, A);
    Cmd(h1, DWMXT_ARM, A); Move(a, B);
    CHECK(Near(Shown(a), A, .01f), "no jump in the frame of the move"); CHECK(g_time.size() == 1 && g_wakes == 1, "on the frame list once, loop woken");
    Frame(8); R mid = Shown(a); CHECK(mid.l > 20 && mid.l < 1000, "moving, l=%f", mid.l);
    Cmd(h1, DWMXT_ARM, B); Move(a, C); CHECK(fabsf(Shown(a).l - mid.l) < .5f && fabsf(Shown(a).b - mid.b) < .5f, "retarget continues from where it is: %f vs %f", Shown(a).l, mid.l);
    Frame(110); CHECK(Near(Shown(a), C) && Identity(a) && g_time.empty() && g_matrices == 0, "settles, cleans up (list %zu, matrices %d)", g_time.size(), g_matrices);

    Cmd(h1, DWMXT_ARM, C); Move(a, A); Frame(3); Sleep(420); Move(a, B);
    CHECK(Identity(a), "a drag in the middle takes over at once");

    // Workspace switch: one in, one out.
    Win* b = NewWin(h2, A); Win* c = NewWin(h3, A);
    Cmd(h2, DWMXT_SLIDE | DWMXT_SLIDE_SET | DWMXT_HOLD, {}, 2600); TileKick(); Frame(5);
    CHECK(fabsf(M(b)[4] - 2600) < .01f, "held off screen: %f", M(b)[4]);
    Cmd(h2, DWMXT_SLIDE); Cmd(h3, DWMXT_SLIDE, {}, 0, -2600); TileKick(); Frame(6);
    CHECK(fabsf((M(b)[4] - M(c)[4]) - 2600) < 60, "both travel together: gap %f", M(b)[4] - M(c)[4]);
    float turn = M(c)[4]; Cmd(h3, DWMXT_SLIDE); Cmd(h2, DWMXT_SLIDE, {}, 0, 2600); TileKick();
    CHECK(fabsf(M(c)[4] - turn) < .01f, "turning around has no jump");
    // By the clock: 30 rad/s settles in about 0.4 s, and the 0.7 s away limit counts from there.
    ULONGLONG t0 = GetTickCount64(); while (GetTickCount64() - t0 < 600) Frame();
    CHECK(Identity(c), "came back"); CHECK(fabsf(M(b)[4] - 2600) < 1, "stays away until hidden: %f", M(b)[4]);
    Sleep(720); Frame(2); CHECK(Identity(b) && g_time.empty(), "never left off screen for good");
    Cmd(h2, DWMXT_SLIDE | DWMXT_SLIDE_SET | DWMXT_HOLD, {}, 2600); TileKick(); Sleep(620); Frame(90); CHECK(Identity(b), "hold without a follow-up lets go");

    // Lifetime and hostile input.
    Cmd(h3, DWMXT_ARM, A); Move(c, B); Frame(2); ((void(__fastcall*)(void*, void*))d_destroy)(dm, c->wd);
    CHECK(g_time.empty() && g_matrices == 0, "window destroyed in mid-flight"); memset(c->wd, 0xDD, sizeof c->wd); Frame(3);
    Cmd(h1, DWMXT_ARM, A); Move(a, C); At<void*>(a->t3d, 0x140) = a; Frame(2); CHECK(Identity(a), "yields to DWM's own animation"); At<void*>(a->t3d, 0x140) = nullptr;
    Cmd(h1, DWMXT_SLIDE | DWMXT_SLIDE_SET, {}, NAN, INFINITY); sh->slots[0].omega = NAN; TileKick(); Frame(3); CHECK(std::isfinite(M(a)[4]), "NaN filtered");
    sh->slots[0].seq |= 1; Move(a, A); CHECK(true, "writer died inside a slot"); sh->slots[0].seq++;
    LONG n = sh->count; sh->count = 0x7fffffff; TileKick(); Move(a, B); sh->count = n;
    Cmd(h1, DWMXT_ARM, B); Move(a, A); Frame(2); TileStop(); CHECK(Identity(a) && g_time.empty() && g_matrices == 0 && sh->enginePid == 0, "stop in mid-flight");
    CHECK(g_faults == 0, "%d faults", g_faults);
    printf(g_bad ? "%d FAILED\n" : "all passed\n", g_bad); return g_bad != 0;
}
