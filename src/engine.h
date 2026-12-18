// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <windows.h>

// Starts the engine when dwmx.dll is loaded into dwm.exe. Runs on its own thread, not under the loader lock.
bool EngineStart(HMODULE self);
