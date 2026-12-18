// SPDX-License-Identifier: GPL-2.0-or-later
// Window animations. uDWM reads every open/close/minimize/... storyboard from the theme on each animation start
// (GetThemeAnimationProperty / GetThemeAnimationTransform / GetThemeTimingFunction, classes "Animations" and
// "TimingFunction"). We patch those three imports of uDWM.dll and rewrite what it gets back.
#include "animation.h"
#include "warp.h"
#include <uxtheme.h>
#include <cstdio>
#include <mutex>

void Log(const wchar_t* fmt, ...);   // engine.cpp

namespace {

using GetProp_t = HRESULT(WINAPI*)(HTHEME, int, int, TA_PROPERTY, void*, DWORD, DWORD*);
using GetTransform_t = HRESULT(WINAPI*)(HTHEME, int, int, DWORD, TA_TRANSFORM*, DWORD, DWORD*);
using GetTiming_t = HRESULT(WINAPI*)(HTHEME, int, TA_TIMINGFUNCTION*, DWORD, DWORD*);

GetProp_t o_GetProp;
GetTransform_t o_GetTransform;
GetTiming_t o_GetTiming;
void** g_slotProp; void** g_slotTransform; void** g_slotTiming;

SRWLOCK g_lock = SRWLOCK_INIT;
AnimConfig g_cfg;
volatile bool g_on;

AnimConfig Cfg() { AcquireSRWLockShared(&g_lock); AnimConfig c = g_cfg; ReleaseSRWLockShared(&g_lock); return c; }

const wchar_t* TypeName(int t) {
    switch (t) { case TATT_TRANSLATE_2D: return L"translate"; case TATT_SCALE_2D: return L"scale"; case TATT_OPACITY: return L"opacity"; case TATT_CLIP: return L"clip"; }
    return L"?";
}

void LogTransform(int sb, int target, DWORD idx, const TA_TRANSFORM* t, const wchar_t* tag) {
    if (t->eTransformType == TATT_OPACITY) {
        auto o = (const TA_TRANSFORM_OPACITY*)t;
        Log(L"anim %s sb=%d tgt=%d #%lu %s tf=%lu start=%lu dur=%lu flags=%x  %.2f -> %.2f", tag, sb, target, idx, TypeName(t->eTransformType),
            t->dwTimingFunctionId, t->dwStartTime, t->dwDurationTime, t->eFlags, o->rInitialOpacity, o->rOpacity);
    } else if (t->eTransformType == TATT_TRANSLATE_2D || t->eTransformType == TATT_SCALE_2D) {
        auto x = (const TA_TRANSFORM_2D*)t;
        Log(L"anim %s sb=%d tgt=%d #%lu %s tf=%lu start=%lu dur=%lu flags=%x  (%.2f,%.2f) -> (%.2f,%.2f) origin (%.2f,%.2f)", tag, sb, target, idx, TypeName(t->eTransformType),
            t->dwTimingFunctionId, t->dwStartTime, t->dwDurationTime, t->eFlags, x->rInitialX, x->rInitialY, x->rX, x->rY, x->rOriginX, x->rOriginY);
    } else {
        Log(L"anim %s sb=%d tgt=%d #%lu %s tf=%lu start=%lu dur=%lu flags=%x", tag, sb, target, idx, TypeName(t->eTransformType),
            t->dwTimingFunctionId, t->dwStartTime, t->dwDurationTime, t->eFlags);
    }
}

enum { SB_MINIMIZE = 94, SB_RESTORE = 95, SB_MOVE_START = 98, SB_MOVE_END = 99, SB_OPEN = 100, SB_CLOSE = 101 };
enum { TF_BASE = 0x4D00 };
volatile LONG g_tfMinimize = -1, g_tfRestore = -1;   // DWM's timing ids for those storyboards (seen in GetTransform)   // our timing function ids: TF_BASE + storyboard*2 (+1 = fade curve)

const AnimSpec* SpecFor(const AnimConfig& c, int sb) {
    switch (sb) {
    case SB_OPEN: return &c.open;
    case SB_CLOSE: return &c.close;
    case SB_MINIMIZE: return &c.minimize;
    case SB_RESTORE: return &c.restore;
    }
    return nullptr;
}

DWORD Scaled(const AnimConfig& c, DWORD ms) { return (DWORD)(ms * c.durationScale + 0.5f); }

// Open/close storyboards rebuilt from the spec: 0 scale, 1 opacity (CTopLevelWindow3D::StartAnimation reads only these two).
DWORD CustomCount(const AnimSpec&) { return 2; }

bool CustomTransform(const AnimConfig& c, int sb, const AnimSpec& s, DWORD idx, TA_TRANSFORM* t, DWORD cb) {
    bool open = sb == SB_OPEN;
    DWORD motion = Scaled(c, s.duration), fade = Scaled(c, s.fade);
    if (idx == 0 && cb >= sizeof(TA_TRANSFORM_2D)) {
        auto x = (TA_TRANSFORM_2D*)t;
        *x = {};
        x->header = { TATT_SCALE_2D, (DWORD)TF_BASE + sb * 2, 0, motion, (TA_TRANSFORM_FLAG)(TATF_HASINITIALVALUES | TATF_HASORIGINVALUES) };
        x->rInitialX = x->rInitialY = open ? s.scale : 1;
        x->rX = x->rY = open ? 1 : s.scale;
        x->rOriginX = x->rOriginY = 0.5f;
        return true;
    }
    if (idx == 1 && cb >= sizeof(TA_TRANSFORM_OPACITY)) {
        auto o = (TA_TRANSFORM_OPACITY*)t;
        *o = {};
        // Close: fade over the end of the motion, so the shrink is visible before the window disappears.
        DWORD start = open ? 0 : (motion > fade ? motion - fade : 0);
        o->header = { TATT_OPACITY, (DWORD)TF_BASE + sb * 2 + 1, start, fade, TATF_HASINITIALVALUES };
        o->rInitialOpacity = open ? s.opacity : 1;
        o->rOpacity = open ? 1 : s.opacity;
        return true;
    }
    return false;
}

HRESULT WINAPI Hk_GetProp(HTHEME th, int sb, int target, TA_PROPERTY prop, void* out, DWORD cb, DWORD* cbOut) {
    HRESULT hr = o_GetProp(th, sb, target, prop, out, cb, cbOut);
    if (!g_on) return hr;
    AnimConfig c = Cfg();
    const AnimSpec* s = SpecFor(c, sb);
    if (s && s->mode == 2 && (sb == SB_OPEN || sb == SB_CLOSE) && prop == TAP_TRANSFORMCOUNT && out && cb >= 4) {
        *(DWORD*)out = CustomCount(*s);
        if (cbOut) *cbOut = 4;
        hr = S_OK;
    }
    if (c.log && SUCCEEDED(hr) && out && cb >= 4) Log(L"anim prop sb=%d tgt=%d prop=%d -> %lu", sb, target, prop, *(DWORD*)out);
    return hr;
}

HRESULT WINAPI Hk_GetTransform(HTHEME th, int sb, int target, DWORD idx, TA_TRANSFORM* t, DWORD cb, DWORD* cbOut) {
    HRESULT hr = o_GetTransform(th, sb, target, idx, t, cb, cbOut);
    if (!g_on || !t) return hr;
    AnimConfig c = Cfg();
    {
        const AnimSpec* cs = SpecFor(c, sb);
        if (cs && cs->mode == 2 && (sb == SB_OPEN || sb == SB_CLOSE)) {
            // Our storyboard may have more transforms than the theme's: build them regardless of the stock result.
            if (!CustomTransform(c, sb, *cs, idx, t, cb)) return FAILED(hr) ? hr : E_INVALIDARG;
            if (cbOut) *cbOut = t->eTransformType == TATT_OPACITY ? sizeof(TA_TRANSFORM_OPACITY) : sizeof(TA_TRANSFORM_2D);
            if (c.log) LogTransform(sb, target, idx, t, L"out");
            return S_OK;
        }
    }
    if (FAILED(hr)) return hr;
    if (c.log) LogTransform(sb, target, idx, t, L"in ");
    if (c.wobbly && (sb == SB_MOVE_START || sb == SB_MOVE_END)) {
        // Wobbly windows: the storyboard is only a clock that keeps the window on its mesh (dwmx moves it).
        t->dwStartTime = 0;
        t->dwDurationTime = sb == SB_MOVE_START ? 20000 : c.wobblySettle + 400;   // dwmx finishes first
        switch (t->eTransformType) {
        case TATT_OPACITY: { auto o = (TA_TRANSFORM_OPACITY*)t; o->rOpacity = o->rInitialOpacity = 1; break; }
        case TATT_SCALE_2D: { auto d = (TA_TRANSFORM_2D*)t; d->rX = d->rY = d->rInitialX = d->rInitialY = 1; break; }
        case TATT_TRANSLATE_2D: { auto d = (TA_TRANSFORM_2D*)t; d->rX = d->rY = d->rInitialX = d->rInitialY = 0; break; }
        case TATT_CLIP: { auto k = (TA_TRANSFORM_CLIP*)t; k->rInitialLeft = k->rLeft; k->rInitialTop = k->rTop; k->rInitialRight = k->rRight; k->rInitialBottom = k->rBottom; break; }
        default: break;
        }
        if (c.log) LogTransform(sb, target, idx, t, L"out");
        return hr;
    }
    const AnimSpec* s = SpecFor(c, sb);
    if (s && s->mode == 1) {                       // none: everything lands instantly
        t->dwStartTime = 0;
        t->dwDurationTime = 0;
    } else if (s && s->mode == 2 && (sb == SB_OPEN || sb == SB_CLOSE)) {
        CustomTransform(c, sb, *s, idx, t, cb);
    } else if (s && s->mode == 3) {                // mesh: DWM's storyboard only runs the clock, the mesh moves
        t->dwStartTime = 0;
        t->dwDurationTime = Scaled(c, s->duration);
        bool toStart = sb != SB_RESTORE;           // minimize and close stay at their start values, restore at its end values
        switch (t->eTransformType) {
        case TATT_OPACITY: { auto o = (TA_TRANSFORM_OPACITY*)t; if (toStart) o->rOpacity = o->rInitialOpacity; else o->rInitialOpacity = o->rOpacity; break; }
        case TATT_CLIP: { auto k = (TA_TRANSFORM_CLIP*)t;
            if (toStart) { k->rLeft = k->rInitialLeft; k->rTop = k->rInitialTop; k->rRight = k->rInitialRight; k->rBottom = k->rInitialBottom; }
            else { k->rInitialLeft = k->rLeft; k->rInitialTop = k->rTop; k->rInitialRight = k->rRight; k->rInitialBottom = k->rBottom; }
            break; }
        default: { auto d = (TA_TRANSFORM_2D*)t; if (toStart) { d->rX = d->rInitialX; d->rY = d->rInitialY; } else { d->rInitialX = d->rX; d->rInitialY = d->rY; } break; }
        }
    } else if (s && s->mode == 2) {                // minimize/restore: our timing on DWM's path
        // The timing id must stay DWM's (this path indexes a table with it); its curve is swapped in Hk_GetTiming.
        t->dwStartTime = 0;
        t->dwDurationTime = Scaled(c, s->duration);
        if (t->eTransformType != TATT_OPACITY) InterlockedExchange(sb == SB_MINIMIZE ? &g_tfMinimize : &g_tfRestore, (LONG)t->dwTimingFunctionId);
    } else if (c.durationScale != 1.f) {
        t->dwStartTime = Scaled(c, t->dwStartTime);
        t->dwDurationTime = Scaled(c, t->dwDurationTime);
    }
    if (c.log && (s && s->mode) | (c.durationScale != 1.f)) LogTransform(sb, target, idx, t, L"out");
    return hr;
}

// uDWM replaces any bezier whose two control points lie on the same side of the diagonal with a fixed ease-in or
// ease-out. The curves we hand out are put back exactly as they are. Both calls happen back to back on DWM's UI thread.
thread_local const void* t_ours;      // the buffer Hk_GetTiming filled last
struct InterpolationParameters { int type, pad; double x0, y0, x1, y1; };   // type 5 = this bezier
using Convert_t = InterpolationParameters*(__fastcall*)(void* t3d, InterpolationParameters* out, const TA_TIMINGFUNCTION* f);
Convert_t o_Convert;
InterpolationParameters* __fastcall Hk_Convert(void* t3d, InterpolationParameters* out, const TA_TIMINGFUNCTION* f) {
    InterpolationParameters* r = o_Convert(t3d, out, f);
    if (g_on && f && f == t_ours) {
        auto b = (const TA_CUBIC_BEZIER*)f;
        *out = { 5, 0, b->rX0, b->rY0, b->rX1, b->rY1 };
    }
    t_ours = nullptr;
    return r;
}

HRESULT WINAPI Hk_GetTiming(HTHEME th, int id, TA_TIMINGFUNCTION* f, DWORD cb, DWORD* cbOut) {
    int mapped = id == g_tfMinimize ? TF_BASE + SB_MINIMIZE * 2 : id == g_tfRestore ? TF_BASE + SB_RESTORE * 2 : id;
    if (mapped != id) {
        AnimConfig c = Cfg();
        if (SpecFor(c, mapped == TF_BASE + SB_MINIMIZE * 2 ? SB_MINIMIZE : SB_RESTORE)->mode != 2) mapped = id;
    }
    if (g_on && mapped >= TF_BASE && mapped < TF_BASE + 512) {
        if (!f || cb < sizeof(TA_CUBIC_BEZIER)) {      // uDWM asks for the size first; any other answer = linear motion
            if (cbOut) *cbOut = sizeof(TA_CUBIC_BEZIER);
            return HRESULT_FROM_WIN32(ERROR_MORE_DATA);
        }
        AnimConfig c = Cfg();
        int sb = (mapped - TF_BASE) / 2;
        bool fadeCurve = (mapped - TF_BASE) & 1;
        const AnimSpec* s = SpecFor(c, sb);
        auto b = (TA_CUBIC_BEZIER*)f;
        b->header.eTimingFunctionType = TTFT_CUBIC_BEZIER;
        t_ours = f;
        if (fadeCurve || !s) { b->rX0 = 0.2f; b->rY0 = 0; b->rX1 = 0.4f; b->rY1 = 1; }   // gentle ease-out for opacity
        else { b->rX0 = s->curve[0]; b->rY0 = s->curve[1]; b->rX1 = s->curve[2]; b->rY1 = s->curve[3]; }
        if (cbOut) *cbOut = sizeof(TA_CUBIC_BEZIER);
        return S_OK;
    }
    t_ours = nullptr;
    HRESULT hr = o_GetTiming(th, id, f, cb, cbOut);
    if (!g_on || FAILED(hr) || !f) return hr;
    AnimConfig c = Cfg();
    if (c.log && f->eTimingFunctionType == TTFT_CUBIC_BEZIER) {
        auto b = (const TA_CUBIC_BEZIER*)f;
        Log(L"anim timing id=%d bezier(%.2f,%.2f,%.2f,%.2f)", id, b->rX0, b->rY0, b->rX1, b->rY1);
    }
    return hr;
}

// Finds the IAT slot of `func` imported by `mod` (by name, any dll that resolves to it).
void** FindImport(HMODULE mod, const char* func) {
    auto base = (BYTE*)mod;
    auto nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return nullptr;
    for (auto d = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); d->Name; d++) {
        auto names = (IMAGE_THUNK_DATA*)(base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
        auto slots = (IMAGE_THUNK_DATA*)(base + d->FirstThunk);
        for (; names->u1.AddressOfData; names++, slots++) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            auto byName = (IMAGE_IMPORT_BY_NAME*)(base + names->u1.AddressOfData);
            if (strcmp((const char*)byName->Name, func) == 0) return (void**)&slots->u1.Function;
        }
    }
    // Delay-load imports.
    auto& dd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
    if (!dd.VirtualAddress) return nullptr;
    for (auto d = (IMAGE_DELAYLOAD_DESCRIPTOR*)(base + dd.VirtualAddress); d->DllNameRVA; d++) {
        auto names = (IMAGE_THUNK_DATA*)(base + d->ImportNameTableRVA);
        auto slots = (IMAGE_THUNK_DATA*)(base + d->ImportAddressTableRVA);
        for (; names->u1.AddressOfData; names++, slots++) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            auto byName = (IMAGE_IMPORT_BY_NAME*)(base + names->u1.AddressOfData);
            if (strcmp((const char*)byName->Name, func) == 0) return (void**)&slots->u1.Function;
        }
    }
    return nullptr;
}

bool Patch(void** slot, void* value) {
    DWORD old;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return false;
    InterlockedExchangePointer(slot, value);
    VirtualProtect(slot, sizeof(void*), old, &old);
    return true;
}

// A delay-load slot may still point at the loader stub; resolve the real export first.
void* RealExport(const char* name) {
    HMODULE ux = LoadLibraryW(L"uxtheme.dll");
    return ux ? (void*)GetProcAddress(ux, name) : nullptr;
}

} // namespace

bool AnimStart(HMODULE udwm, void* convertTiming, AnimHook hook) {
    g_slotProp = FindImport(udwm, "GetThemeAnimationProperty");
    g_slotTransform = FindImport(udwm, "GetThemeAnimationTransform");
    g_slotTiming = FindImport(udwm, "GetThemeTimingFunction");
    if (!g_slotProp || !g_slotTransform || !g_slotTiming) { Log(L"anim: uxtheme imports of udwm.dll not found"); return false; }
    o_GetProp = (GetProp_t)RealExport("GetThemeAnimationProperty");
    o_GetTransform = (GetTransform_t)RealExport("GetThemeAnimationTransform");
    o_GetTiming = (GetTiming_t)RealExport("GetThemeTimingFunction");
    if (!o_GetProp || !o_GetTransform || !o_GetTiming) { Log(L"anim: uxtheme exports missing"); return false; }
    Log(L"anim: slots %p %p %p currently -> %p %p %p", g_slotProp, g_slotTransform, g_slotTiming, *g_slotProp, *g_slotTransform, *g_slotTiming);
    if (!convertTiming || !hook(convertTiming, (void*)Hk_Convert, (void**)&o_Convert, L"ConvertTimingFunction")) Log(L"anim: DWM will simplify some curves");
    g_on = true;
    return Patch(g_slotProp, (void*)Hk_GetProp) && Patch(g_slotTransform, (void*)Hk_GetTransform) && Patch(g_slotTiming, (void*)Hk_GetTiming);
}

void AnimStop() {
    g_on = false;
    if (g_slotProp) Patch(g_slotProp, (void*)o_GetProp);
    if (g_slotTransform) Patch(g_slotTransform, (void*)o_GetTransform);
    if (g_slotTiming) Patch(g_slotTiming, (void*)o_GetTiming);
}

// [animations]
//   speed = 1                         multiplies every duration (stock or custom)
//   open = stock | none | custom      (also close, minimize, restore)
//   open_scale = 0.9  open_opacity = 0  open_duration = 320  open_fade = 160
//   open_curve = 0.16, 1, 0.3, 1      cubic bezier
// minimize/restore take _duration and _curve, and can be drawn by dwmx: genie | shrink | swirl | wave | squash | fall,
// with _amount = 0..2 (strength). genie_duration is the default _duration of those.
//   close = portal                    the window falls into a portal (close_duration, close_amount, close_curve)
//   portal_hold = 2000  portal_color = #4F8DFF
static void ReadSpec(const wchar_t* ini, const wchar_t* name, AnimSpec* s) {
    wchar_t key[64], buf[128];
    auto get = [&](const wchar_t* suffix) { swprintf(key, 64, L"%s%s", name, suffix); GetPrivateProfileStringW(L"animations", key, L"", buf, 128, ini); return buf[0] != 0; };
    if (get(L"")) s->mode = _wcsnicmp(buf, L"none", 4) == 0 ? 1 : _wcsnicmp(buf, L"custom", 6) == 0 ? 2 : 0;
    // Mesh styles (minimize/restore): DWM's storyboard keeps running only as a clock of the same length.
    bool path = wcscmp(name, L"minimize") == 0 || wcscmp(name, L"restore") == 0, close = wcscmp(name, L"close") == 0;
    if (int st = (path || close) && get(L"") ? warp::StyleFromName(buf) : -1; st >= 0 && close == (st == warp::PORTAL)) {
        s->mode = 3; s->style = st;
        s->duration = close ? 700 : GetPrivateProfileIntW(L"animations", L"genie_duration", 520, ini);
        warp::DefaultCurve(st, name[0] == L'r', s->curve);
    }
    if (get(L"_amount")) { float a = (float)_wtof(buf); s->amount = a >= 0 && a <= 2 ? a : 1; }
    if (get(L"_scale")) s->scale = (float)_wtof(buf);
    if (get(L"_opacity")) s->opacity = (float)_wtof(buf);
    if (get(L"_duration")) s->duration = (DWORD)_wtoi(buf);
    if (get(L"_fade")) s->fade = (DWORD)_wtoi(buf);
    if (get(L"_curve")) swscanf_s(buf, L"%f , %f , %f , %f", &s->curve[0], &s->curve[1], &s->curve[2], &s->curve[3]);
}

AnimConfig AnimLoadConfig(const wchar_t* ini) {
    AnimConfig c;
    c.log = GetPrivateProfileIntW(L"engine", L"debug_anim", 0, ini) != 0;
    wchar_t sp[32];
    GetPrivateProfileStringW(L"animations", L"speed", L"1", sp, 32, ini);
    c.durationScale = (float)_wtof(sp);
    if (!(c.durationScale >= 0 && c.durationScale <= 10)) c.durationScale = 1;
    // dwmx defaults for "custom": a soft rise on open, a quick sink on close.
    c.open = { 0, 0, 1, 0.90f, 0, 340, 170, { 0.16f, 1, 0.3f, 1 } };
    c.close = { 0, 0, 1, 0.94f, 0, 190, 150, { 0.4f, 0, 0.7f, 0.2f } };
    c.minimize = { 0, 0, 1, 1, 1, 420, 0, { 0.5f, 0, 0.3f, 1 } };
    c.restore = { 0, 0, 1, 1, 1, 420, 0, { 0.25f, 0.8f, 0.3f, 1 } };
    ReadSpec(ini, L"open", &c.open);
    ReadSpec(ini, L"close", &c.close);
    ReadSpec(ini, L"minimize", &c.minimize);
    ReadSpec(ini, L"restore", &c.restore);
    wchar_t wb[16];
    GetPrivateProfileStringW(L"animations", L"wobbly", L"off", wb, 16, ini);
    c.wobbly = _wcsicmp(wb, L"on") == 0 || _wcsicmp(wb, L"1") == 0;
    c.wobblySettle = GetPrivateProfileIntW(L"animations", L"wobbly_settle", 2500, ini);
    return c;
}

void AnimSetConfig(const AnimConfig& c) {
    AcquireSRWLockExclusive(&g_lock);
    g_cfg = c;
    ReleaseSRWLockExclusive(&g_lock);
}
