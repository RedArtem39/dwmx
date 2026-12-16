#pragma once
#include <windows.h>

// One window transition. Storyboards (theme class "Animations"): 100 open, 101 close, 94 minimize, 95 restore.
struct AnimSpec {
    int mode = 0;              // 0 stock, 1 none (instant), 2 custom
    float scale = 1;           // open: start scale; close: end scale
    float opacity = 0;         // open: start opacity; close: end opacity
    float offsetY = 0;         // px; open: starts this far below; close: ends this far below
    DWORD duration = 250;      // ms, motion
    DWORD fade = 150;          // ms, opacity
    float curve[4] = { 0.16f, 1, 0.3f, 1 };   // cubic bezier of the motion
};

struct AnimConfig {
    bool log = false;          // [engine] debug_anim=1: log every storyboard uDWM reads
    float durationScale = 1;   // [animations] speed: every duration and delay is multiplied by this
    AnimSpec open, close;      // full replacement of the storyboard
    AnimSpec minimize, restore;// duration/curve only (the path to the taskbar button stays DWM's)
};

bool AnimStart(HMODULE udwm);   // patches uDWM's uxtheme imports
void AnimStop();
void AnimSetConfig(const AnimConfig& c);
AnimConfig AnimLoadConfig(const wchar_t* ini);
