// SPDX-License-Identifier: GPL-2.0-or-later
// The layer guard on a stand-in function, and MinHook on a private copy of dwmcore.dll (mapped, never run).
//   guardtest <dwmcore.dll> <rva of PushOffScreenRenderingLayer, hex>
#include "../src/layerguard.h"
#include "../third_party/minhook/include/MinHook.h"
#include <cstdarg>
#include <cstdio>
#include <cmath>
static int g_lines;
void Log(const wchar_t* f, ...) { va_list a; va_start(a, f); vwprintf(f, a); va_end(a); wprintf(L"\n"); g_lines++; }
static float g_w, g_h; static int g_calls;
__declspec(noinline) HRESULT __fastcall Real(void* c, const void* n, const float* s, UINT a, UINT b, void** out) {
    g_w = s[0]; g_h = s[1]; g_calls++;
    if (!(g_w > 0) || !(g_h > 0) || c != (void*)1 || n != (void*)2 || a != 4 || b != 5) return E_INVALIDARG;
    *out = (void*)6; return S_OK;
}
static bool Hook(void* t, void* d, void** o, const wchar_t*) { return MH_CreateHook(t, d, o) == MH_OK && MH_EnableHook(t) == MH_OK; }
int wmain(int argc, wchar_t** argv) {
    int bad = 0; MH_Initialize();
    if (!LayerGuardStart((void*)Real, Hook)) return 1;
    HRESULT(__fastcall* volatile f)(void*, const void*, const float*, UINT, UINT, void**) = Real;
    const float t[][4] = { { 300, 200, 300, 200 }, { 0, 200, 1, 200 }, { 300, 0, 300, 1 }, { 0, 0, 1, 1 }, { -5, 7, 1, 7 }, { NAN, 7, 1, 7 }, { .25f, .5f, .25f, .5f } };
    for (auto& c : t) { void* out = nullptr; float in[2] = { c[0], c[1] }; HRESULT hr = f((void*)1, (void*)2, in, 4, 5, &out);
        if (FAILED(hr) || out != (void*)6 || g_w != c[2] || g_h != c[3]) { bad++; printf("FAIL %g x %g -> %g x %g hr %08lX\n", c[0], c[1], g_w, g_h, hr); } }
    LayerGuardTick(); if (g_lines < 2) bad++; int n = g_lines; LayerGuardTick(); if (g_lines != n) bad++;
    if (argc > 2) {
        char* m = (char*)LoadLibraryExW(argv[1], nullptr, DONT_RESOLVE_DLL_REFERENCES); void* p = m + wcstoull(argv[2], nullptr, 16); void* tr = nullptr;
        MH_STATUS st = m ? MH_CreateHook(p, (void*)Real, &tr) : MH_ERROR_MODULE_NOT_FOUND; if (st == MH_OK) st = MH_EnableHook(p);
        printf("dwmcore: %s, trampoline:", MH_StatusToString(st)); if (tr) for (int i = 0; i < 20; i++) printf(" %02x", ((unsigned char*)tr)[i]); printf("\n");
        if (st != MH_OK || MH_DisableHook(p) != MH_OK) bad++;
    }
    printf(bad ? "%d FAILED\n" : "all passed\n", bad); return bad != 0;
}
