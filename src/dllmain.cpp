// SPDX-License-Identifier: GPL-2.0-or-later
#include "engine.h"
#include <cwchar>

static HMODULE g_self;

static DWORD WINAPI StartThread(void*) {
    EngineStart(g_self);
    return 0;
}

BOOL APIENTRY DllMain(HMODULE m, DWORD reason, void*) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = m;
        DisableThreadLibraryCalls(m);
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        const wchar_t* name = wcsrchr(exe, L'\\');
        // In dwm.exe this dll is the engine; everywhere else it only serves the API.
        if (name && _wcsicmp(name + 1, L"dwm.exe") == 0) {
            if (HANDLE t = CreateThread(nullptr, 0, StartThread, nullptr, 0, nullptr)) CloseHandle(t);
        }
    }
    return TRUE;
}
