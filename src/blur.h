// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <windows.h>

// Dual Kawase blur inside dwmcore: replaces the Gaussian of every blur rendering graph (acrylic, Mica, backdrop
// brushes) with downsample/upsample passes on dwmcore's own D3D11 device, in the frame's command order.
using BlurHook = bool (*)(void* target, void* detour, void** original, const wchar_t* name);

struct BlurConfig {
    bool enabled = true;
    bool log = false;
    bool logAll = false;     // debug = 2: log every graph run, not one per 2 s
    float strength = 1.0f;   // multiplies the requested blur radius
};

bool BlurStart(const wchar_t* symbolsIni, BlurHook hook);
void BlurSetConfig(const BlurConfig& c);
void BlurProbeTick();
void BlurJellyAlive();   // genie: a window is wobbling this frame (expires by itself after 500 ms)
void BlurStop();
