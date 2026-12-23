// SPDX-License-Identifier: GPL-2.0-or-later
// Window layout animations for tiling window managers: the protocol between a WM and the dwmx engine in dwm.exe.
//
// The WM never animates with SetWindowPos (every step makes the app repaint). It writes a command for a window, then
// moves the window to its final place ONCE. The engine keeps the window where it was on screen with a transform and
// lets springs carry it to the new rect, once per composed frame. A new command in mid-flight keeps position and speed.
//
// Single writer: the WM. Writing a slot: seq++ (odd), fields, id++, seq++ (even), then SetEvent(DWMX_TILE_EVENT).
#pragma once
#include <windows.h>

#ifdef DWMX_TILE_TEST   // a running window manager would attach to the test's section
#define DWMX_TILE_SECTION L"Local\\dwmx-tile-test"
#define DWMX_TILE_EVENT   L"Local\\dwmx-tile-test-dirty"
#else
#define DWMX_TILE_SECTION L"Local\\dwmx-tile-v1"
#define DWMX_TILE_EVENT   L"Local\\dwmx-tile-dirty-v1"
#endif
#define DWMX_TILE_MAGIC   0x454C4954u   // 'TILE'
#define DWMX_TILE_VERSION 1
#define DWMX_TILE_SLOTS   256

enum : DWORD {
    DWMXT_ARM       = 1,   // the next rect change before armUntil is animated, starting at `from`
    DWMXT_SLIDE     = 2,   // move the picture of the window (not the window) to slideTo, in px off its real place
    DWMXT_SLIDE_SET = 4,   // with SLIDE: first jump to slideFrom
    DWMXT_HOLD      = 8,   // with SLIDE: stay at slideFrom until the next command (at most 600 ms)
    DWMXT_CANCEL    = 16,  // drop everything, the window is shown where it really is
};

struct DwmxTileSlot {           // 80 bytes
    volatile LONG64 hwnd;       // 0 = unused
    volatile LONG seq;
    volatile LONG id;           // a new value = a new command
    ULONGLONG armUntil;         // GetTickCount64 time
    DWORD flags;                // DWMXT_*
    RECT from;                  // GetWindowRect before the move
    float slideFromX, slideFromY, slideToX, slideToY;
    float omega;                // spring speed, rad/s (4..80)
    float zeta;                 // damping ratio: 1 = no overshoot, lower = bouncier (0.3..1)
    float slideOmega, slideZeta;
    DWORD reserved;
};

struct DwmxTileShared {
    DWORD magic, version;
    volatile LONG enginePid;    // 0 = nobody animates: just place windows
    volatile LONG count;        // slots in use are 0..count-1
    DwmxTileSlot slots[DWMX_TILE_SLOTS];
};
static_assert(sizeof(DwmxTileSlot) == 80 && offsetof(DwmxTileSlot, from) == 28, "layout is shared with other languages");
