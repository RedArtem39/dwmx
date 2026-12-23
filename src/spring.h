// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cmath>

// Damped spring, solved exactly: the result doesn't depend on the frame rate, and retargeting keeps the speed.
struct Spring {
    float x = 0, v = 0;
    void Step(float target, float w, float z, float t) {
        float d = x - target, e, nd, nv;
        if (z < 0.999f) {
            float wd = w * sqrtf(1 - z * z), c = cosf(wd * t), s = sinf(wd * t);
            e = expf(-z * w * t);
            nd = e * (d * c + (v + z * w * d) / wd * s);
            nv = e * (v * c - (z * w * v + w * w * d) / wd * s);
        } else {
            e = expf(-w * t);
            float k = v + w * d;
            nd = e * (d + k * t);
            nv = e * (v - k * w * t);
        }
        x = target + nd; v = nv;
    }
    bool Settled(float target) const { return fabsf(x - target) < 0.25f && fabsf(v) < 6; }
    void Snap(float target) { x = target; v = 0; }
};
