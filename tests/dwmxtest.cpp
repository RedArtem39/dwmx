// dwmxtest - exercises the API on a hidden-from-input test window.
// The window sits off-screen, never activates and ignores the mouse, so it cannot interfere with the desktop.
//   dwmxtest            set attributes, read them back, keep the window 3 s, reset
//   dwmxtest show       same, but place the window at 100,100 (still click-through, no activation) for 5 s
#include <windows.h>
#include <cstdio>
#include <cmath>
#include "../include/dwmx.h"

int wmain(int argc, wchar_t** argv) {
    bool show = argc > 1 && wcscmp(argv[1], L"show") == 0;
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"dwmxtest";
    wc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
    RegisterClassW(&wc);
    int x = show ? 100 : -4000, y = show ? 100 : -4000;
    HWND h = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_LAYERED | WS_EX_TOOLWINDOW, wc.lpszClassName, L"dwmx test",
                             WS_OVERLAPPEDWINDOW, x, y, 500, 320, nullptr, nullptr, wc.hInstance, nullptr);
    SetLayeredWindowAttributes(h, 0, 255, LWA_ALPHA);
    ShowWindow(h, SW_SHOWNOACTIVATE);

    DWORD ver = 0;
    HRESULT hr = DwmxIsEngineRunning(&ver);
    wprintf(L"engine: %s (protocol %lu)\n", hr == S_OK ? L"running" : L"not running", ver);
    if (hr != S_OK) return 1;
    wprintf(L"hwnd %p\n", h);

    float r = 24;
    DWORD c = 0xFFFF4060, ci = 0x80406080;
    DWMX_SHADOW sh{ 40, 8, 0.6f, 0.2f };
    int fails = 0;
    auto check = [&](const wchar_t* what, HRESULT got) { wprintf(L"  %-28s %08lX\n", what, got); if (FAILED(got)) fails++; };
    check(L"set CORNER_RADIUS", DwmxSetWindowAttribute(h, DWMXWA_CORNER_RADIUS, &r, sizeof r));
    check(L"set BORDER_COLOR", DwmxSetWindowAttribute(h, DWMXWA_BORDER_COLOR, &c, sizeof c));
    check(L"set BORDER_COLOR_INACTIVE", DwmxSetWindowAttribute(h, DWMXWA_BORDER_COLOR_INACTIVE, &ci, sizeof ci));
    check(L"set SHADOW", DwmxSetWindowAttribute(h, DWMXWA_SHADOW, &sh, sizeof sh));
    HRESULT bad = DwmxSetWindowAttribute(h, DWMXWA_CORNER_RADIUS, &r, 2);
    wprintf(L"  %-28s %08lX (expect 80070057)\n", L"wrong size", bad);
    if (bad != E_INVALIDARG) fails++;
    float rr = 0;
    check(L"get CORNER_RADIUS", DwmxGetWindowAttribute(h, DWMXWA_CORNER_RADIUS, &rr, sizeof rr));
    if (rr != r) { wprintf(L"  readback %f != %f\n", rr, r); fails++; }

    DWORD until = GetTickCount() + (show ? 5000 : 3000);
    MSG m;
    while (GetTickCount() < until) {
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
        Sleep(10);
    }
    check(L"reset", DwmxResetWindow(h));
    Sleep(500);
    DestroyWindow(h);
    wprintf(fails ? L"FAILED (%d)\n" : L"OK\n", fails);
    return fails ? 1 : 0;
}
