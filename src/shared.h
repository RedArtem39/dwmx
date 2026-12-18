// SPDX-License-Identifier: GPL-2.0-or-later
// Shared memory between API clients (any process) and the engine inside dwm.exe.
#pragma once
#include <windows.h>
#include "../include/dwmx.h"

#define DWMX_PROTOCOL 1
#define DWMX_SECTION L"Local\\dwmx-state-v1"
#define DWMX_EVENT   L"Local\\dwmx-dirty-v1"
#define DWMX_STYLES  L"Local\\dwmx-mesh-styles-v1"   // event that exists while the engine knows the warp.h styles
#define DWMX_SLOTS 4096

enum : DWORD {
    SLOT_RADIUS = 1u << DWMXWA_CORNER_RADIUS,
    SLOT_BORDER = 1u << DWMXWA_BORDER_COLOR,
    SLOT_BORDER_INACTIVE = 1u << DWMXWA_BORDER_COLOR_INACTIVE,
    SLOT_SHADOW = 1u << DWMXWA_SHADOW,
    SLOT_BACKDROP = 1u << DWMXWA_BACKDROP,
    SLOT_ANIMATIONS = 1u << DWMXWA_ANIMATIONS,
    SLOT_EXCLUDED = 1u << DWMXWA_EXCLUDED,
};

struct DwmxValues {
    DWORD mask;                // SLOT_* bits that were set
    float radius;
    DWORD border, borderInactive;
    DWMX_SHADOW shadow;
    DWMX_BACKDROP backdrop;
    DWMX_ANIMATIONS animations;
    DWORD excluded;
};

struct DwmxSlot {
    volatile LONG64 hwnd;      // 0 = free. Claimed with InterlockedCompareExchange64.
    volatile LONG seq;         // seqlock: odd while a writer is inside
    LONG pad;
    DwmxValues v;
};

struct DwmxShared {
    DWORD magic;               // 'DWMX'
    DWORD protocol;
    volatile LONG enginePid;   // 0 when the engine is not running
    volatile LONG generation;  // bumped by every client write
    DwmxSlot slots[DWMX_SLOTS];
};

constexpr DWORD kDwmxMagic = 0x584D5744;

// Reads slot values consistently. Returns false if the slot belongs to another window by the time we read it.
inline bool DwmxReadSlot(const DwmxSlot& s, LONG64 hwnd, DwmxValues* out) {
    for (int i = 0; i < 1000; i++) {
        LONG a = s.seq;
        if (a & 1) { YieldProcessor(); continue; }
        MemoryBarrier();
        *out = s.v;
        LONG64 h = s.hwnd;
        MemoryBarrier();
        if (s.seq == a) return h == hwnd;
    }
    return false;
}
