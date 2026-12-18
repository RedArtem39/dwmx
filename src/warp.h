// SPDX-License-Identifier: GPL-2.0-or-later
// The math of dwmx's window animations, shared by the engine and the settings program, so its preview is the real thing.
#pragma once
#include <cmath>
#include <cstring>
#include <cwchar>
#include <utility>

namespace warp {

inline float Clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
inline float Smooth(float v) { v = Clamp01(v); return v * v * (3 - 2 * v); }
inline float Lerp(float a, float b, float t) { return a + (b - a) * t; }
inline float SmoothEdge(float v) { v = Clamp01(v); return v * v * v * (v * (v * 6 - 15) + 10); }   // smootherstep

// CSS-style cubic bezier: x = time 0..1 -> progress (may leave 0..1 when the curve overshoots).
inline float Bezier(const float c[4], float x) {
    if (x <= 0) return 0;
    if (x >= 1) return 1;
    auto at = [](float a, float b, float t) { float u = 1 - t; return 3 * u * u * t * a + 3 * u * t * t * b + t * t * t; };
    float lo = 0, hi = 1, t = x;
    for (int i = 0; i < 24; i++) { if (at(c[0], c[2], t) < x) lo = t; else hi = t; t = (lo + hi) * 0.5f; }
    return at(c[1], c[3], t);
}

// ---------------------------------------------------------------- minimize / restore
enum Style { GENIE = 0, SHRINK, SWIRL, WAVE, SQUASH, FALL, PORTAL, STYLE_COUNT };   // PORTAL: close only, into the window's own middle
inline const wchar_t* const kStyleNames[STYLE_COUNT] = { L"genie", L"shrink", L"swirl", L"wave", L"squash", L"fall", L"portal" };
inline int StyleFromName(const wchar_t* s) {
    for (int i = 0; i < STYLE_COUNT; i++) {
        size_t n = wcslen(kStyleNames[i]);
        if (_wcsnicmp(s, kStyleNames[i], n) == 0 && !iswalpha(s[n])) return i;
    }
    return -1;
}

// Timing used when the settings name no curve. Most styles ease by themselves.
inline void DefaultCurve(int style, bool restore, float out[4]) {
    const float linear[4] = { 0, 0, 1, 1 }, in[4] = { 0.45f, 0, 0.75f, 0.35f }, settle[4] = { 0.2f, 0.8f, 0.25f, 1 };
    memcpy(out, style != SHRINK ? linear : restore ? settle : in, sizeof linear);
}

struct Box { float l, t, r, b; };

// The window on its way to the taskbar button. p = 0: the window as is; p = 1: inside the button.
// amount: 1 = as designed, 0 = plainest, 2 = strongest (genie: how early the funnel forms).
class Shape {
public:
    Shape(int style, const Box& window, const Box& button, float p, float amount) : style(style), w(window), p(p), amount(amount) {
        flat = !std::isfinite(p) || p == 0 || (style == GENIE && p <= 0) || !(button.r > button.l && button.b > button.t);
        bcx = (button.l + button.r) * 0.5f; bcy = (button.t + button.b) * 0.5f;
        wcx = (w.l + w.r) * 0.5f; wcy = (w.t + w.b) * 0.5f;
        vertical = fabsf(bcy - wcy) >= fabsf(bcx - wcx) * 0.5f;   // taskbar at the bottom/top unless clearly sideways
        flip = vertical ? bcy < wcy : bcx < wcx;
        if (flat) return;
        ww = w.r - w.l > 1 ? w.r - w.l : 1; wh = w.b - w.t > 1 ? w.b - w.t : 1;
        end = (button.r - button.l) / ww;
        if (end > 0.5f) end = 0.5f;
        if (style != GENIE) return;
        // Genie: the window pours through a funnel that narrows from the window to the taskbar button, computed in a
        // frame whose "along" axis points from the window toward the button.
        wa0 = A(w.l, w.t); wa1 = A(w.r, w.b); if (wa0 > wa1) std::swap(wa0, wa1);
        wc0 = C(w.l, w.t); wc1 = C(w.r, w.b);
        float ba0 = A(button.l, button.t), ba1 = A(button.r, button.b); if (ba0 > ba1) std::swap(ba0, ba1);
        bc0 = C(button.l, button.t); bc1 = C(button.r, button.b);
        // Phase 1 (bend): the near edge stretches to the button and narrows, the sides become S-curves.
        // Phase 2 (pour): the far edge runs down the same channel into the button.
        float neck = 0.45f * (amount < 0.2f ? 0.2f : amount > 2 ? 2 : amount);
        bend = Smooth(p / neck);
        float pour = Smooth((p - neck * 0.55f) / (1 - neck * 0.55f));
        float sink = (ba0 + ba1) * 0.5f;                       // everything ends in the middle of the button
        nearEdge = Lerp(wa1, sink, bend); farEdge = Lerp(wa0, sink, pour);
        if (farEdge > nearEdge) farEdge = nearEdge;
        channel = ba0 - wa0; if (channel < 1) channel = 1;
    }

    void Map(float x, float y, float* ox, float* oy) const {
        if (flat) { *ox = x; *oy = y; return; }
        if (style == GENIE) {
            float a = A(x, y), c = C(x, y);
            float along = (a - wa0) / (wa1 - wa0);             // 0 far edge .. 1 near edge (toward the button)
            float rowA = Lerp(farEdge, nearEdge, along);
            float k = SmoothEdge((rowA - wa0) / channel);      // S-curve of the channel walls
            float lo = Lerp(wc0, Lerp(wc0, bc0, k), bend), hi = Lerp(wc1, Lerp(wc1, bc1, k), bend);
            Out(rowA, Lerp(lo, hi, (c - wc0) / (wc1 - wc0)), ox, oy);
            return;
        }
        const float PI = 3.14159265f;
        float dx = x - wcx, dy = y - wcy, sx, sy, go, turn = 0;
        float q = p > 1 ? 1 : p;                               // below 0 = overshoot: a little bigger than the window
        go = sx = sy = q;
        float off = 0;
        switch (style) {
        case SWIRL: {
            float r = sqrtf(dx * dx / (ww * ww) + dy * dy / (wh * wh)) * 1.41421f;      // 0 centre .. 1 corner
            turn = PI * 1.5f * amount * Smooth(q) * (1.35f - r * 0.7f);                 // the middle turns first
            go = q * q * (q < 0 ? 0 : 1);
            break;
        }
        case WAVE: {
            go = q < 0 ? 0 : q * q * (3 - 2 * q);
            float along = vertical ? dy / wh : dx / ww;
            off = (vertical ? ww : wh) * 0.11f * amount * sinf(PI * Clamp01(q)) * sinf((along * 1.3f + q * 1.6f) * 2 * PI);
            break;
        }
        case SQUASH: {                                         // an old TV: flat to a line, then the line goes
            float line = Smooth(q / 0.45f);
            go = Smooth((q - 0.4f) / 0.6f);
            sx = q < 0 ? q : go;
            sy = q < 0 ? q : line * Lerp(1, 0.92f, 1 - Clamp01(amount));
            float thin = 5 / wh;                               // px left of the height
            dx *= 1 + 0.06f * amount * sinf(PI * Clamp01(q / 0.45f));
            float ky = Lerp(1, thin < 1 ? thin : 1, sy);
            *ox = Lerp(wcx, bcx, go) + dx * Lerp(1, end, sx);
            *oy = Lerp(wcy, bcy, go) + dy * ky;
            return;
        }
        case FALL:                                             // lets go, tips over and drops
            go = q < 0 ? 0 : q * q;
            sx = sy = q < 0 ? q : q * q;
            turn = 0.45f * amount * Clamp01(q) * (bcx < wcx ? -1.f : 1.f);
            break;
        case PORTAL: {                                         // down a drain: the middle goes first and drags the rest round
            float r = sqrtf((dx * dx + dy * dy) / (ww * ww + wh * wh)) * 2;             // 0 centre .. 1 corner
            go = 1;
            sx = Smooth(Clamp01(q) * 1.55f - 0.55f * r);
            turn = PI * 1.5f * amount * q * q * (1.5f - r * 0.8f);
            *ox = bcx + (dx * cosf(turn) - dy * sinf(turn)) * (1 - sx);
            *oy = bcy + (dx * sinf(turn) + dy * cosf(turn)) * (1 - sx);
            return;
        }
        default: go = q < 0 ? 0 : q; break;
        }
        float s = Lerp(1, end, sx), cs = cosf(turn), sn = sinf(turn);
        float rx = (dx * cs - dy * sn) * s, ry = (dx * sn + dy * cs) * s;
        if (off != 0) (vertical ? rx : ry) += off * (1 - Clamp01(q) * 0.7f);
        *ox = Lerp(wcx, bcx, go) + rx;
        *oy = Lerp(wcy, bcy, go) + ry;
    }

    float Opacity() const {
        if (style == PORTAL) return p >= 1 ? 0.f : 1 - Smooth((p - 0.85f) / 0.15f);
        float from = style == FALL ? 0.55f : style == SWIRL || style == SHRINK || style == WAVE ? 0.7f : 0.85f;
        return 1 - Smooth((p - from) / (1 - from));
    }
    bool Flat() const { return flat; }

private:
    float A(float x, float y) const { float a = vertical ? y : x; return flip ? -a : a; }
    float C(float x, float y) const { return vertical ? x : y; }
    void Out(float a, float c, float* x, float* y) const { if (flip) a = -a; if (vertical) { *x = c; *y = a; } else { *x = a; *y = c; } }
    int style; Box w; float p, amount;
    bool flat, vertical, flip;
    float bcx, bcy, wcx, wcy, ww = 1, wh = 1, end = 0;
    float wa0 = 0, wa1 = 0, wc0 = 0, wc1 = 0, bc0 = 0, bc1 = 0, bend = 0, nearEdge = 0, farEdge = 0, channel = 1;
};

// ---------------------------------------------------------------- wobbly windows
constexpr int WN = 4;                 // control cells per side
constexpr int WV = WN + 1;

struct Jelly {
    float dx[WV * WV]{}, dy[WV * WV]{}, vx[WV * WV]{}, vy[WV * WV]{};
    int anchor = -1;               // control point that follows the cursor (-1 after the drag)
};
struct JellyParams {
    float stiffness = 260;         // springs between neighbouring control points
    float restore = 35;            // pull of every point back to the window shape
    float damping = 9;             // velocity damping per second
};

inline void StepJelly(Jelly& b, float dL, float dT, float dt, const JellyParams& c) {
    // The window moved by (dL, dT): free points stay where they were in screen space.
    for (int i = 0; i < WV * WV; i++) if (i != b.anchor) { b.dx[i] -= dL; b.dy[i] -= dT; }
    const float h = 1.f / 480;
    int steps = (int)(dt / h) + 1; if (steps > 48) steps = 48;
    float hh = dt / steps;
    float ax[WV * WV], ay[WV * WV];
    for (int s = 0; s < steps; s++) {
        for (int j = 0; j < WV; j++) for (int i = 0; i < WV; i++) {
            int k = j * WV + i;
            float fx = -c.restore * b.dx[k] - c.damping * b.vx[k];
            float fy = -c.restore * b.dy[k] - c.damping * b.vy[k];
            const int nb[4][2] = { { i - 1, j }, { i + 1, j }, { i, j - 1 }, { i, j + 1 } };
            for (auto& q : nb) {
                if (q[0] < 0 || q[0] >= WV || q[1] < 0 || q[1] >= WV) continue;
                int m = q[1] * WV + q[0];
                fx += c.stiffness * (b.dx[m] - b.dx[k]);
                fy += c.stiffness * (b.dy[m] - b.dy[k]);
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

inline float CatmullRom(float p0, float p1, float p2, float p3, float t) {
    return 0.5f * ((2 * p1) + (-p0 + p2) * t + (2 * p0 - 5 * p1 + 4 * p2 - p3) * t * t + (-p0 + 3 * p1 - 3 * p2 + p3) * t * t * t);
}

inline float SampleField(const float* f, float u, float v) {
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

// One frame of calming down, `e` seconds after the window was let go: an exponential pull toward rest that grows over
// time (no snap at the end). Returns true once the window really is still.
inline bool CalmJelly(Jelly& b, float dt, float e) {
    float calm = expf(-dt * Lerp(0.f, 7.f, Clamp01(e / 0.9f)));
    float maxD = 0, maxV = 0;
    auto up = [](float& m, float v) { v = fabsf(v); if (v > m) m = v; };
    for (int k = 0; k < WV * WV; k++) {
        b.dx[k] *= calm; b.dy[k] *= calm; b.vx[k] *= calm; b.vy[k] *= calm;
        up(maxD, b.dx[k]); up(maxD, b.dy[k]); up(maxV, b.vx[k]); up(maxV, b.vy[k]);
    }
    return maxD < 0.35f && maxV < 6.f;
}
} // namespace warp
