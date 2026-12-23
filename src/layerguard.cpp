// SPDX-License-Identifier: GPL-2.0-or-later
// On dwmcore's render path: no locks, no logging, no waiting here. In the normal case it is two comparisons.
#include "layerguard.h"

void Log(const wchar_t* fmt, ...);   // engine.cpp

namespace {
struct Size { float w, h; };
// CDrawingContext::PushOffScreenRenderingLayer(this, debug name, size, dpi, usage, out bitmap)
using Push_t = HRESULT(__fastcall*)(void* ctx, const void* name, const Size* size, UINT a4, UINT a5, void** out);
Push_t o_Push;

constexpr int DEPTH = 10;
volatile LONG g_caught, g_noted;     // g_noted: 0 free, 1 being written, 2 ready for the log
void* g_stack[DEPTH];
Size g_size;

HRESULT __fastcall Hk_Push(void* ctx, const void* name, const Size* size, UINT a4, UINT a5, void** out) {
    if (size->w > 0 && size->h > 0) return o_Push(ctx, name, size, a4, a5, out);
    // Not greater than zero: zero, negative or NaN.
    InterlockedIncrement(&g_caught);
    if (InterlockedCompareExchange(&g_noted, 1, 0) == 0) {
        g_size = *size;
        for (void*& p : g_stack) p = nullptr;
        RtlCaptureStackBackTrace(1, DEPTH, g_stack, nullptr);
        InterlockedExchange(&g_noted, 2);
    }
    Size fixed{ size->w > 0 ? size->w : 1, size->h > 0 ? size->h : 1 };
    return o_Push(ctx, name, &fixed, a4, a5, out);
}
} // namespace

bool LayerGuardStart(void* push, LayerGuardHook hook) {
    return push && hook(push, (void*)Hk_Push, (void**)&o_Push, L"PushOffScreenRenderingLayer");
}

void LayerGuardTick() {
    if (g_noted != 2) return;
    LONG n = InterlockedExchange(&g_caught, 0);
    Log(L"layer guard: %ld empty layers, first %g x %g, asked by:", n, g_size.w, g_size.h);
    for (void* p : g_stack) {
        HMODULE m = nullptr;
        if (!p || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)p, &m)) continue;
        wchar_t path[MAX_PATH]; GetModuleFileNameW(m, path, MAX_PATH);
        const wchar_t* name = wcsrchr(path, L'\\');
        Log(L"  %s+%llx", name ? name + 1 : path, (ULONGLONG)((char*)p - (char*)m));
    }
    InterlockedExchange(&g_noted, 0);
}
