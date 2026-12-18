// SPDX-License-Identifier: GPL-2.0-or-later
// dwmx-config.exe - settings window for dwmx. A separate program: it only edits %ProgramData%\dwmx\dwmx.ini, which the
// engine watches, so every change shows on real windows at once. Previews run the engine's own math (src/warp.h).
//   dwmx-config.exe [--ini file]
#include "ui.h"
#include "ini.h"
#include "../src/portal.h"
#include <windowsx.h>
#include <dwmapi.h>
#include <commdlg.h>
#include <shellapi.h>
#include <cstdio>

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dxguid.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "advapi32.lib")

static const float W = 960, H = 700, NAV = 208, PAD = 28;      // DIPs
static HWND g_hwnd;
static float g_dpi = 96;

// ---------------------------------------------------------------- settings
static Ini g_ini;
static std::string g_atStart;         // what "put it back" restores
static bool g_dirty, g_saveFailed, g_linkRestore = true;
static ULONGLONG g_dirtyAt;
static FILETIME g_stamp;
static bool g_portal, g_portalHost;   // the engine knows close = portal; the process that draws it is running
static bool g_engine, g_styles;       // engine running; it knows the mesh styles (refreshed once a second)
static const char A[] = "animations", B[] = "blur", G[] = "global";

static std::string Num(float v) {
    char b[32]; sprintf_s(b, "%.3f", v);
    std::string s = b;
    while (s.back() == '0') s.pop_back();
    if (s.back() == '.') s.pop_back();
    return s == "-0" ? "0" : s;
}
static float GetF(const char* s, const std::string& k, float def) {
    std::string v = g_ini.Get(s, k);
    float f = v.empty() ? def : (float)atof(v.c_str());
    return std::isfinite(f) ? f : def;
}
static bool Is(const std::string& v, const char* what) { return _stricmp(v.c_str(), what) == 0; }
static void Touch() { g_dirty = true; g_dirtyAt = GetTickCount64(); }
static void SetS(const char* s, const std::string& k, const std::string& v) { if (g_ini.Get(s, k, "\x01") != v) { g_ini.Set(s, k, v); Touch(); } }
static void SetF(const char* s, const std::string& k, float v) { SetS(s, k, Num(v)); }
static void Unset(const char* s, const std::string& k) { if (g_ini.Has(s, k)) { g_ini.Erase(s, k); Touch(); } }

static FILETIME Stamp() { WIN32_FILE_ATTRIBUTE_DATA d{}; GetFileAttributesExW(g_ini.path.c_str(), GetFileExInfoStandard, &d); return d.ftLastWriteTime; }
static void Save() { g_dirty = false; g_saveFailed = !g_ini.Save(); g_stamp = Stamp(); }

static std::wstring Ms(float v) { return std::to_wstring((int)(v + .5f)) + L" мс"; }
static std::wstring Pct(float v) { return std::to_wstring((int)roundf(v * 100)) + L"%"; }
static std::wstring Times(float v) { wchar_t b[16]; swprintf_s(b, L"×%.2f", v); return b; }
static std::wstring Whole(float v) { return std::to_wstring((int)roundf(v)); }
static std::wstring Px(float v) { return Whole(v) + L" px"; }
static std::wstring Tenth(float v) { wchar_t b[16]; swprintf_s(b, L"%.1f", v); return b; }
static std::wstring FinePct(float v) { return Tenth(v * 100) + L"%"; }

// ---------------------------------------------------------------- page: animations
struct Preset { const wchar_t* name; const char* mode; float scale, opacity; int duration, fade; const char* curve; };
static const std::vector<Preset> kOpen = {
    { L"Мягкое", "custom", .90f, 0, 340, 170, "0.16, 1, 0.3, 1" }, { L"Прыжок", "custom", .80f, 0, 420, 140, "0.34, 1.56, 0.64, 1" },
    { L"Издалека", "custom", 1.12f, 0, 320, 200, "0.16, 1, 0.3, 1" }, { L"Проявление", "custom", 1, 0, 220, 220, "0.2, 0, 0.4, 1" },
    { L"Резкое", "custom", .96f, 0, 150, 90, "0.2, 0, 0, 1" }, { L"Обычное", "stock" }, { L"Без анимации", "none" } };
static const std::vector<Preset> kClose = {
    { L"Портал", "portal", 1, 0, 700 },
       { L"Мягкое", "custom", .94f, 0, 190, 150, "0.4, 0, 0.7, 0.2" }, { L"Схлопывание", "custom", .60f, 0, 260, 180, "0.5, 0, 0.9, 0.4" },
    { L"Навстречу", "custom", 1.08f, 0, 220, 190, "0.3, 0, 0.7, 1" }, { L"Растворение", "custom", 1, 0, 200, 200, "0.2, 0, 0.4, 1" },
    { L"Резкое", "custom", .97f, 0, 110, 90, "0.4, 0, 0.7, 0.2" }, { L"Обычное", "stock" }, { L"Без анимации", "none" } };
static const std::vector<Preset> kMin = {
    { L"Джинн", "genie", 1, 0, 520 }, { L"Сжатие", "shrink", 1, 0, 320 }, { L"Вихрь", "swirl", 1, 0, 620 }, { L"Волна", "wave", 1, 0, 560 },
    { L"Телевизор", "squash", 1, 0, 460 }, { L"Падение", "fall", 1, 0, 480 }, { L"Обычное", "stock" }, { L"Без анимации", "none" } };
static const std::vector<Preset> kRes = {
    { L"Джинн", "genie", 1, 0, 520 }, { L"Сжатие", "shrink", 1, 0, 320 }, { L"Пружинка", "shrink", 1, 0, 460, 0, "0.34, 1.45, 0.64, 1" },
    { L"Вихрь", "swirl", 1, 0, 620 }, { L"Волна", "wave", 1, 0, 560 }, { L"Телевизор", "squash", 1, 0, 460 }, { L"Падение", "fall", 1, 0, 480 },
    { L"Обычное", "stock" }, { L"Без анимации", "none" } };
enum { OPEN, CLOSE, MINIMIZE, RESTORE };
static const char* const kAnim[] = { "open", "close", "minimize", "restore" };
static const std::vector<Preset>* const kPresets[] = { &kOpen, &kClose, &kMin, &kRes };
static int g_page, g_tab = MINIMIZE;
static ULONGLONG g_previewT0;

struct Anim { std::string mode; int style; float scale, opacity, duration, fade, amount, curve[4]; };

// Same defaults as AnimLoadConfig in src/animation.cpp.
static Anim ReadAnim(int t) {
    static const float def[4][7] = { { .9f, 340, 170, .16f, 1, .3f, 1 }, { .94f, 190, 150, .4f, 0, .7f, .2f }, { 1, 420, 0, .5f, 0, .3f, 1 }, { 1, 420, 0, .25f, .8f, .3f, 1 } };
    std::string n = kAnim[t];
    Anim a;
    a.mode = g_ini.Get(A, n, "stock");
    a.style = t == OPEN ? -1 : warp::StyleFromName(std::wstring(a.mode.begin(), a.mode.end()).c_str());
    if (a.style >= 0 && (t == CLOSE) != (a.style == warp::PORTAL)) a.style = -1;
    a.scale = GetF(A, n + "_scale", def[t][0]);
    a.duration = GetF(A, n + "_duration", t == CLOSE && a.style >= 0 ? 700 : a.style >= 0 ? GetF(A, "genie_duration", 520) : def[t][1]);
    a.fade = GetF(A, n + "_fade", def[t][2]);
    a.opacity = GetF(A, n + "_opacity", 0);
    a.amount = GetF(A, n + "_amount", 1);
    if (!(a.amount >= 0 && a.amount <= 2)) a.amount = 1;
    memcpy(a.curve, def[t] + 3, sizeof a.curve);
    if (a.style >= 0) warp::DefaultCurve(a.style, t == RESTORE, a.curve);
    sscanf_s(g_ini.Get(A, n + "_curve").c_str(), "%f , %f , %f , %f", &a.curve[0], &a.curve[1], &a.curve[2], &a.curve[3]);
    return a;
}
static void SetCurve(const std::string& n, const float c[4]) { SetS(A, n + "_curve", Num(c[0]) + ", " + Num(c[1]) + ", " + Num(c[2]) + ", " + Num(c[3])); }
static void ApplyPreset(int t, const Preset& p) {
    std::string n = kAnim[t];
    SetS(A, n, p.mode);
    if (!p.duration) return;
    SetF(A, n + "_duration", (float)p.duration);
    if (Is(p.mode, "custom")) { SetF(A, n + "_scale", p.scale); SetF(A, n + "_opacity", p.opacity); SetF(A, n + "_fade", (float)p.fade); }
    else Unset(A, n + "_amount");
    if (p.curve) SetS(A, n + "_curve", p.curve); else Unset(A, n + "_curve");
}
static bool Matches(int t, const Anim& a, const Preset& p) {
    if (!Is(a.mode, p.mode)) return false;
    if (t >= MINIMIZE) return t != RESTORE || a.style != warp::SHRINK || (a.curve[1] > 1 || a.curve[3] > 1) == (p.curve != nullptr);
    if (!p.duration || a.style >= 0) return true;
    float c[4] = {};
    sscanf_s(p.curve, "%f , %f , %f , %f", &c[0], &c[1], &c[2], &c[3]);
    for (int i = 0; i < 4; i++) if (fabsf(c[i] - a.curve[i]) > .006f) return false;
    return fabsf(a.scale - p.scale) < .006f && fabsf(a.duration - p.duration) < 1 && fabsf(a.fade - p.fade) < 1 && fabsf(a.opacity - p.opacity) < .006f;
}
static float Speed() { float s = GetF(A, "speed", 1); return s >= 0 && s <= 10 ? s : 1; }

static UINT PortalColor() { std::string v = g_ini.Get(A, "portal_color"); return v.size() >= 7 && v[0] == '#' ? strtoul(v.substr(1, 6).c_str(), nullptr, 16) : kPortalColor; }
static float PortalHold() { return std::clamp(GetF(A, "portal_hold", (float)kPortalHold), 0.f, 60000.f); }
// A sketch of src/portal.cpp. `ms` since the close began.
static void MockPortal(Point c, float radius, float ms, float pull, float hold) {
    float x = Clamp01(ms / (pull * .75f)) - 1, open = 1 + 2.1f * x * x * x + 1.1f * x * x, s = Clamp01((ms - pull - hold) / 420);
    open *= 1 - warp::Smooth((s - .12f) / .88f);
    float rad = radius * open, t = ms / 1000;
    if (rad < 1) return;
    UINT col = PortalColor(), hot = Mix(col, 0xFFFFFF, .72f);
    float fill = warp::Smooth((ms / pull - .3f) / .6f);
    auto disc = [&](float r, const std::vector<D2D1_GRADIENT_STOP>& st) {
        ID2D1GradientStopCollection* sc = nullptr; ID2D1RadialGradientBrush* b = nullptr;
        g_rt->CreateGradientStopCollection(st.data(), (UINT32)st.size(), &sc);
        if (sc) g_rt->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties(c, Point2F(), r, r), sc, &b);
        if (b) { g_rt->FillEllipse(D2D1::Ellipse(c, r, r), b); b->Release(); }
        if (sc) sc->Release();
    };
    disc(rad * 1.45f, { { .66f, ColorF(col, .45f) }, { 1, ColorF(col, 0) } });
    disc(rad, { { 0, ColorF(0x020308, fill) }, { .35f, ColorF(Mix(0x020308, col, .06f), Lerp(fill, 1, .25f)) }, { 1, ColorF(Mix(0x020308, col, .5f), .95f) } });
    for (int k = 0; k < 9; k++) {                              // spiral arms
        Point q{};
        for (int i = 0; i <= 14; i++) {
            float n = Lerp(1 - .04f * (k % 3), .25f, i / 14.f), a = k * .698f - 2.6f * logf(n + .06f) - t * 1.5f;
            Point e = Point2F(c.x + cosf(a) * rad * n, c.y + sinf(a) * rad * n);
            if (i) g_rt->DrawLine(q, e, Br(Mix(col, hot, .4f), .6f * n * n), rad * .035f * n + .4f);
            q = e;
        }
    }
    g_rt->DrawEllipse(D2D1::Ellipse(c, rad, rad), Br(hot), 2);
}

static void AnimPreview(const Rect& r, int t, const Anim& a) {
    Desktop(r);
    g_rt->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_ALIASED);
    float mx = (r.left + r.right) / 2;
    Rect win = RectF(mx - 130, r.top + 22, mx + 130, r.bottom - 48), btn = DeskButton(r);
    bool none = Is(a.mode, "none"), stock = a.style < 0 && !none && !Is(a.mode, "custom"), appears = t == OPEN || t == RESTORE;
    float dur = none ? 0 : stock ? (t == CLOSE ? 170.f : 250.f) : a.duration, fade = none ? 0 : stock ? 150 : a.fade;   // stock: about what Windows does
    dur *= Speed(); fade *= Speed();
    const float before = 550, after = 850, total = a.style == warp::PORTAL ? dur + PortalHold() + 420 : std::max(dur, t < MINIMIZE && !none ? fade : 0.f);
    float now = (float)(GetTickCount64() - g_previewT0);
    if (now > before + total + after) { g_previewT0 = GetTickCount64(); now = 0; }
    g_busy = true;
    float ms = now - before, x = dur > 0 ? Clamp01(ms / dur) : ms >= 0 ? 1.f : 0.f;
    float back = appears ? 1 - Clamp01((now - (before + total + after - 180)) / 180) : 1;   // quietly off before the next round
    if (ms < 0) { if (!appears) MockWindow(win, Same, Clamp01(now / 180)); }
    else if (a.style == warp::PORTAL) {
        Point c = Point2F((win.left + win.right) / 2, (win.top + win.bottom) / 2);
        warp::Shape shape(a.style, { win.left, win.top, win.right, win.bottom }, { c.x - 1, c.y - 1, c.x + 1, c.y + 1 }, warp::Bezier(a.curve, x), a.amount);
        MockWindow(win, [&](float px, float py) { Point q; shape.Map(px, py, &q.x, &q.y); return q; }, shape.Opacity());
        MockPortal(c, (win.bottom - win.top) * .42f, ms, std::max(dur, 1.f), PortalHold());
    }
    else if (t < MINIMIZE) {
        static const float st[4] = { .1f, .9f, .2f, 1 };
        float s0 = stock ? .9f : a.scale, o0 = stock ? 0 : a.opacity, e = warp::Bezier(stock ? st : a.curve, x), s = t == OPEN ? Lerp(s0, 1, e) : Lerp(1, s0, e);
        float f0 = t == OPEN ? 0 : std::max(0.f, dur - fade), f = fade > 0 ? Clamp01((ms - f0) / fade) : 1;
        float cx = (win.left + win.right) / 2, cy = (win.top + win.bottom) / 2, op = t == OPEN ? Lerp(o0, 1, f) : ms >= total ? 0 : Lerp(1, o0, f);
        MockWindow(win, [=](float px, float py) { return Point2F(cx + (px - cx) * s, cy + (py - cy) * s); }, op * back);
    } else {
        static const float st[2][4] = { { .5f, 0, .3f, 1 }, { .25f, .8f, .3f, 1 } };
        float e = warp::Bezier(stock ? st[t == RESTORE] : a.curve, x), p = t == MINIMIZE ? e : 1 - e;
        warp::Shape shape(a.style >= 0 ? a.style : warp::SHRINK, { win.left, win.top, win.right, win.bottom }, { btn.left, btn.top, btn.right, btn.bottom }, p, a.amount);
        float op = a.style >= 0 ? shape.Opacity() : none ? (p >= 1 ? 0.f : 1.f) : 1 - Clamp01(p);
        MockWindow(win, [&](float px, float py) { Point q; shape.Map(px, py, &q.x, &q.y); return q; }, op * back);
    }
    g_rt->PopAxisAlignedClip();
    if (Click(900, r)) g_previewT0 = GetTickCount64() - (ULONGLONG)before;
}

static void PageAnimations(float x, float r) {
    static const int order[] = { MINIMIZE, RESTORE, OPEN, CLOSE };
    int sel = 0; while (order[sel] != g_tab) sel++;
    int s = Segments(1000, RectF(x, 76, r, 116), { L"Сворачивание", L"Разворачивание", L"Открытие", L"Закрытие" }, sel);
    if (s != sel) { g_tab = order[s]; g_previewT0 = GetTickCount64(); }
    const int t = g_tab, id = 1200 + t * 20;
    Anim a = ReadAnim(t);
    AnimPreview(RectF(x, 130, r, 356), t, a);

    float cx = x, cy = 372;
    const auto& list = *kPresets[t];
    for (int i = 0; i < (int)list.size(); i++)
        if (Chip(1100 + t * 20 + i, &cx, &cy, x, r, list[i].name, Matches(t, a, list[i]))) {
            ApplyPreset(t, list[i]);
            if (t == MINIMIZE && g_linkRestore) ApplyPreset(RESTORE, list[i]);
            g_previewT0 = GetTickCount64() - 300;
            a = ReadAnim(t);
        }
    cy += 50;
    std::string n = kAnim[t];
    float right = r - 190, half = (right - x - 24) / 2;
    Rect a1 = RectF(x, cy, x + half, cy + 44), a2 = RectF(x + half + 24, cy, right, cy + 44), b1 = RectF(x, cy + 54, x + half, cy + 98), b2 = RectF(x + half + 24, cy + 54, right, cy + 98);
    if (a.style >= 0 || Is(a.mode, "custom")) {
        auto both = [&](const char* suffix, float v) {
            SetF(A, n + suffix, v);
            if (t == MINIMIZE && g_linkRestore && Is(g_ini.Get(A, "restore"), a.mode.c_str())) SetF(A, std::string("restore") + suffix, v);
        };
        float def = a.style == warp::PORTAL ? 700.f : t >= MINIMIZE ? 420.f : t == OPEN ? 340.f : 190.f;
        for (auto& p : list) if (p.duration && Matches(t, a, p)) def = (float)p.duration;
        if (Slider(id, a1, a.style == warp::PORTAL ? L"Засасывание" : L"Длительность", Ms, &a.duration, 60, 1500, 10, def)) both("_duration", a.duration);
        if (a.style >= 0 && a.style != warp::SHRINK) {
            if (Slider(id + 1, a2, a.style == warp::GENIE ? L"Плавность горлышка" : a.style == warp::PORTAL ? L"Закрученность" : L"Сила эффекта", Pct, &a.amount, 0, 2, .05f, 1)) both("_amount", a.amount);
        } else if (t < MINIMIZE) {
            bool o = t == OPEN;
            if (Slider(id + 2, a2, o ? L"Начальный размер" : L"Конечный размер", Pct, &a.scale, .3f, 1.5f, .01f, o ? .9f : .94f)) SetF(A, n + "_scale", a.scale);
            if (Slider(id + 3, b1, o ? L"Проявление" : L"Растворение", Ms, &a.fade, 0, 800, 10, o ? 170.f : 150.f)) SetF(A, n + "_fade", a.fade);
            if (Slider(id + 4, b2, o ? L"Начальная видимость" : L"Конечная видимость", Pct, &a.opacity, 0, 1, .05f, 0)) SetF(A, n + "_opacity", a.opacity);
        }
        if (a.style == warp::PORTAL) {
            float hold = PortalHold();
            if (Slider(id + 5, b1, L"Портал висит", [](float v) { wchar_t b[16]; swprintf_s(b, L"%.1f с", v / 1000); return std::wstring(b); }, &hold, 0, 10000, 100, (float)kPortalHold)) SetF(A, "portal_hold", hold);
            static const UINT sw[] = { kPortalColor, 0x9B5CFF, 0xFF4F9A, 0xFF7A2E, 0xFFC93C, 0x3DDC84, 0x2BD4E8, 0xE8ECF5 };
            UINT now = PortalColor();
            Text(L"Цвет", RectF(b2.left, b2.top, b2.right, b2.top + 18), g_body, T.text);
            float step = std::min(30.f, (b2.right - b2.left) / 8);
            for (int i = 0; i < 8; i++) {
                Point c = Point2F(b2.left + 12 + i * step, b2.top + 33);
                Rect q = RectF(c.x - step / 2, c.y - 14, c.x + step / 2, c.y + 14);
                if (Click(1420 + i, q)) { char b[16]; sprintf_s(b, "#%06X", sw[i]); SetS(A, "portal_color", b); }
                float on = Ease(1420 + i, now == sw[i] ? 1.f : 0.f), k = 10 + Hover(1420 + i, q) * 1.5f - on * 3;
                g_rt->FillEllipse(D2D1::Ellipse(c, k, k), Br(sw[i]));
                if (on > 0) g_rt->DrawEllipse(D2D1::Ellipse(c, 11, 11), Br(sw[i], on), 2);
            }
        }
        Text(L"Кривая движения", RectF(r - 166, cy, r, cy + 18), g_body, T.text);
        if (CurveEditor(id + 10, RectF(r - 166, cy + 24, r, cy + 150), a.curve)) SetCurve(n, a.curve);
    } else Text(Is(a.mode, "none") ? L"Окно появляется и исчезает сразу, без движения." : L"Играет стандартная анимация Windows, превью примерное. Меняется только общая длительность.", RectF(x, cy, r, cy + 24), g_body, T.dim);
    if (t == MINIMIZE && Toggle(1400, RectF(x, cy + 54, right, cy + 98), L"Разворачивать так же", L"Сворачивание и разворачивание меняются вместе", g_linkRestore)) {
        g_linkRestore = !g_linkRestore;
        if (g_linkRestore) {
            SetS(A, "restore", g_ini.Get(A, "minimize", "stock"));
            if (a.style >= 0) { SetF(A, "restore_duration", a.duration); SetF(A, "restore_amount", a.amount); Unset(A, "restore_curve"); }
        }
    }
    if (t == RESTORE && a.style >= 0) Text(L"Двойной клик по ползунку возвращает значение пресета", RectF(x, cy + 54, right, cy + 76), g_small, T.dim);
    float sp = Speed();
    if (Slider(1500, RectF(x, cy + 108, right, cy + 152), L"Длительность всех анимаций", Times, &sp, .25f, 4, .05f, 1)) SetF(A, "speed", sp);
}

// ---------------------------------------------------------------- page: jelly
static warp::Jelly g_jelly;
static Point g_jPos, g_jGrab;         // the little window; where it was grabbed
static float g_jRest;                 // seconds since it was let go
static bool g_jDrag, g_jInit;
static float g_jDemo;                 // >= 0: drags itself until touched
static void ResetJelly() { g_jelly = {}; g_jInit = g_jDrag = false; g_jDemo = 0; g_jRest = 10; }

static void JellyPreview(const Rect& d, bool on, const warp::JellyParams& p) {
    Desktop(d, false);
    const float ww = 240, wh = 138, mid = (d.left + d.right - ww) / 2;
    if (!g_jInit) { g_jInit = true; g_jPos = Point2F(mid, (d.top + d.bottom - wh) / 2); }
    Rect win = RectF(g_jPos.x, g_jPos.y, g_jPos.x + ww, g_jPos.y + wh);
    if (In(win) && !g_active) {
        g_hand = true;
        if (g_pressed) {
            g_active = 2001; g_jDrag = true; g_jDemo = -1; g_jGrab = Point2F(g_mouse.x - g_jPos.x, g_mouse.y - g_jPos.y);
            g_jelly.anchor = (int)(g_jGrab.y / wh * warp::WN + .5f) * warp::WV + (int)(g_jGrab.x / ww * warp::WN + .5f);
        }
    }
    Point to = g_jPos;
    if (g_jDrag && g_active == 2001 && g_down) to = Point2F(g_mouse.x - g_jGrab.x, g_mouse.y - g_jGrab.y);
    else if (g_jDrag) { g_jDrag = false; g_jelly.anchor = -1; g_jRest = 0; }
    else if (g_jDemo >= 0 && on) {
        g_jDemo += g_dt;
        float c = fmodf(g_jDemo, 3.6f);
        if (c < 1.1f) { to.x = mid + sinf(c / 1.1f * 6.2832f) * 110; g_jelly.anchor = 2; g_jRest = 0; } else g_jelly.anchor = -1;
        g_busy = true;
    }
    to.x = std::clamp(to.x, d.left + 6, d.right - ww - 6); to.y = std::clamp(to.y, d.top + 6, d.bottom - wh - 6);
    float dx = to.x - g_jPos.x, dy = to.y - g_jPos.y;
    g_jPos = to;
    if (!on) g_jelly = {};
    else if (g_dt > 0) {
        warp::StepJelly(g_jelly, dx, dy, g_dt, p);
        if (g_jelly.anchor >= 0) g_busy = true;
        else { g_jRest += g_dt; if (!warp::CalmJelly(g_jelly, g_dt, g_jRest)) g_busy = true; }
    }
    win = RectF(g_jPos.x, g_jPos.y, g_jPos.x + ww, g_jPos.y + wh);
    g_rt->PushAxisAlignedClip(d, D2D1_ANTIALIAS_MODE_ALIASED);
    MockWindow(win, [&](float px, float py) {
        float u = Clamp01((px - win.left) / ww), v = Clamp01((py - win.top) / wh);
        return Point2F(px + warp::SampleField(g_jelly.dx, u, v), py + warp::SampleField(g_jelly.dy, u, v));
    }, 1);
    g_rt->PopAxisAlignedClip();
    Text(L"Потаскай окошко мышкой", RectF(d.left, d.bottom - 28, d.right, d.bottom - 8), g_small, T.dark ? 0xC9CEDA : 0x4A5060, CENTER);
}

static void PageJelly(float x, float r) {
    std::string w = g_ini.Get(A, "wobbly", "off");
    bool on = Is(w, "on") || w == "1";
    if (Toggle(2000, RectF(x, 76, r, 120), L"Желейные окна", L"Окно гнётся, пока его таскаешь", on)) { on = !on; SetS(A, "wobbly", on ? "on" : "off"); g_jDemo = 0; }
    const warp::JellyParams def;
    warp::JellyParams p{ GetF(A, "wobbly_stiffness", def.stiffness), GetF(A, "wobbly_restore", def.restore), GetF(A, "wobbly_damping", def.damping) };
    JellyPreview(RectF(x, 134, r, 420), on, p);

    static const struct { const wchar_t* name; warp::JellyParams p; } list[] = {
        { L"Стандарт", {} }, { L"Кисель", { 120, 14, 4.5f } }, { L"Пружинистое", { 420, 60, 5 } }, { L"Плотное", { 600, 110, 18 } }, { L"Дикое", { 160, 22, 2 } } };
    auto put = [&] { SetF(A, "wobbly_stiffness", p.stiffness); SetF(A, "wobbly_restore", p.restore); SetF(A, "wobbly_damping", p.damping); };
    float cx = x, cy = 438;
    for (int i = 0; i < 5; i++) {
        auto& q = list[i].p;
        bool sel = fabsf(q.stiffness - p.stiffness) < .5f && fabsf(q.restore - p.restore) < .5f && fabsf(q.damping - p.damping) < .05f;
        if (Chip(2100 + i, &cx, &cy, x, r, list[i].name, sel)) { p = q; put(); g_jDemo = 0; }
    }
    float w3 = (r - x - 48) / 3;
    bool c = Slider(2200, RectF(x, 496, x + w3, 540), L"Жёсткость пружин", Whole, &p.stiffness, 40, 900, 10, def.stiffness);
    c |= Slider(2201, RectF(x + w3 + 24, 496, x + 2 * w3 + 24, 540), L"Тяга к форме", Whole, &p.restore, 5, 200, 1, def.restore);
    c |= Slider(2202, RectF(x + 2 * w3 + 48, 496, r, 540), L"Затухание", Tenth, &p.damping, 1, 30, .5f, def.damping);
    if (c) put();

    int j = (int)GetF(B, "jelly", 1), sel = j == 1 ? 0 : j == 2 ? 1 : 2;
    Text(L"Блюр внутри желе", RectF(x, 564, r, 584), g_bold, T.text);
    int s = Segments(2300, RectF(x, 592, x + 400, 630), { L"Живой", L"Снимок", L"Выключен" }, sel);
    if (s != sel) SetS(B, "jelly", s == 0 ? "1" : s == 1 ? "2" : "0");
    Text(sel == 2 ? L"Отключится после перезапуска dwmx" : sel == 1 ? L"Фон под стеклом застывает, пока тащишь" : L"Фон под стеклом обновляется на ходу", RectF(x + 416, 592, r, 630), g_small, T.dim);
}

// ---------------------------------------------------------------- page: blur and glass
static void Scenery(ID2D1RenderTarget* rt, float w, float h) {
    ID2D1SolidColorBrush* b = nullptr;
    if (FAILED(rt->CreateSolidColorBrush(ColorF(T.desk1), &b))) return;
    rt->FillRectangle(RectF(0, 0, w, h), b);
    static const UINT c[] = { 0xFF8A65, 0x4DB6AC, 0x7986CB, 0xFFD54F, 0xF06292, 0x64B5F6, 0x81C784 };
    for (int i = 0; i < 14; i++) {
        b->SetColor(ColorF(c[i % 7]));
        float k = 16.f + i * 37 % 26;
        rt->FillEllipse(D2D1::Ellipse(Point2F(w * (.04f + i * .072f), h * (.5f + .36f * sinf(i * 2.1f))), k, k), b);
    }
    b->SetColor(ColorF(0xFFFFFF, .9f));
    for (int i = 0; i < 5; i++) rt->FillRectangle(RectF(0, h * (.12f + i * .19f), w, h * (.12f + i * .19f) + 3), b);
    b->Release();
}
static void GlassPreview(const Rect& d, float sigma, bool glass, float sat, float lum) {
    ID2D1BitmapRenderTarget* brt = nullptr; ID2D1Bitmap* bmp = nullptr;
    float w = d.right - d.left, h = d.bottom - d.top, rad = 10;
    if (FAILED(g_rt->CreateCompatibleRenderTarget(D2D1::SizeF(w, h), &brt))) return;
    brt->BeginDraw(); Scenery(brt, w, h); brt->EndDraw(); brt->GetBitmap(&bmp);
    ID2D1BitmapBrush* bb = nullptr;
    if (bmp) g_rt->CreateBitmapBrush(bmp, D2D1::BitmapBrushProperties(), D2D1::BrushProperties(1, D2D1::Matrix3x2F::Translation(d.left, d.top)), &bb);
    if (bb) { g_rt->FillRoundedRectangle(D2D1::RoundedRect(d, 16, 16), bb); bb->Release(); }
    Rect win = RectF(d.left + w * .22f, d.top + h * .15f, d.right - w * .22f, d.bottom - h * .15f);
    MockWindow(win, Same, 1, rad, false);
    ID2D1RoundedRectangleGeometry* geo = nullptr; ID2D1Layer* layer = nullptr; ID2D1DeviceContext* dc = nullptr; ID2D1Effect *bl = nullptr, *st = nullptr;
    g_d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(win, rad, rad), &geo);
    g_rt->CreateLayer(&layer);
    g_rt->QueryInterface(&dc);
    if (dc) { dc->CreateEffect(CLSID_D2D1GaussianBlur, &bl); dc->CreateEffect(CLSID_D2D1Saturation, &st); }
    if (bmp && geo && layer && bl && st) {
        g_rt->PushLayer(D2D1::LayerParameters(win, geo), layer);
        bl->SetInput(0, bmp);
        bl->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, std::min(sigma, 80.f));
        bl->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
        st->SetInputEffect(0, bl);
        st->SetValue(D2D1_SATURATION_PROP_SATURATION, glass ? std::min(sat, 2.f) : 1.f);
        dc->DrawImage(st, Point2F(d.left, d.top));
        if (glass) {                                           // lift and default tint, as in src/material.cpp
            g_rt->FillRectangle(win, Br(T.dark ? 0x0F0F0F : 0xF7F7F7, Clamp01(lum)));
            g_rt->FillRectangle(win, Br(T.dark ? 0x161A22 : 0xF4F6FA, T.dark ? .165f : .25f));
        }
        g_rt->PopLayer();
        Stroke(win, rad, 0xFFFFFF, .25f);
    }
    for (IUnknown* u : { (IUnknown*)st, (IUnknown*)bl, (IUnknown*)dc, (IUnknown*)layer, (IUnknown*)geo, (IUnknown*)bmp, (IUnknown*)brt }) if (u) u->Release();
}
static void PageBlur(float x, float r) {
    std::string kv = g_ini.Get(B, "kawase", "on");
    bool k = !Is(kv, "off") && kv != "0", gl = Is(g_ini.Get(G, "backdrop", "stock"), "glass");
    float st = GetF(B, "strength", 1), blur = GetF(G, "glass_blur", 108), sat = GetF(G, "glass_saturation", 1.7f), lum = GetF(G, "glass_luminosity", .1f), grain = GetF(G, "glass_grain", .025f);
    GlassPreview(RectF(x, 76, r, 316), (gl ? blur / 3 : 30) * (k ? st : 1) * .55f, gl, sat, lum);
    if (Toggle(3000, RectF(x, 332, r, 376), L"Dual Kawase", L"Свой блюр вместо размытия Windows в акриле, мике и терминале", k)) SetS(B, "kawase", k ? "off" : "on");
    if (Slider(3001, RectF(x, 388, r, 432), L"Сила блюра", Times, &st, .1f, 3, .05f, 1)) SetF(B, "strength", st);
    if (Toggle(3002, RectF(x, 450, r, 494), L"Стекло dwmx", L"Заменяет мику и акрил своим материалом во всех программах", gl)) SetS(G, "backdrop", gl ? "stock" : "glass");
    if (!gl) return;
    float half = (r - x - 24) / 2, x2 = x + half + 24;
    if (Slider(3003, RectF(x, 508, x + half, 552), L"Размытие", Px, &blur, 6, 240, 2, 108)) SetF(G, "glass_blur", blur);
    if (Slider(3004, RectF(x2, 508, r, 552), L"Насыщенность", Pct, &sat, 0, 3, .05f, 1.7f)) SetF(G, "glass_saturation", sat);
    if (Slider(3005, RectF(x, 564, x + half, 608), L"Сглаживание яркости", Pct, &lum, 0, 1, .01f, .1f)) SetF(G, "glass_luminosity", lum);
    if (Slider(3006, RectF(x2, 564, r, 608), L"Зернистость", FinePct, &grain, 0, .15f, .005f, .025f)) SetF(G, "glass_grain", grain);
}

// ---------------------------------------------------------------- page: corners, border, shadow
static void PageWindows(float x, float r) {
    bool own = g_ini.Has(G, "corner_radius");
    float rad = GetF(G, "corner_radius", 8), ss = GetF(G, "shadow_size", 1), so = GetF(G, "shadow_opacity", 1);
    std::string col = g_ini.Get(G, "border_color");
    bool custom = col.size() >= 7 && col[0] == '#', noBorder = Is(col, "none");
    UINT c = custom ? strtoul(col.substr(1, 6).c_str(), nullptr, 16) : 0x808590;

    Rect d = RectF(x, 76, r, 300), win = RectF((x + r) / 2 - 150, d.top + 34, (x + r) / 2 + 150, d.bottom - 40);
    Desktop(d, false);
    g_rt->PushAxisAlignedClip(d, D2D1_ANTIALIAS_MODE_ALIASED);
    for (int i = 10; i >= 1; i--) { float g = i * 2.6f * ss; Fill(RectF(win.left - g, win.top - g + 8 * ss, win.right + g, win.bottom + g + 8 * ss), rad + g, 0, std::min(1.f, .035f * so)); }
    MockWindow(win, Same, 1, rad, true, false);
    if (!noBorder) Stroke(win, rad, c, custom ? 1.f : .5f, custom ? 1.6f : 1.f);
    g_rt->PopAxisAlignedClip();

    if (Toggle(4000, RectF(x, 316, r, 360), L"Свои скругления", own ? L"Одинаковые у всех окон" : L"Сейчас как в Windows", own)) { if (own) Unset(G, "corner_radius"); else SetF(G, "corner_radius", 12); }
    if (own && Slider(4001, RectF(x, 370, r, 414), L"Радиус углов", Px, &rad, 0, 40, 1, 8)) SetF(G, "corner_radius", rad);

    Text(L"Рамка активного окна", RectF(x, 432, r, 452), g_bold, T.text);
    float cx = x, cy = 460;
    if (Chip(4100, &cx, &cy, x, r, L"Как в Windows", col.empty())) Unset(G, "border_color");
    if (Chip(4101, &cx, &cy, x, r, L"Без рамки", noBorder)) SetS(G, "border_color", "none");
    static const UINT sw[] = { 0x5B8CFF, 0x9B6BFF, 0xFF6FA5, 0xFF8A50, 0xFFD166, 0x4CD6A0, 0x35C9E8, 0xFFFFFF };
    auto hex = [](UINT v) { char b[16]; sprintf_s(b, "#%06X", v); return std::string(b); };
    bool known = false;
    for (int i = 0; i < 8; i++, cx += 38) {
        Rect q = RectF(cx, cy, cx + 34, cy + 34);
        bool sel = custom && c == sw[i]; known |= sel;
        if (Click(4110 + i, q)) SetS(G, "border_color", hex(sw[i]));
        float s = Ease(4110 + i, sel ? 1.f : 0.f), k = 13 + Hover(4110 + i, q) * 2 - s * 4;
        g_rt->FillEllipse(D2D1::Ellipse(Point2F(cx + 17, cy + 17), k, k), Br(sw[i]));
        if (s > 0) g_rt->DrawEllipse(D2D1::Ellipse(Point2F(cx + 17, cy + 17), 15, 15), Br(sw[i] == 0xFFFFFF && !T.dark ? T.dim : sw[i], s), 2);
    }
    if (Chip(4120, &cx, &cy, x, r, L"Другой…", custom && !known)) PostMessageW(g_hwnd, WM_APP, c, 0);   // not from inside a frame
    float half = (r - x - 24) / 2;
    cy += 54;
    if (Slider(4200, RectF(x, cy, x + half, cy + 44), L"Размер тени", Times, &ss, 0, 3, .05f, 1)) SetF(G, "shadow_size", ss);
    if (Slider(4201, RectF(x + half + 24, cy, r, cy + 44), L"Плотность тени", Times, &so, 0, 3, .05f, 1)) SetF(G, "shadow_opacity", so);
    Text(L"Для отдельной программы: секция [app:имя.exe] в dwmx.ini с этими же ключами", RectF(x, cy + 58, r, cy + 78), g_small, T.dim);
}
static void PickColor(UINT c) {
    static COLORREF recent[16];
    CHOOSECOLORW cc{ sizeof cc }; cc.hwndOwner = g_hwnd; cc.lpCustColors = recent; cc.Flags = CC_FULLOPEN | CC_RGBINIT;
    cc.rgbResult = RGB(c >> 16 & 255, c >> 8 & 255, c & 255);
    if (!ChooseColorW(&cc)) return;
    char b[16]; sprintf_s(b, "#%02X%02X%02X", GetRValue(cc.rgbResult), GetGValue(cc.rgbResult), GetBValue(cc.rgbResult));
    SetS(G, "border_color", b);
}

// ---------------------------------------------------------------- try it on real windows
enum { TICK = 1, TRY_MINIMIZE, TRY_OPEN, TRY_RESTORE };
static HWND g_demo;
static LRESULT CALLBACK DemoProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_TIMER: DestroyWindow(h); return 0;
    case WM_DESTROY: g_demo = nullptr; return 0;
    case WM_ERASEBKGND: {
        RECT r; GetClientRect(h, &r);
        HBRUSH b = CreateSolidBrush(RGB(g_accent >> 16 & 255, g_accent >> 8 & 255, g_accent & 255)); FillRect((HDC)w, &r, b); DeleteObject(b);
        return 1;
    }
    }
    return DefWindowProcW(h, m, w, l);
}
static void TryIt() {
    if (g_dirty) Save();
    SetTimer(g_hwnd, g_tab >= MINIMIZE ? TRY_MINIMIZE : TRY_OPEN, 250, nullptr);   // the engine needs a moment to read the file
}
static void OnTimer(UINT_PTR w) {
    if (w != TICK) KillTimer(g_hwnd, w);
    switch (w) {
    case TICK: {
        bool on = false;
        if (HANDLE s = OpenFileMappingW(FILE_MAP_READ, FALSE, L"Local\\dwmx-state-v1")) {
            if (auto v = (const LONG*)MapViewOfFile(s, FILE_MAP_READ, 0, 0, 16)) { on = v[2] != 0; UnmapViewOfFile(v); }
            CloseHandle(s);
        }
        HANDLE e = OpenEventW(SYNCHRONIZE, FALSE, L"Local\\dwmx-mesh-styles-v1");
        if (e) CloseHandle(e);
        HANDLE ps = OpenFileMappingW(FILE_MAP_READ, FALSE, DWMX_PORTAL_SECTION), ph = OpenMutexW(SYNCHRONIZE, FALSE, DWMX_PORTAL_HOST);
        if (ps) CloseHandle(ps);
        if (ph) CloseHandle(ph);
        if ((ps != nullptr) != g_portal || (ph != nullptr) != g_portalHost) { g_portal = ps != nullptr; g_portalHost = ph != nullptr; g_busy = true; }
        if (on != g_engine || (e != nullptr) != g_styles) { g_engine = on; g_styles = e != nullptr; g_busy = true; }
        FILETIME t = Stamp();
        if (!g_dirty && !g_saveFailed && t.dwHighDateTime && CompareFileTime(&t, &g_stamp) != 0) { g_stamp = t; g_ini.Load(); g_busy = true; }   // edited elsewhere
        break;
    }
    case TRY_MINIMIZE: ShowWindow(g_hwnd, SW_MINIMIZE); SetTimer(g_hwnd, TRY_RESTORE, (UINT)(ReadAnim(MINIMIZE).duration * Speed()) + 500, nullptr); break;
    case TRY_RESTORE: ShowWindow(g_hwnd, SW_RESTORE); break;
    case TRY_OPEN: {
        if (g_demo) break;
        RECT r; GetWindowRect(g_hwnd, &r);
        int cw = (int)(420 * g_dpi / 96), ch = (int)(280 * g_dpi / 96);
        g_demo = CreateWindowExW(WS_EX_NOACTIVATE, L"dwmxconfigdemo", L"dwmx", WS_OVERLAPPEDWINDOW, (r.left + r.right - cw) / 2, (r.top + r.bottom - ch) / 2, cw, ch, g_hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (g_demo) { ShowWindow(g_demo, SW_SHOWNOACTIVATE); SetTimer(g_demo, 1, (UINT)(ReadAnim(OPEN).duration * Speed()) + 700, nullptr); }
        break;
    }
    }
}

// ---------------------------------------------------------------- frame
static void Nav() {
    g_rt->FillRectangle(RectF(0, 0, NAV, H), Br(T.nav));
    Text(L"dwmx", RectF(24, 22, NAV, 58), g_h1, T.text);
    static const wchar_t* const names[] = { L"Анимации", L"Желе", L"Блюр и стекло", L"Окна" };
    static const wchar_t* const icons[] = { L"\xE768", L"\xE7C2", L"\xEB42", L"\xE737" };
    static IDWriteTextFormat* icon;
    if (!icon) g_dw->CreateTextFormat(L"Segoe Fluent Icons", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 16, L"", &icon);
    float p = Ease(50, (float)g_page);
    Fill(RectF(12, 76 + p * 46, NAV - 12, 116 + p * 46), 12, g_accent);
    for (int i = 0; i < 4; i++) {
        Rect r = RectF(12, 76 + i * 46.f, NAV - 12, 116 + i * 46.f);
        if (Click(60 + i, r) && g_page != i) { g_page = i; g_previewT0 = GetTickCount64(); ResetJelly(); }
        UINT c = Mix(Mix(T.dim, T.text, Hover(60 + i, r)), g_onAccent, Clamp01(1 - fabsf(p - i)));
        if (icon) Text(icons[i], RectF(r.left + 10, r.top, r.left + 36, r.bottom), icon, c, CENTER);
        Text(names[i], RectF(r.left + 44, r.top, r.right, r.bottom), g_body, c);
    }
    g_rt->FillEllipse(D2D1::Ellipse(Point2F(30, H - 32), 4, 4), Br(g_engine ? 0x43C982 : 0xE06C75));
    Text(g_engine ? L"dwmx работает" : L"dwmx не запущен", RectF(42, H - 44, NAV, H - 20), g_small, T.dim);
}
static void Draw() {
    g_rt->Clear(ColorF(T.bg));
    Nav();
    const float x = NAV + PAD, r = W - PAD;
    static const wchar_t* const titles[] = { L"Анимации окон", L"Желе", L"Блюр и стекло", L"Окна" };
    Text(titles[g_page], RectF(x, 22, r - 340, 58), g_h1, T.text);
    float bx = r;
    if (g_ini.Text() != g_atStart) { if (Button(80, RectF(bx - 156, 26, bx, 58), L"Вернуть как было")) { g_ini.Parse(g_atStart); Touch(); } bx -= 166; }
    if (g_page == 0 && Button(81, RectF(bx - 166, 26, bx, 58), g_tab >= MINIMIZE ? L"Показать на окне" : L"Открыть и закрыть", true, g_engine)) TryIt();
    switch (g_page) {
    case 0: PageAnimations(x, r); break;
    case 1: PageJelly(x, r); break;
    case 2: PageBlur(x, r); break;
    case 3: PageWindows(x, r); break;
    }
    std::wstring warn;
    if (g_saveFailed) warn = L"Не получилось сохранить dwmx.ini, ошибка " + std::to_wstring(g_ini.error);
    else if (g_engine && !g_styles && g_page == 0 && (ReadAnim(MINIMIZE).style > 0 || ReadAnim(RESTORE).style > 0)) warn = L"Для этого стиля нужна новая версия dwmx. Пока играет обычная анимация.";
    else if (g_engine && g_page == 0 && g_tab == CLOSE && ReadAnim(CLOSE).style == warp::PORTAL && (!g_portal || (!g_portalHost && GetTickCount64() - g_dirtyAt > 6000)))
        warn = L"Для портала нужна новая версия dwmx: запусти свежий dwmx-setup.exe.";
    if (warn.empty()) return;
    Rect b = RectF(x, H - 42, r, H - 8);
    Fill(b, 10, 0xE0A030, .18f);
    Text(warn, RectF(b.left + 14, b.top, b.right - 14, b.bottom), g_small, T.text);
    if (g_saveFailed && Button(82, RectF(b.right - 190, b.top + 3, b.right - 4, b.bottom - 3), L"Запустить от админа")) PostMessageW(g_hwnd, WM_APP + 1, 0, 0);
}
static void DropTarget() { if (g_br) g_br->Release(); if (g_rt) g_rt->Release(); g_br = nullptr; g_rt = nullptr; }
static void Frame() {
    static LARGE_INTEGER last{};
    LARGE_INTEGER now, f;
    if (IsIconic(g_hwnd)) return;
    if (!g_rt) {
        RECT c; GetClientRect(g_hwnd, &c);
        if (FAILED(g_d2d->CreateHwndRenderTarget(D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(), g_dpi, g_dpi), D2D1::HwndRenderTargetProperties(g_hwnd, D2D1::SizeU(c.right, c.bottom)), &g_rt))) return;
        g_rt->CreateSolidColorBrush(ColorF(0), &g_br);
        g_rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    }
    QueryPerformanceCounter(&now); QueryPerformanceFrequency(&f);
    g_dt = last.QuadPart ? std::min(.05f, (float)((double)(now.QuadPart - last.QuadPart) / f.QuadPart)) : 0;
    last = now;
    g_busy = g_hand = false;
    g_rt->BeginDraw();
    Draw();
    if (g_rt->EndDraw() == D2DERR_RECREATE_TARGET) { DropTarget(); g_busy = true; }
    if (g_released) g_active = 0;
    g_pressed = g_released = g_double = false; g_wheel = 0;
}

static void ApplyChrome() {
    BOOL dark = T.dark; DwmSetWindowAttribute(g_hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof dark);
    COLORREF c = RGB(T.nav >> 16 & 255, T.nav >> 8 & 255, T.nav & 255); DwmSetWindowAttribute(g_hwnd, 35 /*DWMWA_CAPTION_COLOR*/, &c, sizeof c);
}
static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    auto pos = [&] { g_mouse = Point2F(GET_X_LPARAM(l) * 96.f / g_dpi, GET_Y_LPARAM(l) * 96.f / g_dpi); };
    switch (m) {
    case WM_PAINT: ValidateRect(h, nullptr); g_busy = true; return 0;
    case WM_ERASEBKGND: return 1;
    case WM_MOUSEMOVE: { pos(); TRACKMOUSEEVENT te{ sizeof te, TME_LEAVE, h }; TrackMouseEvent(&te); g_busy = true; return 0; }
    case WM_MOUSELEAVE: if (!g_down) g_mouse = { -1, -1 }; g_busy = true; return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: pos(); g_down = g_pressed = true; g_double = m == WM_LBUTTONDBLCLK; SetCapture(h); Frame(); g_busy = true; return 0;
    case WM_LBUTTONUP: pos(); g_released = g_down; g_down = false; ReleaseCapture(); Frame(); g_busy = true; return 0;
    case WM_CAPTURECHANGED: if (g_down) { g_down = false; g_active = 0; } g_busy = true; return 0;
    case WM_MOUSEWHEEL: g_wheel = GET_WHEEL_DELTA_WPARAM(w) / 120.f; Frame(); g_busy = true; return 0;
    case WM_SETCURSOR: if (LOWORD(l) == HTCLIENT) { SetCursor(LoadCursorW(nullptr, g_hand ? IDC_HAND : IDC_ARROW)); return TRUE; } break;
    case WM_SIZE: if (g_rt && w != SIZE_MINIMIZED) g_rt->Resize(D2D1::SizeU(LOWORD(l), HIWORD(l))); g_busy = true; return 0;
    case WM_DPICHANGED: {
        g_dpi = HIWORD(w); DropTarget();
        RECT* r = (RECT*)l; SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        g_busy = true; return 0;
    }
    case WM_SETTINGCHANGE: LoadTheme(); ApplyChrome(); g_busy = true; return 0;
    case WM_TIMER: OnTimer(w); return 0;
    case WM_APP: PickColor((UINT)w); g_busy = true; return 0;
    case WM_APP + 1: {
        wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH);
        if ((INT_PTR)ShellExecuteW(h, L"runas", self, (L"--ini \"" + g_ini.path + L"\"").c_str(), nullptr, SW_SHOWNORMAL) > 32) { g_dirty = false; DestroyWindow(h); }
        return 0;
    }
    case WM_DESTROY: if (g_dirty) Save(); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static IDWriteTextFormat* Font(float size, DWRITE_FONT_WEIGHT w, const wchar_t* fam = L"Segoe UI Variable Text") {
    IDWriteTextFormat* f = nullptr;
    g_dw->CreateTextFormat(fam, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"ru-ru", &f);
    return f;
}
int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    wchar_t pd[MAX_PATH]; GetEnvironmentVariableW(L"ProgramData", pd, MAX_PATH);
    g_ini.path = std::wstring(pd) + L"\\dwmx\\dwmx.ini";
    int argc = 0; LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool own = false;
    for (int i = 1; argv && i + 1 < argc; i++) if (!wcscmp(argv[i], L"--ini")) { g_ini.path = argv[i + 1]; own = true; }
    if (!own) {
        CreateMutexW(nullptr, TRUE, L"Local\\dwmx-config");
        if (GetLastError() == ERROR_ALREADY_EXISTS) if (HWND o = FindWindowW(L"dwmxconfig", nullptr)) { if (IsIconic(o)) ShowWindow(o, SW_RESTORE); SetForegroundWindow(o); return 0; }
    }
    if (!g_ini.Load()) {
        MessageBoxW(nullptr, (L"Не могу открыть " + g_ini.path + L" (ошибка " + std::to_wstring(g_ini.error) + L").\n\nСначала установи dwmx.").c_str(), L"dwmx", MB_ICONWARNING);
        return 1;
    }
    g_atStart = g_ini.Text(); g_stamp = Stamp();
    g_linkRestore = Is(g_ini.Get(A, "minimize", "stock"), g_ini.Get(A, "restore", "stock").c_str());
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_d2d))) return 1;
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&g_dw);
    g_h1 = Font(25, DWRITE_FONT_WEIGHT_BOLD, L"Segoe UI Variable Display");
    g_body = Font(14, DWRITE_FONT_WEIGHT_NORMAL); g_bold = Font(14, DWRITE_FONT_WEIGHT_SEMI_BOLD); g_small = Font(12.5f, DWRITE_FONT_WEIGHT_NORMAL);
    LoadTheme();
    ResetJelly();

    WNDCLASSEXW wc{ sizeof wc };
    wc.style = CS_DBLCLKS; wc.lpfnWndProc = WndProc; wc.hInstance = inst; wc.lpszClassName = L"dwmxconfig";
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1)); wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);
    WNDCLASSW dc{}; dc.lpfnWndProc = DemoProc; dc.hInstance = inst; dc.lpszClassName = L"dwmxconfigdemo"; RegisterClassW(&dc);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    STARTUPINFOW si{ sizeof si }; GetStartupInfoW(&si);
    bool placed = (si.dwFlags & STARTF_USEPOSITION) != 0;
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"dwmx", style, CW_USEDEFAULT, CW_USEDEFAULT, 100, 100, nullptr, nullptr, inst, nullptr);
    g_dpi = (float)GetDpiForWindow(g_hwnd);
    MONITORINFO mi{ sizeof mi }; GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &mi);
    RECT r{ 0, 0, (LONG)(W * g_dpi / 96), (LONG)(H * g_dpi / 96) };
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, (UINT)g_dpi);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    int px = placed ? (int)si.dwX : (mi.rcWork.left + mi.rcWork.right - ww) / 2, py = placed ? (int)si.dwY : std::max(mi.rcWork.top, (mi.rcWork.top + mi.rcWork.bottom - wh) / 2);
    SetWindowPos(g_hwnd, nullptr, px, py, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE);
    ApplyChrome();
    OnTimer(TICK); SetTimer(g_hwnd, TICK, 1000, nullptr);
    g_previewT0 = GetTickCount64();
    Frame();
    ShowWindow(g_hwnd, show);

    for (MSG msg;;) {
        if (!g_busy || IsIconic(g_hwnd)) MsgWaitForMultipleObjectsEx(0, nullptr, g_dirty ? 30 : INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return 0;
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
        if (g_dirty && GetTickCount64() - g_dirtyAt > 150) { Save(); g_busy = true; }
        if (g_busy && !IsIconic(g_hwnd)) Frame();              // EndDraw waits for the display: one pass per refresh
    }
}
