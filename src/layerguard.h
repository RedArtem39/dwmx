// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <windows.h>

// dwmcore ends dwm.exe (E_INVALIDARG fail-fast) when asked for an off-screen layer without an area. Seen on 2026-12-24
// with window transforms and close animations running together. The guard makes such a layer 1 px and notes who asked.
using LayerGuardHook = bool (*)(void* target, void* detour, void** original, const wchar_t* name);
bool LayerGuardStart(void* pushOffScreenRenderingLayer, LayerGuardHook hook);
void LayerGuardTick();   // engine worker thread: logs what was caught
