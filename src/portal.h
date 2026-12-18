// SPDX-License-Identifier: GPL-2.0-or-later
// [animations] close = portal. The engine (inside dwm.exe) pulls the closing window into a point and leaves a request here;
// the portal itself is drawn by an ordinary process (dwmxd portal), so nothing it does can hurt DWM.
#pragma once
#include <windows.h>

#define DWMX_PORTAL_SECTION L"Local\\dwmx-portal-v1"         // created by the engine: its existence = the engine knows portals
#define DWMX_PORTAL_EVENT   L"Local\\dwmx-portal-request-v1"
#define DWMX_PORTAL_HOST    L"Local\\dwmx-portal-host-v1"    // mutex held by the drawing process

struct PortalRequest {
    LONG64 t0;                 // QueryPerformanceCounter when the window started to close
    RECT window;               // screen pixels
    DWORD pull, hold;          // ms: the window falls in; the portal stays after that
    DWORD color;               // 0xRRGGBB
    DWORD pad;
};
struct PortalShared {
    volatile LONG head;        // requests ever written; the newest is q[(head - 1) % 16]
    LONG pad;
    PortalRequest q[16];
};

constexpr DWORD kPortalHold = 2000, kPortalColor = 0x4F8DFF;

int PortalHost(bool always);   // runs until close = portal is switched off, or for good
bool PortalWanted();           // dwmx.ini says close = portal
