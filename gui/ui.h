// SPDX-License-Identifier: GPL-2.0-or-later
// Drawing and widgets of the settings window: Direct2D, redrawn every frame while something moves.
#pragma once
#define NOMINMAX
#include <windows.h>
#include <d2d1_1.h>
#include <d2d1effects.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>
#include "../src/warp.h"

using D2D1::ColorF;
using D2D1::Point2F;
using D2D1::RectF;
using Rect = D2D1_RECT_F;
using Point = D2D1_POINT_2F;
using warp::Clamp01;
using warp::Lerp;

static ID2D1Factory* g_d2d;
static IDWriteFactory* g_dw;
static ID2D1HwndRenderTarget* g_rt;
static ID2D1SolidColorBrush* g_br;
static IDWriteTextFormat *g_h1, *g_body, *g_bold, *g_small;

struct Theme { UINT bg, nav, card, raised, hover, text, dim, line, desk1, desk2, win, winBar; bool dark; };
static const Theme kDark = { 0x15161A, 0x1B1D22, 0x1F2127, 0x2B2E36, 0x363A44, 0xF1F2F5, 0x9BA0AC, 0x32353E, 0x2A3550, 0x3D3157, 0xF4F5F8, 0xE3E6EC, true };
static const Theme kLight = { 0xF4F5F8, 0xEAECF1, 0xFFFFFF, 0xE0E3EA, 0xD3D7E0, 0x17181C, 0x5F6572, 0xD5D8E0, 0xB9CBEF, 0xD6C4EE, 0xFFFFFF, 0xEEF0F4, false };
static Theme T = kDark;
static UINT g_accent = 0x5B8CFF, g_onAccent = 0xFFFFFF;

static void LoadTheme() {
    DWORD light = 0, acc = 0, n = 4;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &n);
    T = light ? kLight : kDark;
    n = 4;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", RRF_RT_REG_DWORD, nullptr, &acc, &n) == 0) {
        float r = (float)(acc & 255), g = (float)(acc >> 8 & 255), b = (float)(acc >> 16 & 255);
        auto luma = [&] { return r * .3f + g * .59f + b * .11f; };
        if (float l = luma(); T.dark && l < 130) { float k = (130 - l) / (255 - l); r += (255 - r) * k; g += (255 - g) * k; b += (255 - b) * k; }
        else if (!T.dark && l > 110) { float k = 110 / l; r *= k; g *= k; b *= k; }
        g_accent = (UINT)r << 16 | (UINT)g << 8 | (UINT)b;
        g_onAccent = luma() > 125 ? 0x101114 : 0xFFFFFF;
    }
}

// ---------------------------------------------------------------- shapes and text
static ID2D1SolidColorBrush* Br(UINT rgb, float a = 1) { g_br->SetColor(ColorF(rgb, a)); return g_br; }
static UINT Mix(UINT a, UINT b, float t) {
    auto c = [&](int s) { float x = (float)(a >> s & 255), y = (float)(b >> s & 255); return (UINT)(x + (y - x) * t + .5f) << s; };
    return c(16) | c(8) | c(0);
}
static void Fill(const Rect& r, float rad, UINT c, float a = 1) { g_rt->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), Br(c, a)); }
static void Stroke(const Rect& r, float rad, UINT c, float a = 1, float w = 1) { g_rt->DrawRoundedRectangle(D2D1::RoundedRect(r, rad, rad), Br(c, a), w); }
enum { LEFT, RIGHT, CENTER };
static void Text(const std::wstring& s, const Rect& r, IDWriteTextFormat* f, UINT c, int align = LEFT) {
    f->SetTextAlignment(align == CENTER ? DWRITE_TEXT_ALIGNMENT_CENTER : align == RIGHT ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
    f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    g_rt->DrawTextW(s.c_str(), (UINT32)s.size(), f, r, Br(c), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}
static float TextWidth(const std::wstring& s, IDWriteTextFormat* f) {
    IDWriteTextLayout* l = nullptr; DWRITE_TEXT_METRICS m{};
    f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    if (SUCCEEDED(g_dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, 2000, 100, &l))) { l->GetMetrics(&m); l->Release(); }
    return m.width;
}

// ---------------------------------------------------------------- input
static Point g_mouse{ -1, -1 };
static bool g_down, g_pressed, g_released, g_double;   // the last three live for one frame
static bool g_hand;                   // show the hand cursor
static bool g_busy;                   // something is moving: draw another frame
static float g_wheel, g_dt;
static int g_active;                  // widget that owns the mouse
static std::unordered_map<int, float> g_eased;

static bool In(const Rect& r) { return g_mouse.x >= r.left && g_mouse.x < r.right && g_mouse.y >= r.top && g_mouse.y < r.bottom; }
static float Ease(int id, float target, float speed = 16) {
    auto [it, fresh] = g_eased.try_emplace(id, target);
    if (fresh) return target;
    float& v = it->second;
    v += (target - v) * (1 - expf(-g_dt * speed));
    if (fabsf(v - target) < 0.004f) v = target; else g_busy = true;
    return v;
}
static bool Click(int id, const Rect& r) {
    bool over = In(r) && (!g_active || g_active == id);
    if (over) g_hand = true;
    if (over && g_pressed) g_active = id;
    return over && g_released && g_active == id;
}
static float Hover(int id, const Rect& r) { return Ease(id | 0x40000000, In(r) && (!g_active || g_active == id) ? 1.f : 0.f); }

// ---------------------------------------------------------------- widgets
static bool Chip(int id, float* x, float* y, float left, float right, const wchar_t* text, bool on) {
    float w = TextWidth(text, g_body) + 28;
    if (*x + w > right) { *x = left; *y += 42; }
    Rect r = RectF(*x, *y, *x + w, *y + 34);
    *x += w + 8;
    bool c = Click(id, r);
    float h = Hover(id, r), s = Ease(id, on ? 1.f : 0.f);
    Fill(r, Lerp(17, 10, s), Mix(Mix(T.raised, T.hover, h), g_accent, s));
    Text(text, r, g_body, Mix(T.text, g_onAccent, s), CENTER);
    return c;
}
static bool Button(int id, const Rect& r, const wchar_t* text, bool primary = false, bool enabled = true) {
    bool c = enabled && Click(id, r);
    float h = enabled ? Hover(id, r) : 0;
    Fill(r, 10, primary && enabled ? Mix(g_accent, T.text, h * 0.15f) : Mix(T.raised, T.hover, h), enabled ? 1.f : 0.5f);
    Text(text, r, g_body, !enabled ? T.dim : primary ? g_onAccent : T.text, CENTER);
    return c;
}
static bool Toggle(int id, const Rect& row, const wchar_t* text, const wchar_t* hint, bool on) {
    bool c = Click(id, row);
    float s = Ease(id, on ? 1.f : 0.f), h = Hover(id, row), cy = (row.top + row.bottom) / 2;
    Text(text, RectF(row.left, row.top, row.right - 60, hint ? cy : row.bottom), g_bold, T.text);
    if (hint) Text(hint, RectF(row.left, cy, row.right - 60, row.bottom), g_small, T.dim);
    Rect t = RectF(row.right - 46, cy - 13, row.right, cy + 13);
    Fill(t, 13, Mix(Mix(T.raised, T.hover, h), g_accent, s));
    float k = 8 + s * 1.5f;
    g_rt->FillEllipse(D2D1::Ellipse(Point2F(Lerp(t.left + 13, t.right - 13, s), cy), k, k), Br(Mix(T.dim, g_onAccent, s)));
    return c;
}
// Mouse drag, wheel; a double click puts the default back.
static bool Slider(int id, const Rect& r, const wchar_t* text, const std::function<std::wstring(float)>& show, float* v, float lo, float hi, float step, float def) {
    Rect track = RectF(r.left, r.top + 27, r.right, r.top + 33), hit = RectF(r.left, r.top + 18, r.right, r.top + 42);
    float old = *v, cy = r.top + 30;
    bool over = In(hit) && (!g_active || g_active == id);
    if (over) g_hand = true;
    if (over && g_pressed) g_active = id;
    auto snap = [&](float x) { x = roundf(x / step) * step; return x < lo ? lo : x > hi ? hi : x; };
    if (over && g_double) { *v = def; g_active = 0; }
    else if (g_active == id) *v = snap(lo + (g_mouse.x - track.left - 8) / (track.right - track.left - 16) * (hi - lo));
    else if (over && g_wheel != 0) *v = snap(*v + g_wheel * step);
    float h = Ease(id, g_active == id ? 1.f : over ? .5f : 0.f), x = Lerp(track.left + 8, track.right - 8, Clamp01((*v - lo) / (hi - lo)));
    Text(text, RectF(r.left, r.top, r.right, r.top + 18), g_body, T.text);
    Text(show(*v), RectF(r.left, r.top, r.right, r.top + 18), g_small, T.dim, RIGHT);
    Fill(track, 3, T.raised);
    Fill(RectF(track.left, track.top, x, track.bottom), 3, g_accent);
    g_rt->FillEllipse(D2D1::Ellipse(Point2F(x, cy), 8 + h * 2, 8 + h * 2), Br(g_accent));
    return fabsf(*v - old) > 1e-5f;
}
static int Segments(int id, const Rect& r, const std::vector<const wchar_t*>& names, int sel) {
    Fill(r, 12, T.card);
    float w = (r.right - r.left) / names.size(), p = Ease(id, (float)sel);
    Fill(RectF(r.left + w * p + 4, r.top + 4, r.left + w * (p + 1) - 4, r.bottom - 4), 9, g_accent);
    int out = sel;
    for (int i = 0; i < (int)names.size(); i++) {
        Rect c = RectF(r.left + w * i, r.top, r.left + w * (i + 1), r.bottom);
        if (Click(id + 1 + i, c)) out = i;
        Text(names[i], c, g_body, i == sel ? g_onAccent : Mix(T.dim, T.text, Hover(id + 1 + i, c)), CENTER);
    }
    return out;
}
static bool CurveEditor(int id, const Rect& r, float c[4]) {
    Fill(r, 12, T.card);
    const float lo = -0.45f, hi = 1.65f, m = 12;
    auto px = [&](float x, float y) { return Point2F(Lerp(r.left + m, r.right - m, x), Lerp(r.bottom - m, r.top + m, (y - lo) / (hi - lo))); };
    for (float y : { 0.f, 1.f }) g_rt->DrawLine(px(0, y), px(1, y), Br(T.line), 1);
    bool changed = false;
    for (int i = 0; i < 2; i++) {
        Point p = px(c[i * 2], c[i * 2 + 1]);
        if (In(RectF(p.x - 12, p.y - 12, p.x + 12, p.y + 12)) && !g_active) { g_hand = true; if (g_pressed) g_active = id + i; }
        if (g_active != id + i) continue;
        float x = Clamp01((g_mouse.x - r.left - m) / (r.right - r.left - 2 * m)), y = lo + (r.bottom - m - g_mouse.y) / (r.bottom - r.top - 2 * m) * (hi - lo);
        x = roundf(x * 100) / 100; y = roundf(std::clamp(y, -0.4f, 1.6f) * 100) / 100;
        if (x != c[i * 2] || y != c[i * 2 + 1]) { c[i * 2] = x; c[i * 2 + 1] = y; changed = true; }
    }
    Point a = px(0, 0), b = px(1, 1), h0 = px(c[0], c[1]), h1 = px(c[2], c[3]), q = a;
    g_rt->DrawLine(a, h0, Br(T.dim, .6f), 1.2f); g_rt->DrawLine(b, h1, Br(T.dim, .6f), 1.2f);
    for (int i = 1; i <= 60; i++) { Point n = px(i / 60.f, warp::Bezier(c, i / 60.f)); g_rt->DrawLine(q, n, Br(g_accent), 2.5f); q = n; }
    g_rt->FillEllipse(D2D1::Ellipse(h0, 6, 6), Br(T.text)); g_rt->FillEllipse(D2D1::Ellipse(h1, 6, 6), Br(T.text));
    return changed;
}

// ---------------------------------------------------------------- the little desktop in the previews
using MapFn = std::function<Point(float, float)>;
static Point Same(float x, float y) { return Point2F(x, y); }

// A rounded rectangle whose outline goes through `map`.
static void Poly(const Rect& r, float rad, const MapFn& map, UINT color, float a = 1) {
    ID2D1PathGeometry* g = nullptr; ID2D1GeometrySink* s = nullptr;
    if (FAILED(g_d2d->CreatePathGeometry(&g))) return;
    std::vector<Point> p;
    rad = std::min({ rad, (r.right - r.left) / 2, (r.bottom - r.top) / 2 });
    auto edge = [&](float x0, float y0, float x1, float y1) { int n = (int)(hypotf(x1 - x0, y1 - y0) / 7) + 1; for (int i = 0; i < n; i++) p.push_back(map(Lerp(x0, x1, (float)i / n), Lerp(y0, y1, (float)i / n))); };
    auto arc = [&](float cx, float cy, float from) { if (rad > .5f) for (int i = 0; i < 6; i++) { float t = from + i / 6.f * 1.5708f; p.push_back(map(cx + cosf(t) * rad, cy + sinf(t) * rad)); } };
    edge(r.left + rad, r.top, r.right - rad, r.top); arc(r.right - rad, r.top + rad, -1.5708f);
    edge(r.right, r.top + rad, r.right, r.bottom - rad); arc(r.right - rad, r.bottom - rad, 0);
    edge(r.right - rad, r.bottom, r.left + rad, r.bottom); arc(r.left + rad, r.bottom - rad, 1.5708f);
    edge(r.left, r.bottom - rad, r.left, r.top + rad); arc(r.left + rad, r.top + rad, 3.1416f);
    if (SUCCEEDED(g->Open(&s))) {
        s->SetFillMode(D2D1_FILL_MODE_WINDING);
        s->BeginFigure(p[0], D2D1_FIGURE_BEGIN_FILLED);
        s->AddLines(p.data() + 1, (UINT32)p.size() - 1);
        s->EndFigure(D2D1_FIGURE_END_CLOSED);
        s->Close(); s->Release();
        g_rt->FillGeometry(g, Br(color, a));
    }
    g->Release();
}
static void Desktop(const Rect& r, bool taskbar = true) {
    ID2D1GradientStopCollection* sc = nullptr; ID2D1LinearGradientBrush* b = nullptr;
    D2D1_GRADIENT_STOP st[2] = { { 0, ColorF(T.desk1) }, { 1, ColorF(T.desk2) } };
    g_rt->CreateGradientStopCollection(st, 2, &sc);
    if (sc) g_rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(Point2F(r.left, r.top), Point2F(r.right, r.bottom)), sc, &b);
    if (b) { g_rt->FillRoundedRectangle(D2D1::RoundedRect(r, 16, 16), b); b->Release(); }
    if (sc) sc->Release();
    if (!taskbar) return;
    g_rt->PushAxisAlignedClip(RectF(r.left, r.bottom - 30, r.right, r.bottom), D2D1_ANTIALIAS_MODE_ALIASED);
    Fill(r, 16, T.dark ? 0x101218 : 0xFFFFFF, .55f);
    g_rt->PopAxisAlignedClip();
    float cx = (r.left + r.right) / 2;
    for (int i = -2; i <= 2; i++) Fill(RectF(cx + i * 28 - 9, r.bottom - 24, cx + i * 28 + 9, r.bottom - 6), 5, i == 0 ? g_accent : T.dim, i == 0 ? 1.f : .5f);
}
static Rect DeskButton(const Rect& r) { float cx = (r.left + r.right) / 2; return RectF(cx - 9, r.bottom - 24, cx + 9, r.bottom - 6); }

static void MockWindow(const Rect& r, const MapFn& map, float opacity, float rad = 9, bool body = true, bool shadow = true) {
    if (opacity <= 0.003f) return;
    ID2D1Layer* layer = nullptr;
    if (opacity < 0.997f && SUCCEEDED(g_rt->CreateLayer(&layer))) g_rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), opacity), layer);
    if (shadow) for (int i = 4; i >= 1; i--) Poly(RectF(r.left - i * 2.f, r.top - i * 2.f + 3, r.right + i * 2.f, r.bottom + i * 2.f + 3), rad + i * 2, map, 0, .06f);
    if (body) {
        Poly(r, rad, map, T.winBar);
        Poly(RectF(r.left, r.bottom - 2 * rad - 1, r.right, r.bottom), rad, map, T.win);
        float w = r.right - r.left, h = r.bottom - r.top;
        auto at = [&](float x0, float y0, float x1, float y1, float k, UINT c, float a = 1) { Poly(RectF(r.left + x0, r.top + y0, r.left + x1, r.top + y1), k, map, c, a); };
        at(0, std::max(22.f, rad), w, h - rad, 0, T.win);
        at(10 + rad * .3f, 8, 64, 13, 2.5f, 0x9AA1AF);
        for (int i = 0; i < 3; i++) at(w - 16 - i * 14.f - rad * .3f, 8, w - 10 - i * 14.f - rad * .3f, 14, 3, i == 0 ? 0xE06C75 : 0xB5BBC7);
        at(10, 32, 62, h - 10, 6, 0xE7EAF0);
        for (int i = 0; i < 4 && 50 + i * 14 < h - 10; i++) at(17, 40 + i * 14.f, i == 0 ? 55.f : 45.f, 45 + i * 14.f, 2.5f, i == 0 ? g_accent : 0xBCC2CE);
        float mid = 32 + (h - 42) * .5f;
        at(72, 32, w - 10, mid, 6, g_accent, .85f);
        for (int i = 0; i < 3 && mid + 14 + i * 11 < h - 6; i++) at(72, mid + 9 + i * 11.f, w - 10 - i * 34.f, mid + 14 + i * 11.f, 2.5f, 0xC6CBD6);
    }
    if (layer) { g_rt->PopLayer(); layer->Release(); }
}
