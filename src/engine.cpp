// SPDX-License-Identifier: GPL-2.0-or-later
// Engine side of dwmx.dll: runs inside dwm.exe, hooks uDWM.dll.
#define DWMX_BUILD
#include "engine.h"
#include "config.h"
#include "shared.h"
#include "portal.h"
#include "material.h"
#include "animation.h"
#include "genie.h"
#include "blur.h"
#include "tile.h"
#include "layerguard.h"
#include "../third_party/minhook/include/MinHook.h"
#include <d2d1.h>
#include <psapi.h>
#include <sddl.h>
#include <cmath>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

// ---------- logging ----------
static wchar_t g_dataDir[MAX_PATH];
static SRWLOCK g_logLock = SRWLOCK_INIT;

void Log(const wchar_t* fmt, ...) {
    wchar_t line[1024];
    SYSTEMTIME t; GetLocalTime(&t);
    int n = swprintf(line, 1024, L"%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list ap; va_start(ap, fmt);
    _vsnwprintf_s(line + n, 1024 - n, _TRUNCATE, fmt, ap);
    va_end(ap);
    OutputDebugStringW(line);
    AcquireSRWLockExclusive(&g_logLock);
    wchar_t path[MAX_PATH];
    swprintf(path, MAX_PATH, L"%s\\engine.log", g_dataDir);
    FILE* f = nullptr;
    if (_wfopen_s(&f, path, L"a, ccs=UTF-8") == 0 && f) { fwprintf(f, L"%s\n", line); fclose(f); }
    ReleaseSRWLockExclusive(&g_logLock);
}

namespace {

// ---------- resolved uDWM internals ----------
struct Syms {
    void* GetRadiusFromCornerStyle;
    void* GetRoundedBorderColor;
    void* TreatAsActiveWindow;
    void* GetShadowParameters;
    void* UpdateWindowVisuals;
    void* AcrylicGetActiveBrush;
    void* MicaGetActiveBrush;
    void* LightMicaGetActiveBrush;
    void* GetEffectiveSystemBackdropType;
    void* BackdropSetState;
    void* GetWindowData;
    void* FindWindowDataByHwnd;
    void* WindowDataOnColorizationUpdated;
    void** DesktopManagerInstance;
    CRITICAL_SECTION* DwmInstanceLock;
} S;

struct Layout {
    size_t tlwWindowData = 0;   // CTopLevelWindow -> CWindowData*
    size_t wdHwnd = 0x28;       // CWindowData -> HWND
    size_t wdTopLevel = 0x1b8;  // CWindowData -> CTopLevelWindow*
    size_t dmWindowList = 0x1a8;// CDesktopManager -> CWindowList*
} L;

using GetRadius_t = float(__fastcall*)(void* tlw);
using GetBorderColor_t = D2D1_COLOR_F*(__fastcall*)(void* tlw, D2D1_COLOR_F* out);
using TreatActive_t = bool(__fastcall*)(void* tlw);
using GetShadowParams_t = void(__fastcall*)(int style, int dpi, float* radius, float* offsetY, float* opA, float* opB);
using UpdateWindowVisuals_t = HRESULT(__fastcall*)(void* tlw, void* a2, void* a3, void* a4);
using GetActiveBrush_t = void*(__fastcall*)(void* backdropVisual);
using SetState_t = HRESULT(__fastcall*)(void* bv, int state, bool dark, bool animate);
using GetBackdropType_t = int(__fastcall*)(void* tlw);
using FindWD_t = void*(__fastcall*)(void* list, HWND hwnd);
using WDOnColor_t = void(__fastcall*)(void* wd);

GetRadius_t o_GetRadius;
GetBorderColor_t o_GetBorderColor;
GetShadowParams_t o_GetShadowParams;
UpdateWindowVisuals_t o_UpdateWindowVisuals;
GetActiveBrush_t o_AcrylicBrush, o_MicaBrush, o_LightMicaBrush;
GetBackdropType_t o_GetBackdropType;
SetState_t o_SetState;

// ---------- state ----------
PortalShared* g_portalShared; HANDLE g_portalEvent;   // portal.h
DwmxShared* g_shared;
HANDLE g_section, g_event, g_stopEvent, g_worker;
volatile bool g_enabled;      // false = every hook is a pure passthrough
volatile bool g_layoutBad;    // a sanity check failed: passthrough forever
Config g_config;
volatile bool g_debug;            // [engine] debug=1 in dwmx.ini: log what hooks change
SRWLOCK g_stateLock = SRWLOCK_INIT;
std::unordered_map<HWND, DwmxValues> g_api;        // values set through the API
std::unordered_map<DWORD, std::wstring> g_pidExe;  // pid -> lower-case exe name
thread_local void* t_currentTlw;                   // window whose visuals are being updated on this thread
std::unordered_map<void*, HWND> g_backdropOwner;   // CSystemBackdropVisual* -> window (guarded by g_stateLock)

HWND HwndOf(void* tlw) {
    if (!tlw || g_layoutBad) return nullptr;
    __try {
        void* wd = *(void**)((char*)tlw + L.tlwWindowData);
        if (!wd) return nullptr;
        HWND h = *(HWND*)((char*)wd + L.wdHwnd);
        if (*(void**)((char*)wd + L.wdTopLevel) != tlw) { g_layoutBad = true; Log(L"layout check failed: wd->tlw != tlw"); return nullptr; }
        return h;
    } __except (EXCEPTION_EXECUTE_HANDLER) { g_layoutBad = true; Log(L"layout read faulted"); return nullptr; }
}

std::wstring ExeOf(HWND h) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    auto it = g_pidExe.find(pid);
    if (it != g_pidExe.end()) return it->second;
    std::wstring name;
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t buf[MAX_PATH]; DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(p, 0, buf, &n)) {
            const wchar_t* b = wcsrchr(buf, L'\\');
            name = b ? b + 1 : buf;
            for (auto& c : name) c = towlower(c);
        }
        CloseHandle(p);
    }
    g_pidExe[pid] = name;
    return name;
}

// Effective style for one window: API values > [app:exe] rule > [global] rule.
struct Effective {
    bool excluded = false;
    bool hasRadius = false; float radius = 0; bool radiusFromApi = false;
    bool hasBorder = false; DWORD border = 0;
    bool hasBorderInactive = false; DWORD borderInactive = 0;
    ShadowRule shadow;
    bool hasApiShadow = false; DWMX_SHADOW apiShadow{};
    int backdrop = BACKDROP_STOCK;         // BACKDROP_*
    bool backdropFromApi = false;
    MaterialParams material;
};

bool Resolve(void* tlw, Effective* e) {
    if (!g_enabled) return false;
    HWND h = HwndOf(tlw);
    if (!h) return false;
    AcquireSRWLockExclusive(&g_stateLock);
    const Rule& g = g_config.global;
    const Rule* app = nullptr;
    if (!g_config.apps.empty()) {
        auto it = g_config.apps.find(ExeOf(h));
        if (it != g_config.apps.end()) app = &it->second;
    }
    auto pick = [&](auto Rule::*has, auto Rule::*val, bool& outHas, auto& out) {
        if (app && app->*has) { outHas = true; out = app->*val; }
        else if (g.*has) { outHas = true; out = g.*val; }
    };
    bool ex = false;
    pick(&Rule::hasExcluded, &Rule::excluded, ex, e->excluded);
    pick(&Rule::hasRadius, &Rule::radius, e->hasRadius, e->radius);
    pick(&Rule::hasBorder, &Rule::border, e->hasBorder, e->border);
    pick(&Rule::hasBorderInactive, &Rule::borderInactive, e->hasBorderInactive, e->borderInactive);
    e->shadow = g.shadow;
    if (app) e->shadow.Merge(app->shadow);
    pick(&Rule::hasBackdrop, &Rule::backdrop, ex, e->backdrop);
    e->material = g.material;
    if (app && app->hasMaterial) e->material = app->material;
    auto it = g_api.find(h);
    if (it != g_api.end()) {
        const DwmxValues& v = it->second;
        if (v.mask & SLOT_EXCLUDED) e->excluded = v.excluded != 0;
        if ((v.mask & SLOT_RADIUS) && v.radius >= 0) { e->hasRadius = true; e->radius = v.radius; e->radiusFromApi = true; }
        if ((v.mask & SLOT_BORDER) && v.border != DWMX_COLOR_DEFAULT) { e->hasBorder = true; e->border = v.border; }
        if ((v.mask & SLOT_BORDER_INACTIVE) && v.borderInactive != DWMX_COLOR_DEFAULT) { e->hasBorderInactive = true; e->borderInactive = v.borderInactive; }
        if (v.mask & SLOT_SHADOW) { e->hasApiShadow = true; e->apiShadow = v.shadow; }
        if ((v.mask & SLOT_BACKDROP) && v.backdrop.kind != DWMXBD_DEFAULT) {
            const DWMX_BACKDROP& b = v.backdrop;
            e->backdrop = b.kind == DWMXBD_GLASS ? BACKDROP_GLASS : BACKDROP_NONE;
            e->backdropFromApi = true;
            if (b.blurRadius > 0) e->material.blur = b.blurRadius / 3;
            if (b.saturation > 0) e->material.saturation = b.saturation;
            if (b.tint != DWMX_COLOR_DEFAULT) e->material.tintDark = e->material.tintLight = b.tint;
            if (b.luminosity >= 0) e->material.luminosity = b.luminosity;
            if (b.grain >= 0) e->material.grain = b.grain;
        }
    }
    ReleaseSRWLockExclusive(&g_stateLock);
    return !e->excluded;
}

D2D1_COLOR_F ToColor(DWORD argb) {
    return { ((argb >> 16) & 255) / 255.f, ((argb >> 8) & 255) / 255.f, (argb & 255) / 255.f, (argb >> 24) / 255.f };
}

// ---------- hooks ----------
float __fastcall Hk_GetRadius(void* tlw) {
    float r = o_GetRadius(tlw);
    Effective e;
    if (!Resolve(tlw, &e) || !e.hasRadius) return r;
    // Config never rounds windows that asked to stay square; an explicit API call does.
    if (r <= 0 && !e.radiusFromApi) return r;
    if (g_debug) Log(L"radius %p: %.1f -> %.1f", HwndOf(tlw), r, e.radius);
    return e.radius;
}

D2D1_COLOR_F* __fastcall Hk_GetBorderColor(void* tlw, D2D1_COLOR_F* out) {
    D2D1_COLOR_F* res = o_GetBorderColor(tlw, out);
    Effective e;
    if (!Resolve(tlw, &e)) return res;
    bool active = ((TreatActive_t)S.TreatAsActiveWindow)(tlw);
    if (active && e.hasBorder) *out = ToColor(e.border);
    else if (!active && e.hasBorderInactive) *out = ToColor(e.borderInactive);
    else if (!active && e.hasBorder && !e.hasBorderInactive) *out = ToColor(e.border);
    if (g_debug) Log(L"border %p active=%d -> %.2f %.2f %.2f %.2f", HwndOf(tlw), active, out->r, out->g, out->b, out->a);
    return res;
}

// Styles 2/3 = active (soft/strong), 4/5 = inactive, 1 = small popup shadow.
void __fastcall Hk_GetShadowParams(int style, int dpi, float* radius, float* offsetY, float* opA, float* opB) {
    o_GetShadowParams(style, dpi, radius, offsetY, opA, opB);
    if (!g_enabled) return;
    bool active = style == 2 || style == 3;
    Effective e;
    bool perWindow = t_currentTlw && Resolve(t_currentTlw, &e);
    AcquireSRWLockShared(&g_stateLock);
    ShadowRule sr = perWindow ? e.shadow : g_config.global.shadow;
    ReleaseSRWLockShared(&g_stateLock);
    float scale = dpi / 96.f;
    if (sr.hasSize) *radius *= sr.size;
    if (sr.hasOffset) *offsetY *= sr.offset;
    float op = active ? sr.opacityActive : sr.opacityInactive;
    bool hasOp = active ? sr.hasOpacityActive : sr.hasOpacityInactive;
    if (hasOp) { *opA *= op; *opB *= op; }
    if (perWindow && e.hasApiShadow) {
        const DWMX_SHADOW& a = e.apiShadow;
        if (a.radius >= 0) *radius = a.radius * scale;
        if (!std::isnan(a.offsetY)) *offsetY = a.offsetY * scale;
        float o = active ? a.opacityActive : a.opacityInactive;
        if (o >= 0) { float k = *opA > 0 ? o / *opA : 0; *opA = o; *opB = *opB * k; }
    }
    *opA = min(max(*opA, 0.f), 1.f);
    *opB = min(max(*opB, 0.f), 1.f);
    if (g_debug) Log(L"shadow style=%d dpi=%d window=%p -> r=%.1f y=%.1f a=%.2f b=%.2f", style, dpi, perWindow ? HwndOf(t_currentTlw) : nullptr, *radius, *offsetY, *opA, *opB);
}

HRESULT __fastcall Hk_UpdateWindowVisuals(void* tlw, void* a2, void* a3, void* a4) {
    void* prev = t_currentTlw;
    t_currentTlw = tlw;
    HRESULT hr = o_UpdateWindowVisuals(tlw, a2, a3, a4);
    t_currentTlw = prev;
    return hr;
}

// Which material applies to a backdrop visual (also records its owner window while a CTopLevelWindow is at hand).
bool BackdropEffective(void* bv, Effective* e, HWND* owner) {
    HWND h = nullptr;
    if (t_currentTlw) {
        h = HwndOf(t_currentTlw);
        if (!h || !Resolve(t_currentTlw, e)) return false;
        AcquireSRWLockExclusive(&g_stateLock);
        g_backdropOwner[bv] = h;
        ReleaseSRWLockExclusive(&g_stateLock);
    } else {
        AcquireSRWLockShared(&g_stateLock);
        auto it = g_backdropOwner.find(bv);
        if (it != g_backdropOwner.end()) h = it->second;
        e->backdrop = g_config.global.hasBackdrop ? g_config.global.backdrop : BACKDROP_STOCK;
        e->material = g_config.global.material;
        ReleaseSRWLockShared(&g_stateLock);
        if (!h) return false;
    }
    if (owner) *owner = h;
    return true;
}

// Every CSystemBackdropVisual subclass returns its brush from a shared cache; we swap in the dwmx material.
void* BackdropBrush(GetActiveBrush_t orig, void* bv) {
    void* stock = orig(bv);
    if (!g_enabled || !stock) return stock;
    HWND h = nullptr;
    Effective e;
    if (!BackdropEffective(bv, &e, &h) || e.backdrop != BACKDROP_GLASS) return stock;
    bool dark = *((bool*)bv + 0xb0);
    void* mine = MaterialGetBrush(stock, dark, e.material);
    if (g_debug) Log(L"backdrop %p dark=%d -> %s", h, dark, mine ? L"glass" : L"stock (material failed)");
    return mine ? mine : stock;
}
void* __fastcall Hk_AcrylicBrush(void* bv) { return BackdropBrush(o_AcrylicBrush, bv); }
void* __fastcall Hk_MicaBrush(void* bv) { return BackdropBrush(o_MicaBrush, bv); }
void* __fastcall Hk_LightMicaBrush(void* bv) { return BackdropBrush(o_LightMicaBrush, bv); }

// state 1 = active (material brush), 2 = inactive (solid fallback color), 3 = high contrast.
HRESULT __fastcall Hk_SetState(void* bv, int state, bool dark, bool animate) {
    if (g_enabled && state == 2) {
        Effective e;
        if (BackdropEffective(bv, &e, nullptr) && e.material.inactive) state = 1;   // glass_inactive: any backdrop stays live
    }
    return o_SetState(bv, state, dark, animate);
}

// DWMSBT_*: 0 auto, 1 none, 2 mica, 3 acrylic, 4 tabbed. The API can force a material onto any window.
int __fastcall Hk_GetBackdropType(void* tlw) {
    int t = o_GetBackdropType(tlw);
    Effective e;
    if (!Resolve(tlw, &e) || !e.backdropFromApi) return t;
    if (e.backdrop == BACKDROP_NONE) return 1;
    if (e.backdrop == BACKDROP_GLASS && t <= 1) return 3;
    return t;
}

// ---------- refresh ----------
void RefreshWindow(HWND h) {
    if (!S.DesktopManagerInstance || !*S.DesktopManagerInstance) return;
    EnterCriticalSection(S.DwmInstanceLock);
    __try {
        void* list = *(void**)((char*)*S.DesktopManagerInstance + L.dmWindowList);
        void* wd = list ? ((FindWD_t)S.FindWindowDataByHwnd)(list, h) : nullptr;
        if (wd) ((WDOnColor_t)S.WindowDataOnColorizationUpdated)(wd);
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log(L"refresh faulted for %p", h); }
    LeaveCriticalSection(S.DwmInstanceLock);
}

BOOL CALLBACK RefreshEnum(HWND h, LPARAM) { RefreshWindow(h); return TRUE; }
void RefreshAll() { EnumWindows(RefreshEnum, 0); }

// Rebuilds g_api from shared memory. Returns windows whose values changed.
std::vector<HWND> SyncApi() {
    std::unordered_map<HWND, DwmxValues> next;
    for (DwmxSlot& sl : g_shared->slots) {
        LONG64 h = sl.hwnd;
        if (!h) continue;
        DwmxValues v;
        if (!DwmxReadSlot(sl, h, &v)) continue;
        if (!IsWindow((HWND)h) || v.mask == 0) {
            next[(HWND)h] = {};   // refresh once more so the stock look comes back, then free the slot
            InterlockedCompareExchange64(&sl.hwnd, 0, h);
            continue;
        }
        next[(HWND)h] = v;
    }
    std::vector<HWND> changed;
    AcquireSRWLockExclusive(&g_stateLock);
    for (auto& [h, v] : next) {
        auto it = g_api.find(h);
        if (it == g_api.end() || memcmp(&it->second, &v, sizeof v) != 0) changed.push_back(h);
    }
    for (auto& [h, v] : g_api) if (!next.count(h)) changed.push_back(h);
    g_api.clear();
    for (auto& [h, v] : next) if (v.mask) g_api[h] = v;
    ReleaseSRWLockExclusive(&g_stateLock);
    return changed;
}

DWORD WINAPI Worker(void*) {
    wchar_t ini[MAX_PATH];
    swprintf(ini, MAX_PATH, L"%s\\dwmx.ini", g_dataDir);
    HANDLE watch = FindFirstChangeNotificationW(g_dataDir, FALSE, FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME);
    FILETIME lastIni{};
    for (;;) {
        HANDLE hs[4] = { g_stopEvent, g_event }; DWORD n = 2;
        DWORD tile = TileEvent() ? n++ : MAXDWORD, file = watch != INVALID_HANDLE_VALUE ? n++ : MAXDWORD;
        if (tile != MAXDWORD) hs[tile] = TileEvent();
        if (file != MAXDWORD) hs[file] = watch;
        DWORD w = WaitForMultipleObjects(n, hs, FALSE, 2000);
        if (w == WAIT_OBJECT_0) break;
        if (tile != MAXDWORD && w == WAIT_OBJECT_0 + tile) { TileKick(); continue; }   // only this: it has a frame to catch
        if (file != MAXDWORD && w == WAIT_OBJECT_0 + file) FindNextChangeNotification(watch);
        // config
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        if (GetFileAttributesExW(ini, GetFileExInfoStandard, &fa) && CompareFileTime(&fa.ftLastWriteTime, &lastIni) != 0) {
            lastIni = fa.ftLastWriteTime;
            Config c = LoadConfig(ini);
            AcquireSRWLockExclusive(&g_stateLock);
            g_config = std::move(c);
            g_pidExe.clear();
            g_debug = GetPrivateProfileIntW(L"engine", L"debug", 0, ini) != 0;
            AnimConfig anc = AnimLoadConfig(ini);
            AnimSetConfig(anc);
            GenieConfig gc;
            auto mesh = [&](const AnimSpec& a, MeshAnim* m) {
                m->enabled = a.mode == 3; m->style = a.style; m->amount = a.amount;
                m->duration = (DWORD)(a.duration * anc.durationScale + 0.5f);   // what the storyboard gets
                memcpy(m->curve, a.curve, sizeof m->curve);
            };
            mesh(anc.minimize, &gc.minimize);
            mesh(anc.restore, &gc.restore);
            mesh(anc.close, &gc.close);
            gc.portalHold = GetPrivateProfileIntW(L"animations", L"portal_hold", kPortalHold, ini);
            wchar_t pc[32]; GetPrivateProfileStringW(L"animations", L"portal_color", L"", pc, 32, ini);
            gc.portalColor = pc[0] == L'#' ? wcstoul(pc + 1, nullptr, 16) & 0xFFFFFF : kPortalColor;
            gc.log = anc.log;
            gc.test = GetPrivateProfileIntW(L"animations", L"genie_test", 0, ini);
            gc.grid = GetPrivateProfileIntW(L"animations", L"genie_grid", 20, ini);
            gc.wobbly = anc.wobbly;
            gc.wobblySettle = anc.wobblySettle;
            wchar_t fv[32];
            GetPrivateProfileStringW(L"animations", L"wobbly_stiffness", L"260", fv, 32, ini); gc.wobblyStiffness = (float)_wtof(fv);
            GetPrivateProfileStringW(L"animations", L"wobbly_restore", L"35", fv, 32, ini); gc.wobblyRestore = (float)_wtof(fv);
            GetPrivateProfileStringW(L"animations", L"wobbly_damping", L"9", fv, 32, ini); gc.wobblyDamping = (float)_wtof(fv);
            gc.wobblyRealGlass = GetPrivateProfileIntW(L"animations", L"wobbly_real_glass", 0, ini) != 0;
            gc.wobblyLiveBlur = GetPrivateProfileIntW(L"blur", L"jelly", 1, ini) == 1;   // 2: snapshot only
            GenieSetConfig(gc);
            BlurConfig bc;
            wchar_t bv[32]; GetPrivateProfileStringW(L"blur", L"kawase", L"on", bv, 32, ini);
            bc.enabled = _wcsicmp(bv, L"off") != 0 && _wcsicmp(bv, L"0") != 0;
            bc.log = GetPrivateProfileIntW(L"blur", L"debug", 0, ini) != 0;
            bc.logAll = GetPrivateProfileIntW(L"blur", L"debug", 0, ini) >= 2;
            GetPrivateProfileStringW(L"blur", L"strength", L"1", bv, 32, ini); bc.strength = (float)_wtof(bv);
            BlurSetConfig(bc);
            ReleaseSRWLockExclusive(&g_stateLock);
            Log(L"config loaded: %zu app rules", g_config.apps.size());
            RefreshAll();
        }
        BlurProbeTick(); LayerGuardTick();
        for (HWND h : SyncApi()) RefreshWindow(h);
        AcquireSRWLockExclusive(&g_stateLock);
        for (auto it = g_backdropOwner.begin(); it != g_backdropOwner.end();) it = IsWindow(it->second) ? std::next(it) : g_backdropOwner.erase(it);
        ReleaseSRWLockExclusive(&g_stateLock);
    }
    if (watch != INVALID_HANDLE_VALUE) FindCloseChangeNotification(watch);
    return 0;
}

// ---------- symbols ----------
bool ModuleStamp(HMODULE m, DWORD* ts, DWORD* size) {
    auto dos = (IMAGE_DOS_HEADER*)m;
    auto nt = (IMAGE_NT_HEADERS*)((char*)m + dos->e_lfanew);
    *ts = nt->FileHeader.TimeDateStamp;
    *size = nt->OptionalHeader.SizeOfImage;
    return true;
}

void* Sym(HMODULE m, const wchar_t* section, const wchar_t* ini, const wchar_t* name) {
    wchar_t buf[64];
    GetPrivateProfileStringW(section, name, L"", buf, 64, ini);
    if (!buf[0]) { Log(L"missing symbol %s", name); return nullptr; }
    return (char*)m + wcstoull(buf, nullptr, 16);
}

bool ResolveSymbols() {
    HMODULE udwm = GetModuleHandleW(L"udwm.dll");
    if (!udwm) { Log(L"udwm.dll not loaded"); return false; }
    wchar_t ini[MAX_PATH];
    swprintf(ini, MAX_PATH, L"%s\\symbols.ini", g_dataDir);
    DWORD ts, size;
    ModuleStamp(udwm, &ts, &size);
    wchar_t sect[64];
    swprintf(sect, 64, L"udwm.dll-%08X-%08X", ts, size);
    S.GetRadiusFromCornerStyle = Sym(udwm, sect, ini, L"CTopLevelWindow::GetRadiusFromCornerStyle");
    S.GetRoundedBorderColor = Sym(udwm, sect, ini, L"CTopLevelWindow::GetRoundedBorderColor");
    S.TreatAsActiveWindow = Sym(udwm, sect, ini, L"CTopLevelWindow::TreatAsActiveWindow");
    S.GetShadowParameters = Sym(udwm, sect, ini, L"CWindowBorder::GetShadowParameters");
    S.UpdateWindowVisuals = Sym(udwm, sect, ini, L"CTopLevelWindow::UpdateWindowVisuals");
    S.AcrylicGetActiveBrush = Sym(udwm, sect, ini, L"CAcrylicSystemBackdropVisual::GetActiveBrush");
    S.MicaGetActiveBrush = Sym(udwm, sect, ini, L"CMicaSystemBackdropVisual::GetActiveBrush");
    S.LightMicaGetActiveBrush = Sym(udwm, sect, ini, L"CLightMicaSystemBackdropVisual::GetActiveBrush");
    S.GetEffectiveSystemBackdropType = Sym(udwm, sect, ini, L"CTopLevelWindow::GetEffectiveSystemBackdropType");
    S.BackdropSetState = Sym(udwm, sect, ini, L"CSystemBackdropVisual::SetState");
    S.GetWindowData = Sym(udwm, sect, ini, L"CTopLevelWindow::GetWindowData");
    S.FindWindowDataByHwnd = Sym(udwm, sect, ini, L"CWindowList::FindWindowDataByHwnd");
    S.WindowDataOnColorizationUpdated = Sym(udwm, sect, ini, L"CWindowData::OnColorizationUpdated");
    S.DesktopManagerInstance = (void**)Sym(udwm, sect, ini, L"CDesktopManager::s_pDesktopManagerInstance");
    S.DwmInstanceLock = (CRITICAL_SECTION*)Sym(udwm, sect, ini, L"CDesktopManager::s_csDwmInstance");
    for (void** p = (void**)&S; p < (void**)(&S + 1); p++) if (!*p) { Log(L"symbols for %s incomplete; run dwmxctl symbols", sect); return false; }

    // CTopLevelWindow::GetWindowData is `mov rax, [rcx+disp32]; ret`.
    auto b = (const BYTE*)S.GetWindowData;
    if (b[0] == 0x48 && b[1] == 0x8B && b[2] == 0x81 && b[7] == 0xC3) L.tlwWindowData = *(const DWORD*)(b + 3);
    else { Log(L"unexpected GetWindowData code"); return false; }
    Log(L"layout: tlw->wd=%#zx wd->hwnd=%#zx wd->tlw=%#zx dm->list=%#zx", L.tlwWindowData, L.wdHwnd, L.wdTopLevel, L.dmWindowList);
    return true;
}

void SendPortal(const RECT& window, DWORD pull, DWORD hold, DWORD color) {
    if (!g_portalShared || !g_portalEvent) return;
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    LONG n = g_portalShared->head;
    g_portalShared->q[(ULONG)n % 16] = { now.QuadPart, window, pull, hold, color, 0 };
    MemoryBarrier();
    g_portalShared->head = n + 1;
    SetEvent(g_portalEvent);
}

bool Hook(void* target, void* detour, void** orig, const wchar_t* name) {
    MH_STATUS s = MH_CreateHook(target, detour, orig);
    if (s != MH_OK) { Log(L"MH_CreateHook %s: %S", name, MH_StatusToString(s)); return false; }
    return true;
}

bool CreateSharedState() {
    // DWM runs as a virtual account; let the interactive user, AppContainers and low-IL apps use the API.
    SECURITY_ATTRIBUTES sa{ sizeof sa };
    PSECURITY_DESCRIPTOR sd = nullptr;
    ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;GA;;;WD)(A;;GA;;;AC)(A;;GA;;;S-1-15-2-2)S:(ML;;NW;;;LW)", SDDL_REVISION_1, &sd, nullptr);
    sa.lpSecurityDescriptor = sd;
    g_section = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, sizeof(DwmxShared), DWMX_SECTION);
    bool existed = GetLastError() == ERROR_ALREADY_EXISTS;
    g_event = CreateEventW(&sa, FALSE, FALSE, DWMX_EVENT);
    CreateEventW(&sa, TRUE, TRUE, DWMX_STYLES);   // only its existence matters (settings program)
    if (HANDLE ps = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, sizeof(PortalShared), DWMX_PORTAL_SECTION))
        g_portalShared = (PortalShared*)MapViewOfFile(ps, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(PortalShared));
    g_portalEvent = CreateEventW(&sa, FALSE, FALSE, DWMX_PORTAL_EVENT);
    if (sd) LocalFree(sd);
    if (!g_section || !g_event) { Log(L"shared state: %lu", GetLastError()); return false; }
    g_shared = (DwmxShared*)MapViewOfFile(g_section, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(DwmxShared));
    if (!g_shared) return false;
    if (!existed || g_shared->magic != kDwmxMagic) {
        ZeroMemory(g_shared, sizeof(DwmxShared));
        g_shared->protocol = DWMX_PROTOCOL;
        g_shared->magic = kDwmxMagic;
    }
    return true;
}

// The user's own programs only: unlike the API section, sandboxed apps have no business moving other windows around.
bool StartTiling(const TileSyms& ts, TileHook hook) {
    SECURITY_ATTRIBUTES sa{ sizeof sa };
    PSECURITY_DESCRIPTOR sd = nullptr;
    ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;GA;;;OW)(A;;GA;;;S-1-5-90-0)(A;;GA;;;SY)(A;;GA;;;IU)", SDDL_REVISION_1, &sd, nullptr);
    sa.lpSecurityDescriptor = sd;
    bool ok = TileStart(ts, &sa, hook);
    if (sd) LocalFree(sd);
    return ok;
}

} // namespace


bool EngineStart(HMODULE self) {
    // Data dir = %ProgramData%\dwmx (this dll runs from its bin\ subfolder).
    GetModuleFileNameW(self, g_dataDir, MAX_PATH);
    for (int i = 0; i < 2; i++) if (wchar_t* s = wcsrchr(g_dataDir, L'\\')) *s = 0;
    Log(L"engine starting in pid %lu", GetCurrentProcessId());
    if (!ResolveSymbols()) return false;
    if (!CreateSharedState()) return false;
    if (MH_Initialize() != MH_OK) { Log(L"MH_Initialize failed"); return false; }
    bool ok = Hook(S.GetRadiusFromCornerStyle, (void*)Hk_GetRadius, (void**)&o_GetRadius, L"GetRadius")
           && Hook(S.GetRoundedBorderColor, (void*)Hk_GetBorderColor, (void**)&o_GetBorderColor, L"GetBorderColor")
           && Hook(S.GetShadowParameters, (void*)Hk_GetShadowParams, (void**)&o_GetShadowParams, L"GetShadowParams")
           && Hook(S.UpdateWindowVisuals, (void*)Hk_UpdateWindowVisuals, (void**)&o_UpdateWindowVisuals, L"UpdateWindowVisuals")
           && Hook(S.AcrylicGetActiveBrush, (void*)Hk_AcrylicBrush, (void**)&o_AcrylicBrush, L"AcrylicBrush")
           && Hook(S.MicaGetActiveBrush, (void*)Hk_MicaBrush, (void**)&o_MicaBrush, L"MicaBrush")
           && Hook(S.LightMicaGetActiveBrush, (void*)Hk_LightMicaBrush, (void**)&o_LightMicaBrush, L"LightMicaBrush")
           && Hook(S.BackdropSetState, (void*)Hk_SetState, (void**)&o_SetState, L"SetState")
           && Hook(S.GetEffectiveSystemBackdropType, (void*)Hk_GetBackdropType, (void**)&o_GetBackdropType, L"GetBackdropType");
    if (!ok) { MH_Uninitialize(); return false; }
    if (MH_EnableHook(MH_ALL_HOOKS) != MH_OK) { Log(L"MH_EnableHook failed"); MH_Uninitialize(); return false; }
    g_enabled = true;
    {
        HMODULE udwm = GetModuleHandleW(L"udwm.dll");
        wchar_t ini[MAX_PATH]; swprintf(ini, MAX_PATH, L"%s\\symbols.ini", g_dataDir);
        DWORD ts, size; ModuleStamp(udwm, &ts, &size);
        wchar_t sect[64]; swprintf(sect, 64, L"udwm.dll-%08X-%08X", ts, size);
        auto hook = [](void* t, void* d, void** o, const wchar_t* n) { return Hook(t, d, o, n) && MH_EnableHook(t) == MH_OK; };
        if (!AnimStart(udwm, Sym(udwm, sect, ini, L"CTopLevelWindow3D::ConvertTimingFunctionToInterpolationParameters"), hook)) Log(L"animations unavailable");
        GenieSyms gs{
            Sym(udwm, sect, ini, L"CTopLevelWindow3D::CreateTransformMatrix"),
            Sym(udwm, sect, ini, L"CTopLevelWindow3D::EnsureSecondaryWindowRepresentation"),
            Sym(udwm, sect, ini, L"CTopLevelWindow3D::GetAnimationIds"),
            Sym(udwm, sect, ini, L"CVisual::SendSetOpacity"),
            Sym(udwm, sect, ini, L"CTopLevelWindow3D::EnsureRenderData"),
            Sym(udwm, sect, ini, L"CDrawBitmapInstruction::Create"),
            Sym(udwm, sect, ini, L"CCachedVisualImageProxy::Update"),
            Sym(udwm, sect, ini, L"CVisualProxy::SetClip"),
            Sym(udwm, sect, ini, L"CTopLevelWindow3D::OnOffsetUpdated"),
            Sym(udwm, sect, ini, L"CTopLevelWindow3D::StartAnimation"),
            Sym(udwm, sect, ini, L"CTopLevelWindow3D::ValidateVisual"),
            Sym(udwm, sect, ini, L"CDesktopManager::RegisterForGlobalTimeChangeNotification"),
            Sym(udwm, sect, ini, L"CDesktopManager::UnregisterForGlobalTimeChangeNotification"),
            Sym(udwm, sect, ini, L"CTopLevelWindow::ShowWindow"),
            Sym(udwm, sect, ini, L"CCompositor::CreateMeshGeometry2dProxy"),
            Sym(udwm, sect, ini, L"CMeshGeometry2dProxy::Update"),
            Sym(udwm, sect, ini, L"CCompositor::CreateGeometry2dGroupProxy"),
            Sym(udwm, sect, ini, L"CGeometry2dGroupProxy::Update"),
            Sym(udwm, sect, ini, L"CDrawMesh2DInstruction::Create"),
            Sym(udwm, sect, ini, L"CRenderDataVisual::ClearInstructions"),
            Sym(udwm, sect, ini, L"CBaseObject::Release"),
            Sym(udwm, sect, ini, L"CTopLevelWindow3D::StopAnimation"),
            Sym(udwm, sect, ini, L"CVisual::Unhide"),
            Sym(udwm, sect, ini, L"CCompositor::CreateMatrixTransformProxy"),
            Sym(udwm, sect, ini, L"CMatrixTransformProxy::Update"),
            Sym(udwm, sect, ini, L"CVisualProxy::SetTransform"),
            S.GetEffectiveSystemBackdropType,
            Sym(udwm, sect, ini, L"CTopLevelWindow3D::~CTopLevelWindow3D"),
            S.DesktopManagerInstance, S.DwmInstanceLock };
        if (MH_STATUS st = MH_OK; GenieStart(gs, hook, SendPortal)) Log(L"genie ready");
        else { (void)st; Log(L"genie unavailable"); }
        TileSyms ts2{
            Sym(udwm, sect, ini, L"CTopLevelWindow::OnOffsetUpdated"),
            Sym(udwm, sect, ini, L"CTopLevelWindow::OnWindowSizeUpdated"),
            Sym(udwm, sect, ini, L"CTopLevelWindow::OnGlobalTimeUpdated"),
            Sym(udwm, sect, ini, L"CWindowList::OnWindowDataDestroyed"),
            gs.RegisterGlobalTime, gs.UnregisterGlobalTime, Sym(udwm, sect, ini, L"CDesktopManager::PostStartAnimations"), gs.CreateMatrixTransformProxy, gs.MatrixTransformUpdate, gs.SetTransform,
            S.FindWindowDataByHwnd, gs.Release, S.DesktopManagerInstance, S.DwmInstanceLock };
        // Moving pictures of real windows is only done with the guard in place.
        HMODULE core = GetModuleHandleW(L"dwmcore.dll");
        wchar_t coreSect[64] = L"";
        if (core) {
            auto cnt = (IMAGE_NT_HEADERS*)((char*)core + ((IMAGE_DOS_HEADER*)core)->e_lfanew);
            swprintf(coreSect, 64, L"dwmcore.dll-%08X-%08X", cnt->FileHeader.TimeDateStamp, cnt->OptionalHeader.SizeOfImage);
        }
        bool guarded = core && LayerGuardStart(Sym(core, coreSect, ini, L"CDrawingContext::PushOffScreenRenderingLayer"), hook);
        Log(L"layer guard %s", guarded ? L"on" : L"unavailable");
        if (guarded && StartTiling(ts2, hook)) Log(L"tiling ready");
        else Log(L"tiling unavailable");
        if (BlurStart(ini, hook)) Log(L"blur ready");
        else Log(L"blur unavailable");
    }
    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_worker = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
    InterlockedExchange(&g_shared->enginePid, (LONG)GetCurrentProcessId());
    Log(L"engine running");
    return true;
}

// Called by dwmxctl through a remote thread before FreeLibrary.
extern "C" __declspec(dllexport) DWORD WINAPI DwmxEngineStop(void*) {
    Log(L"engine stopping");
    if (g_shared) InterlockedExchange(&g_shared->enginePid, 0);
    g_enabled = false;
    if (g_stopEvent) { SetEvent(g_stopEvent); WaitForSingleObject(g_worker, 5000); }
    TileStop();
    BlurStop();
    GenieStop();
    AnimStop();
    RefreshAll();                       // stock look back while hooks still pass through
    MH_DisableHook(MH_ALL_HOOKS);
    Sleep(300);                         // let any thread inside a detour leave it
    MH_Uninitialize();
    RefreshAll();
    Sleep(200);
    MaterialShutdown();
    long live = MaterialLiveObjects();
    if (live) {
        // DWM still references effect objects implemented in this dll: stay mapped (inert) instead of crashing DWM.
        HMODULE self;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCWSTR)&DwmxEngineStop, &self);
        Log(L"%ld effect objects still referenced by DWM: dll pinned until DWM restarts", live);
    }
    Log(L"engine stopped");
    return 0;
}
