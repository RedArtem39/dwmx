// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <windows.h>

struct TileSyms {
    void* TlwOnOffsetUpdated;       // CTopLevelWindow::OnOffsetUpdated
    void* TlwOnWindowSizeUpdated;   // CTopLevelWindow::OnWindowSizeUpdated
    void* TlwOnGlobalTimeUpdated;   // CTopLevelWindow::OnGlobalTimeUpdated
    void* OnWindowDataDestroyed;    // CWindowList::OnWindowDataDestroyed
    void* RegisterGlobalTime;
    void* UnregisterGlobalTime;
    void* PostStartAnimations;      // CDesktopManager::PostStartAnimations: wakes the frame loop, only posts a message
    void* CreateMatrixTransformProxy;
    void* MatrixTransformUpdate;
    void* SetTransform;
    void* FindWindowDataByHwnd;
    void* Release;
    void** DesktopManagerInstance;
    CRITICAL_SECTION* DwmLock;
};

using TileHook = bool (*)(void* target, void* detour, void** orig, const wchar_t* name);
bool TileStart(const TileSyms& syms, SECURITY_ATTRIBUTES* sa, TileHook hook);
HANDLE TileEvent();                 // signalled when the window manager wrote commands; may be null
void TileKick();                    // picks them up; engine worker thread
void TileStop();                    // hooks still active
