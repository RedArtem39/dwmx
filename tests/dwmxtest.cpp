// dwmxtest - exercises the API on a hidden-from-input test window.
// The window sits off-screen, never activates and ignores the mouse, so it cannot interfere with the desktop.
//   dwmxtest            set attributes, read them back, keep the window 3 s, reset
//   dwmxtest show       same, but place the window at 100,100 (still click-through, no activation) for 5 s
#include <windows.h>
#include <cstdio>
#include <cmath>
#include <dwmapi.h>
#include "../include/dwmx.h"

static LRESULT CALLBACK GlassProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {   // black = transparent where the frame is extended: the backdrop shows through
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        FillRect(dc, &ps.rcPaint, (HBRUSH)GetStockObject(BLACK_BRUSH));
        EndPaint(h, &ps); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// dwmxtest glass [stock]: a click-through, non-activating window with the whole client area as backdrop.
static int Glass(bool stock, bool layered, int x, int y) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = GlassProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"dwmxglass";
    RegisterClassW(&wc);
    // Off-screen by default: DWM still builds the window's visuals, and nothing can click it.
    DWORD ex = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | (layered ? WS_EX_TRANSPARENT | WS_EX_LAYERED : 0);
    HWND h = CreateWindowExW(ex, wc.lpszClassName, L"dwmx glass", WS_OVERLAPPEDWINDOW, x, y, 620, 420, nullptr, nullptr, wc.hInstance, nullptr);
    if (layered) SetLayeredWindowAttributes(h, 0, 255, LWA_ALPHA);
    BOOL dark = TRUE; DwmSetWindowAttribute(h, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof dark);
    int sbt = 3; DwmSetWindowAttribute(h, 38 /*DWMWA_SYSTEMBACKDROP_TYPE*/, &sbt, sizeof sbt);
    MARGINS mg{ -1, -1, -1, -1 }; DwmExtendFrameIntoClientArea(h, &mg);
    if (!stock) {
        DWMX_BACKDROP b{ DWMXBD_GLASS, 0, 0, DWMX_COLOR_DEFAULT, -1, -1 };
        wprintf(L"set BACKDROP %08lX\n", DwmxSetWindowAttribute(h, DWMXWA_BACKDROP, &b, sizeof b));
    }
    ShowWindow(h, SW_SHOWNOACTIVATE);
    wprintf(L"hwnd %p\n", h);
    DWORD until = GetTickCount() + 3000;
    MSG m;
    while (GetTickCount() < until) { while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m); Sleep(10); }
    DestroyWindow(h);
    return 0;
}

// dwmxtest demo: an ordinary window for looking at the material. G = toggle dwmx glass / stock acrylic, Esc = close.
static bool g_demoGlass = true;
static void DemoApply(HWND h) {
    DWMX_BACKDROP b{ g_demoGlass ? (DWORD)DWMXBD_GLASS : (DWORD)DWMXBD_DEFAULT, 0, 0, DWMX_COLOR_DEFAULT, -1, -1 };
    DwmxSetWindowAttribute(h, DWMXWA_BACKDROP, &b, sizeof b);
    SetWindowTextW(h, g_demoGlass ? L"dwmx glass  (G = stock acrylic)" : L"stock acrylic  (G = dwmx glass)");
}
static LRESULT CALLBACK DemoProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_KEYDOWN:
        if (w == 'G') { g_demoGlass = !g_demoGlass; DemoApply(h); InvalidateRect(h, nullptr, TRUE); }
        if (w == VK_ESCAPE) DestroyWindow(h);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        FillRect(dc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
        EndPaint(h, &ps); return 0;
    }
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
static int Demo() {
    WNDCLASSW wc{};
    wc.lpfnWndProc = DemoProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"dwmxdemo";
    RegisterClassW(&wc);
    HWND h = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 760, 480, nullptr, nullptr, wc.hInstance, nullptr);
    BOOL dark = TRUE; DwmSetWindowAttribute(h, 20, &dark, sizeof dark);
    int sbt = 3; DwmSetWindowAttribute(h, 38, &sbt, sizeof sbt);
    MARGINS mg{ -1, -1, -1, -1 }; DwmExtendFrameIntoClientArea(h, &mg);
    if (DwmxIsEngineRunning(nullptr) != S_OK) MessageBoxW(h, L"dwmx engine is not running", L"dwmx", MB_ICONWARNING);
    DemoApply(h);
    ShowWindow(h, SW_SHOW);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    return 0;
}

// dwmxtest anim [x y]: show, minimize, restore, maximize, restore, close a non-activating window (off-screen by default).
static int Anim(int x, int y) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hbrBackground = (HBRUSH)GetStockObject(GRAY_BRUSH);
    wc.lpszClassName = L"dwmxanim";
    RegisterClassW(&wc);
    HWND h = CreateWindowExW(WS_EX_NOACTIVATE, wc.lpszClassName, L"dwmx anim", WS_OVERLAPPEDWINDOW, x, y, 600, 400, nullptr, nullptr, wc.hInstance, nullptr);
    auto pump = [](DWORD ms) { DWORD until = GetTickCount() + ms; MSG m; while (GetTickCount() < until) { while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m); Sleep(5); } };
    const struct { int cmd; const wchar_t* name; } steps[] = { { SW_SHOWNOACTIVATE, L"show" }, { SW_SHOWMINNOACTIVE, L"minimize" }, { SW_SHOWNOACTIVATE, L"restore" } };
    for (auto& s : steps) { wprintf(L"%s\n", s.name); ShowWindow(h, s.cmd); pump(900); }
    wprintf(L"close\n");
    DestroyWindow(h);
    pump(600);
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    if (argc > 1 && wcscmp(argv[1], L"anim") == 0) return Anim(argc > 3 ? _wtoi(argv[2]) : -4000, argc > 3 ? _wtoi(argv[3]) : -4000);
    if (argc > 1 && wcscmp(argv[1], L"demo") == 0) return Demo();
    // dwmxtest glass [stock|glass] [layered] [x y]
    if (argc > 1 && wcscmp(argv[1], L"glass") == 0)
        return Glass(argc > 2 && wcscmp(argv[2], L"stock") == 0, argc > 3 && wcscmp(argv[3], L"layered") == 0,
                     argc > 5 ? _wtoi(argv[4]) : -4000, argc > 5 ? _wtoi(argv[5]) : -4000);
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
