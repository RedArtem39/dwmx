// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <windows.h>

// One window transition. uDWM reads exactly two transforms per open/close storyboard (scale, opacity).
// Storyboards (theme class "Animations"): 100 open, 101 close, 94 minimize, 95 restore, 98/99 move start/end.
struct AnimSpec {
    int mode = 0;              // 0 stock, 1 none (instant), 2 custom, 3 mesh (minimize/restore: genie.cpp draws it)
    int style = 0;             // mode 3: warp::Style
    float amount = 1;          // mode 3: strength of the effect, 0..2
    float scale = 1;           // open: start scale; close: end scale
    float opacity = 0;         // open: start opacity; close: end opacity
    DWORD duration = 250;      // ms, motion
    DWORD fade = 150;          // ms, opacity
    float curve[4] = { 0.16f, 1, 0.3f, 1 };   // cubic bezier of the motion
};

struct AnimConfig {
    bool log = false;          // [engine] debug_anim=1: log every storyboard uDWM reads
    float durationScale = 1;   // [animations] speed: every duration and delay is multiplied by this
    AnimSpec open, close;      // full replacement of the storyboard
    AnimSpec minimize, restore;// duration/curve only (the path to the taskbar button stays DWM's)
    bool wobbly = false;       // [animations] wobbly = on: move storyboards 98/99 become neutral clocks
    DWORD wobblySettle = 1400; // ms the window may keep wobbling after the drag ends
};

using AnimHook = bool (*)(void* target, void* detour, void** original, const wchar_t* name);
// Patches uDWM's uxtheme imports. convertTiming = CTopLevelWindow3D::ConvertTimingFunctionToInterpolationParameters, optional.
bool AnimStart(HMODULE udwm, void* convertTiming, AnimHook hook);
void AnimStop();
void AnimSetConfig(const AnimConfig& c);
AnimConfig AnimLoadConfig(const wchar_t* ini);
