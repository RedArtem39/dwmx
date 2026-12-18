// SPDX-License-Identifier: GPL-2.0-or-later
// symdump <module.dll> [mask]  - lists symbols (RVA, size, name) via Microsoft symbol server.
#include <windows.h>
#include <dbghelp.h>
#include <cstdio>
static DWORD64 g_base;
static BOOL CALLBACK cb(PSYMBOL_INFOW s, ULONG, PVOID) {
    wprintf(L"%08llx %6lu %s\n", s->Address - g_base, s->Size, s->Name);
    return TRUE;
}
int wmain(int argc, wchar_t** argv) {
    if (argc < 2) return 1;
    HANDLE h = GetCurrentProcess();
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_FAVOR_COMPRESSED);
    wchar_t path[MAX_PATH*2];
    GetEnvironmentVariableW(L"LOCALAPPDATA", path, MAX_PATH);
    wchar_t sp[MAX_PATH*3];
    swprintf(sp, MAX_PATH*3, L"srv*%s\\dwmx\\symbols*https://msdl.microsoft.com/download/symbols", path);
    if (!SymInitializeW(h, sp, FALSE)) { wprintf(L"init %lu\n", GetLastError()); return 2; }
    g_base = SymLoadModuleExW(h, nullptr, argv[1], nullptr, 0x10000000, 0, nullptr, 0);
    if (!g_base) { wprintf(L"load %lu\n", GetLastError()); return 3; }
    IMAGEHLP_MODULEW64 mi{ sizeof(mi) };
    SymGetModuleInfoW64(h, g_base, &mi);
    fwprintf(stderr, L"symtype=%d pdb=%s\n", mi.SymType, mi.LoadedPdbName);
    SymEnumSymbolsW(h, g_base, argc > 2 ? argv[2] : L"*", cb, nullptr);
    return 0;
}
