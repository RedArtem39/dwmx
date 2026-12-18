// SPDX-License-Identifier: GPL-2.0-or-later
#include <thread>
#include <vector>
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

// dwmxtest animshot: show, then minimize a visible topmost window; reads real composed frames (DXGI desktop
// duplication) and prints how much of the window's magenta is on screen per frame.
#include <d3d11.h>
#include <dxgi1_2.h>
struct Dup {
    ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr; IDXGIOutputDuplication* dup = nullptr; ID3D11Texture2D* staging = nullptr;
    int ox = 0, oy = 0;
    bool Init() {
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) return false;
        IDXGIDevice* dd; dev->QueryInterface(&dd); IDXGIAdapter* ad; dd->GetAdapter(&ad); IDXGIOutput* out; if (FAILED(ad->EnumOutputs(0, &out))) return false;
        DXGI_OUTPUT_DESC od; out->GetDesc(&od); ox = od.DesktopCoordinates.left; oy = od.DesktopCoordinates.top;
        IDXGIOutput1* o1; out->QueryInterface(&o1);
        return SUCCEEDED(o1->DuplicateOutput(dev, &dup));
    }
    // Bounding box of magenta pixels over the whole output (step 4 px); returns pixel count, -1 = no new frame.
    RECT box{};
    int topW = 0, botW = 0;
    const wchar_t* dumpPath = nullptr;
    std::vector<BYTE> last; UINT lastPitch = 0;
    int Luma(int x, int y) { if (last.empty()) return -1; const BYTE* p = &last[y * lastPitch + x * 4]; return (p[0] + p[1] * 2 + p[2]) / 4; }   // set to write this frame as a half-size BMP
    void Dump(const D3D11_MAPPED_SUBRESOURCE& m, const D3D11_TEXTURE2D_DESC& d) {
        int w = d.Width / 2, h = d.Height / 2, stride = (w * 3 + 3) & ~3;
        std::vector<BYTE> px(stride * h);
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            const BYTE* s = (const BYTE*)m.pData + (d.Height - 1 - y * 2) * m.RowPitch + x * 2 * 4;
            BYTE* o = &px[y * stride + x * 3]; o[0] = s[0]; o[1] = s[1]; o[2] = s[2];
        }
        BITMAPFILEHEADER fh{ 0x4D42, (DWORD)(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) + px.size()), 0, 0, sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) };
        BITMAPINFOHEADER ih{ sizeof(ih), w, h, 1, 24 };
        FILE* f; if (_wfopen_s(&f, dumpPath, L"wb") == 0) { fwrite(&fh, sizeof fh, 1, f); fwrite(&ih, sizeof ih, 1, f); fwrite(px.data(), 1, px.size(), f); fclose(f); }
        dumpPath = nullptr;
    }   // magenta width on the first and last row of the box
    int Frame(int, int, int) {
        DXGI_OUTDUPL_FRAME_INFO fi; IDXGIResource* res;
        if (FAILED(dup->AcquireNextFrame(20, &fi, &res))) return -1;
        ID3D11Texture2D* tex; res->QueryInterface(&tex);
        if (!staging) { D3D11_TEXTURE2D_DESC d; tex->GetDesc(&d); d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0; dev->CreateTexture2D(&d, nullptr, &staging); }
        ctx->CopyResource(staging, tex);
        D3D11_MAPPED_SUBRESOURCE m; int n = 0;
        if (SUCCEEDED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m))) {
            D3D11_TEXTURE2D_DESC d; staging->GetDesc(&d);
            box = { 1 << 30, 1 << 30, -1, -1 };
            topW = botW = 0;
            for (UINT y = 0; y < d.Height; y += 4) {
                auto row = (const BYTE*)m.pData + y * m.RowPitch;
                int rowN = 0;
                for (UINT x = 0; x < d.Width; x += 4) {
                    const BYTE* p = row + x * 4;
                    if (p[2] > 200 && p[1] < 60 && p[0] > 200) {
                        n++; rowN++;
                        box.left = min(box.left, (LONG)x); box.top = min(box.top, (LONG)y); box.right = max(box.right, (LONG)x); box.bottom = max(box.bottom, (LONG)y);
                    }
                }
                if (rowN) { if (!topW) topW = rowN * 4; botW = rowN * 4; }
            }
            if (dumpPath) Dump(m, d);
            last.assign((const BYTE*)m.pData, (const BYTE*)m.pData + m.RowPitch * d.Height); lastPitch = m.RowPitch;
            ctx->Unmap(staging, 0);
        }
        tex->Release(); res->Release(); dup->ReleaseFrame();
        return n;
    }
};

// dwmxtest drag: keyboard move (SC_MOVE + arrow keys) of an off-to-the-side window; the mouse is never touched.
static int Drag() {
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hbrBackground = CreateSolidBrush(RGB(255, 0, 255));
    wc.lpszClassName = L"dwmxdrag";
    RegisterClassW(&wc);
    HWND h = CreateWindowExW(WS_EX_TOPMOST, wc.lpszClassName, L"dwmx drag", WS_OVERLAPPEDWINDOW, 980, 520, 600, 400, nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(h, SW_SHOWNOACTIVATE);
    Sleep(400);
    DWORD tid = GetWindowThreadProcessId(h, nullptr);
    std::thread keys([&] {
        Sleep(300);
        for (int i = 0; i < 40; i++) { PostThreadMessageW(tid, WM_KEYDOWN, VK_LEFT, 0); PostMessageW(h, WM_KEYDOWN, VK_LEFT, 0); Sleep(15); }
        Sleep(300);
        PostMessageW(h, WM_KEYDOWN, VK_RETURN, 0); PostThreadMessageW(tid, WM_KEYDOWN, VK_RETURN, 0);
    });
    PostMessageW(h, WM_SYSCOMMAND, SC_MOVE, 0);
    DWORD end = GetTickCount() + 3000;
    while (GetTickCount() < end) { MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); } Sleep(5); }
    keys.join();
    RECT r; GetWindowRect(h, &r); wprintf(L"window now at %d,%d\n", r.left, r.top);
    DestroyWindow(h);
    return 0;
}

// dwmxtest shadow: a white backdrop window and a dark test window on top of it; prints the brightness profile
// of the composed screen to the right of the test window (real DWM output, DXGI duplication).
static int ShadowProbe() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hbrBackground = CreateSolidBrush(RGB(255, 255, 255));
    wc.lpszClassName = L"dwmxshadowbg";
    RegisterClassW(&wc);
    wc.hbrBackground = CreateSolidBrush(RGB(30, 30, 30));
    wc.lpszClassName = L"dwmxshadowfg";
    RegisterClassW(&wc);
    HWND bg = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"dwmxshadowbg", L"", WS_POPUP, 700, 300, 900, 700, nullptr, nullptr, wc.hInstance, nullptr);
    HWND fg = CreateWindowExW(WS_EX_TOPMOST, L"dwmxshadowfg", L"dwmx shadow", WS_OVERLAPPEDWINDOW, 850, 400, 500, 400, nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(bg, SW_SHOWNOACTIVATE);
    ShowWindow(fg, SW_SHOWNOACTIVATE);
    auto pump = [](DWORD ms) { DWORD end = GetTickCount() + ms; while (GetTickCount() < end) { MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m); Sleep(10); } };
    pump(900);
    if (GetEnvironmentVariableW(L"DWMX_GENIE_FIRST", nullptr, 0)) { ShowWindow(fg, SW_SHOWMINNOACTIVE); pump(900); ShowWindow(fg, SW_SHOWNOACTIVATE); pump(1200); }
    RECT fb; DwmGetWindowAttribute(fg, DWMWA_EXTENDED_FRAME_BOUNDS, &fb, sizeof fb);
    Dup dup; if (!dup.Init()) return 1;
    int n = -1; for (int i = 0; i < 50 && n < 0; i++) { InvalidateRect(bg, nullptr, TRUE); UpdateWindow(bg); n = dup.Frame(0, 0, 0); }
    wprintf(L"frame bounds %d,%d-%d,%d\n", fb.left, fb.top, fb.right, fb.bottom);
    int y = (fb.top + fb.bottom) / 2;
    wprintf(L"right of window, y=%d:", y);
    for (int x = fb.right - 2; x < fb.right + 40; x++) wprintf(L" %d", dup.Luma(x, y));
    wprintf(L"\n");
    DestroyWindow(fg); DestroyWindow(bg);
    return 0;
}

// dwmxtest wobble: an acrylic window over a striped backdrop is "dragged" with SetWindowPos while it carries the
// dwmx.testdrag property (the engine treats that as a move-size drag; the mouse is never touched). Prints, per
// phase, how much of the stripes shows sharp through the window (blur) and the shadow profile to its right.
static int g_flip = -1;   // DWMX_WOBBLE_FLIP: the backdrop is solid red (0) / blue (1), switched during the drag
static LRESULT CALLBACK StripeProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT && g_flip >= 0) {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        HBRUSH b = CreateSolidBrush(g_flip ? RGB(30, 60, 230) : RGB(230, 40, 30)); FillRect(dc, &rc, b); DeleteObject(b);
        EndPaint(h, &ps); return 0;
    }
    if (m == WM_PAINT) {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        FillRect(dc, &rc, (HBRUSH)GetStockObject(WHITE_BRUSH));
        for (int x = 40; x < 640; x += 16) { RECT s{ x, 40, x + 8, 560 }; FillRect(dc, &s, (HBRUSH)GetStockObject(BLACK_BRUSH)); }
        EndPaint(h, &ps); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
static LRESULT CALLBACK CheckerProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        HBRUSH a = CreateSolidBrush(RGB(220, 60, 40)), b = CreateSolidBrush(RGB(40, 120, 220));
        for (int y = 0; y < rc.bottom; y += 40) for (int x = 0; x < rc.right; x += 40) { RECT c{ x, y, x + 40, y + 40 }; FillRect(dc, &c, ((x + y) / 40) & 1 ? a : b); }
        DeleteObject(a); DeleteObject(b);
        EndPaint(h, &ps); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
static int WobbleShot() {
    bool opaque = GetEnvironmentVariableW(L"DWMX_WOBBLE_OPAQUE", nullptr, 0) > 0;
    bool flip = GetEnvironmentVariableW(L"DWMX_WOBBLE_FLIP", nullptr, 0) > 0;
    if (flip) g_flip = 0;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = StripeProc; wc.lpszClassName = L"dwmxstripes"; RegisterClassW(&wc);
    wc.lpfnWndProc = opaque ? CheckerProc : GlassProc; wc.lpszClassName = L"dwmxwobble"; RegisterClassW(&wc);
    HWND bg = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"dwmxstripes", L"", WS_POPUP, 600, 250, 1000, 650, nullptr, nullptr, wc.hInstance, nullptr);
    HWND fg = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, L"dwmxwobble", L"dwmx wobble", WS_OVERLAPPEDWINDOW, 660, 320, 460, 360, nullptr, nullptr, wc.hInstance, nullptr);
    BOOL dark = TRUE; DwmSetWindowAttribute(fg, 20, &dark, sizeof dark);
    bool plain = GetEnvironmentVariableW(L"DWMX_WOBBLE_PLAIN", nullptr, 0) > 0;   // no material: an ordinary window
    int sbt = 3; if (!plain) DwmSetWindowAttribute(fg, 38, &sbt, sizeof sbt);
    MARGINS mg{ -1, -1, -1, -1 }; if (!opaque) DwmExtendFrameIntoClientArea(fg, &mg);
    // DWMX_WOBBLE_HWND: test an existing window of another program (its own acrylic) instead of ours.
    wchar_t ext[32]{}; GetEnvironmentVariableW(L"DWMX_WOBBLE_HWND", ext, 32);
    if (HWND e = (HWND)(INT_PTR)_wtoi64(ext); e && IsWindow(e)) {
        DestroyWindow(fg); fg = e;
        ShowWindow(bg, SW_SHOWNOACTIVATE);
        SetWindowPos(fg, HWND_TOPMOST, 660, 320, 560, 400, SWP_NOACTIVATE);
    }
    ShowWindow(bg, SW_SHOWNOACTIVATE); ShowWindow(fg, SW_SHOWNOACTIVATE);
    auto pump = [](DWORD ms) { DWORD end = GetTickCount() + ms; while (GetTickCount() < end) { MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m); Sleep(2); } };
    // Another program's window may take its place late: measure only once it is really above the backdrop.
    auto above = [&] { for (HWND h = GetWindow(fg, GW_HWNDNEXT); h; h = GetWindow(h, GW_HWNDNEXT)) if (h == bg) return true; return false; };
    for (int i = 0; i < 20 && !above(); i++) { SetWindowPos(fg, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); pump(50); }
    if (!above()) { wprintf(L"INVALID: the window stays below the backdrop\n"); DestroyWindow(bg); return 1; }
    pump(1000);
    Dup dup; if (!dup.Init()) return 1;
    wchar_t dumpDir[MAX_PATH]{}; bool dump = GetEnvironmentVariableW(L"DWMX_DUMP", dumpDir, MAX_PATH) > 0;
    wchar_t dumpFile[MAX_PATH];
    DWORD t0 = GetTickCount();
    auto state = [&](const wchar_t* phase) {   // anything that makes the numbers of this run meaningless
        DWORD cloaked = 0; DwmGetWindowAttribute(fg, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
        if (above() && !cloaked && !IsIconic(fg) && IsWindowVisible(fg)) return;
        wchar_t cls[64]{}; GetClassNameW(GetForegroundWindow(), cls, 64);
        wprintf(L"  INVALID at %s: above backdrop %d, cloaked %lu, minimized %d, visible %d, topmost %d, foreground %s\n", phase, above(), cloaked,
                IsIconic(fg), IsWindowVisible(fg), (GetWindowLongW(fg, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0, cls);
    };
    auto measure = [&](const wchar_t* phase) {
        int n = -1; for (int i = 0; i < 100 && n < 0; i++) { MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m); n = dup.Frame(0, 0, 0); }
        state(phase);
        if (dump) { swprintf_s(dumpFile, L"%s\\w_%s_%05lu.bmp", dumpDir, phase, GetTickCount() - t0); dup.dumpPath = dumpFile; n = -1; for (int i = 0; i < 100 && n < 0; i++) n = dup.Frame(0, 0, 0); }
        RECT fb; DwmGetWindowAttribute(fg, DWMWA_EXTENDED_FRAME_BOUNDS, &fb, sizeof fb);
        // Stripe contrast through the window: max-min luma along a row in the window's middle.
        int y = opaque ? fb.top + 12 : (fb.top + fb.bottom) / 2, lo = 255, hi = 0;
        for (int x = fb.left + 60; x < fb.left + 200; x++) { int v = dup.Luma(x - dup.ox, y - dup.oy); lo = min(lo, v); hi = max(hi, v); }
        wprintf(L"%-7s %5lu ms  stripes through window: %3d  shadow right:", phase, GetTickCount() - t0, hi - lo);
        int sy = fb.top + 40;
        for (int x = fb.right - 2; x < fb.right + 24; x += 2) wprintf(L" %d", dup.Luma(x - dup.ox, sy - dup.oy));
        if (opaque) {   // where the checker content starts, relative to the frame (content alignment)
            auto isC = [&](int x, int y) { const BYTE* q = &dup.last[(y - dup.oy) * dup.lastPitch + (x - dup.ox) * 4]; return (q[2] > 150 && q[1] < 110) || (q[0] > 150 && q[2] < 110); };
            int cx = (fb.left + fb.right) / 2, cy = (fb.top + fb.bottom) / 2, top = -1, left = -1;
            for (int yy = fb.top - 20; yy < cy; yy++) if (isC(cx, yy)) { top = yy - fb.top; break; }
            for (int xx = fb.left - 20; xx < cx; xx++) if (isC(xx, cy)) { left = xx - fb.left; break; }
            wprintf(L"        content starts at +%d,+%d from frame\n", left, top);
        }
    };
    // DWMX_WOBBLE_FLIP: composed frames between the backdrop changing colour on screen and the glass following it.
    auto flipLag = [&](const wchar_t* phase) {
        g_flip ^= 1; InvalidateRect(bg, nullptr, FALSE); UpdateWindow(bg);
        RECT fb; DwmGetWindowAttribute(fg, DWMWA_EXTENDED_FRAME_BOUNDS, &fb, sizeof fb);
        int shown = -1;
        DWORD end = GetTickCount() + 400;
        for (int f = 0; GetTickCount() < end;) {
            if (dup.Frame(0, 0, 0) < 0) continue;
            const BYTE* b = &dup.last[(870 - dup.oy) * dup.lastPitch + (1500 - dup.ox) * 4];
            const BYTE* q = &dup.last[((fb.top + fb.bottom) / 2 - dup.oy) * dup.lastPitch + ((fb.left + fb.right) / 2 - dup.ox) * 4];
            if (shown < 0 && (b[0] > b[2]) == (g_flip == 1)) shown = f;
            if (shown >= 0 && (q[0] > q[2]) == (g_flip == 1)) { wprintf(L"  step lag %s: %d frames\n", phase, f - shown); return; }
            f++;
        }
        wprintf(L"  step lag %s: did not follow\n", phase);
    };
    if (flip) { flipLag(L"still"); flipLag(L"still"); }
    measure(L"rest");
    SetPropW(fg, L"dwmx.testdrag", (HANDLE)1);
    RECT r; GetWindowRect(fg, &r);
    for (int i = 1; i <= 60; i++) {
        int sp = GetEnvironmentVariableW(L"DWMX_WOBBLE_FAST", nullptr, 0) ? 14 : 3;
        int dx = i <= 30 ? i * sp : (60 - i) * sp;
        bool moveFirst = GetEnvironmentVariableW(L"DWMX_WOBBLE_MOVERESIZE", nullptr, 0) && i <= 12;
        if (moveFirst) { SetWindowPos(fg, nullptr, r.left + i * 6, r.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE); pump(16); if (i == 12) { GetWindowRect(fg, &r); if (GetEnvironmentVariableW(L"DWMX_WOBBLE_RELEASE", nullptr, 0)) RemovePropW(fg, L"dwmx.testdrag"); } continue; }
        if (GetEnvironmentVariableW(L"DWMX_WOBBLE_RESIZE", nullptr, 0) || GetEnvironmentVariableW(L"DWMX_WOBBLE_MOVERESIZE", nullptr, 0)) {   // drag the left edge: offset and size change
            int g = i <= 30 ? i * 3 : (60 - i) * 3;
            SetWindowPos(fg, nullptr, r.left - g, r.top, r.right - r.left + g, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
            RedrawWindow(fg, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
            if (dup.Frame(0, 0, 0) >= 0) {
                RECT fb; DwmGetWindowAttribute(fg, DWMWA_EXTENDED_FRAME_BOUNDS, &fb, sizeof fb);
                int content = 0, total = 0;
                for (int y = fb.top + 40; y < fb.bottom - 10; y += 8) for (int x = fb.left + 10; x < fb.right - 10; x += 8) {
                    const BYTE* q = &dup.last[(y - dup.oy) * dup.lastPitch + (x - dup.ox) * 4];
                    content += (q[2] > 150 && q[1] < 110 && q[0] < 110) || (q[0] > 150 && q[2] < 110); total++;
                }
                if (content * 1000 / total < 900) wprintf(L"  resize step %d: content only %d/1000\n", i, content * 1000 / total);
            }
            continue;
        }
        SetWindowPos(fg, nullptr, r.left + dx, r.top + (i < 30 ? i : 60 - i), 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        pump(16);
        if (flip) {
            // Live backdrop check: the colour behind the window flips every 10 steps; through the glass the window's
            // middle must follow (R>B on red, B>R on blue). A frozen backdrop keeps the colour of the drag start.
            if (i % 10 == 0) flipLag(L"jelly");
            if (i % 10 == 6) {
                int n = -1; for (int k = 0; k < 100 && n < 0; k++) n = dup.Frame(0, 0, 0);
                RECT fb; DwmGetWindowAttribute(fg, DWMWA_EXTENDED_FRAME_BOUNDS, &fb, sizeof fb);
                const BYTE* q = &dup.last[((fb.top + fb.bottom) / 2 - dup.oy) * dup.lastPitch + ((fb.left + fb.right) / 2 - dup.ox) * 4];
                wprintf(L"  step %2d backdrop %-4s  glass R=%3d B=%3d  -> %s\n", i, g_flip ? L"blue" : L"red", q[2], q[0],
                        (q[2] > q[0]) == !g_flip ? L"live" : L"FROZEN");
            }
        }
        if (i % 15 == 0) measure(L"drag");
    }
    pump(300); measure(L"hold");
    RemovePropW(fg, L"dwmx.testdrag");
    SetWindowPos(fg, nullptr, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    if (GetEnvironmentVariableW(L"DWMX_WOBBLE_FRAMES", nullptr, 0)) {
        // Every composed frame for 3 s: how much of the window rect shows the checker (content), the stripes
        // backdrop (window missing), and the mean luma (opacity changes).
        RECT fb; DwmGetWindowAttribute(fg, DWMWA_EXTENDED_FRAME_BOUNDS, &fb, sizeof fb);
        DWORD tEnd = GetTickCount() + 3000, tRel = GetTickCount();
        int prevC = -1;
        while (GetTickCount() < tEnd) {
            MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
            if (dup.Frame(0, 0, 0) < 0) continue;
            int content = 0, bw = 0, total = 0; long sum = 0;
            for (int y = fb.top + 40; y < fb.bottom - 10; y += 6) for (int x = fb.left + 10; x < fb.right - 10; x += 6) {
                const BYTE* q = &dup.last[(y - dup.oy) * dup.lastPitch + (x - dup.ox) * 4];
                bool red = q[2] > 150 && q[1] < 110 && q[0] < 110, blue = q[0] > 150 && q[2] < 110;
                bool grey = abs(q[0] - q[1]) < 12 && abs(q[1] - q[2]) < 12;
                content += red || blue; bw += grey; total++; sum += (q[0] + q[1] * 2 + q[2]) / 4;
            }
            int c = content * 1000 / total;
            static bool told; if (!told && !above()) { told = true; state(L"frames"); }
            {   // exact content edges: first coloured pixel scanning down the centre column / right along the middle row
                auto isC = [&](int x, int y) { const BYTE* q = &dup.last[(y - dup.oy) * dup.lastPitch + (x - dup.ox) * 4]; return (q[2] > 150 && q[1] < 110) || (q[0] > 150 && q[2] < 110); };
                int cx = (fb.left + fb.right) / 2, cy = (fb.top + fb.bottom) / 2, top = -99, left = -99;
                for (int yy = fb.top - 20; yy < cy; yy++) if (isC(cx, yy)) { top = yy - fb.top; break; }
                for (int xx = fb.left - 20; xx < cx; xx++) if (isC(xx, cy)) { left = xx - fb.left; break; }
                static int pt = -1000, pl = -1000;
                if (top != pt || left != pl) wprintf(L"  f %4lu ms edge %d,%d\n", GetTickCount() - tRel, left, top);
                pt = top; pl = left;
            }
            // Top and left edge of the content (first checker pixel down the middle column / along the middle row).
            int cx = (fb.left + fb.right) / 2, cy = (fb.top + fb.bottom) / 2, topY = -1, leftX = -1;
            auto isC = [&](int x, int y) { const BYTE* q = &dup.last[(y - dup.oy) * dup.lastPitch + (x - dup.ox) * 4]; return (q[2] > 150 && q[1] < 110 && q[0] < 110) || (q[0] > 150 && q[2] < 110); };
            for (int y = fb.top - 20; y < cy && topY < 0; y++) if (isC(cx, y)) topY = y - fb.top;
            for (int x = fb.left - 20; x < cx && leftX < 0; x++) if (isC(x, cy)) leftX = x - fb.left;
            wprintf(L"  f %4lu ms content %4d/1000 grey %4d luma %3ld top %d left %d%s\n", GetTickCount() - tRel, c, bw * 1000 / total, sum / total, topY, leftX, prevC >= 0 && abs(c - prevC) > 30 ? L"   <-- jump" : L"");
            prevC = c;
        }
    } else
    for (int i = 0; i < 6; i++) { pump(250); measure(L"settle"); }
    DestroyWindow(fg); DestroyWindow(bg);
    return 0;
}

// dwmxtest behind <class>: a big black/white checker placed right below a window in z-order (non-activating, no
// input), for 1.5 s, and dumps the composed screen under that window to DWMX_DUMP\\behind.bmp.
static LRESULT CALLBACK BigCheckerProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    if (m == WM_PAINT) {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        for (int y = 0; y < rc.bottom; y += 120) for (int x = 0; x < rc.right; x += 120) { RECT c{ x, y, x + 120, y + 120 }; FillRect(dc, &c, (HBRUSH)GetStockObject(((x + y) / 120) & 1 ? WHITE_BRUSH : BLACK_BRUSH)); }
        EndPaint(h, &ps); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
static int Behind(const wchar_t* cls) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HWND target = FindWindowW(cls, nullptr);
    if (!target) { wprintf(L"no window\n"); return 1; }
    RECT r; DwmGetWindowAttribute(target, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof r);
    WNDCLASSW wc{}; wc.lpfnWndProc = BigCheckerProc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"dwmxbigchecker"; RegisterClassW(&wc);
    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_LAYERED, wc.lpszClassName, L"", WS_POPUP, r.left - 100, r.top - 100, r.right - r.left + 200, r.bottom - r.top + 200, nullptr, nullptr, wc.hInstance, nullptr);
    SetLayeredWindowAttributes(h, 0, 255, LWA_ALPHA);
    SetWindowPos(h, target, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    DWORD end = GetTickCount() + 1200;
    while (GetTickCount() < end) { MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m); Sleep(5); }
    Dup dup; if (!dup.Init()) return 1;
    wchar_t dir[MAX_PATH]{}, file[MAX_PATH];
    GetEnvironmentVariableW(L"DWMX_DUMP", dir, MAX_PATH);
    swprintf_s(file, L"%s\\behind.bmp", dir);
    for (DWORD t = GetTickCount(); GetTickCount() - t < 400;) { InvalidateRect(h, nullptr, FALSE); UpdateWindow(h); dup.Frame(0, 0, 0); Sleep(10); }   // the first duplicated frames can be black
    dup.dumpPath = file;
    int n = -1; for (int i = 0; i < 100 && n < 0; i++) { InvalidateRect(h, nullptr, FALSE); UpdateWindow(h); n = dup.Frame(0, 0, 0); }
    wprintf(L"frame %d,%d-%d,%d\n", r.left, r.top, r.right, r.bottom);
    DestroyWindow(h);
    return 0;
}

// dwmxtest blurwatch [ms]: an acrylic window over a big checker, its content repainted every 30 ms (like a terminal
// printing), every composed frame profiled across a checker edge under the glass. Prints how far each frame is
// from the first: a blur that flips between two looks shows up as two clusters.
static LRESULT CALLBACK GlassTextProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        FillRect(dc, &ps.rcPaint, (HBRUSH)GetStockObject(BLACK_BRUSH));
        RECT rc; GetClientRect(h, &rc);
        SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(220, 220, 220));
        wchar_t t[64]; swprintf_s(t, L"tick %lu", GetTickCount() / 30);
        TextOutW(dc, 8, rc.bottom - 24, t, (int)wcslen(t));
        EndPaint(h, &ps); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
static int BlurWatch(int ms) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc{}; wc.hInstance = GetModuleHandleW(nullptr); wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpfnWndProc = BigCheckerProc; wc.lpszClassName = L"dwmxbigchecker"; RegisterClassW(&wc);
    wc.lpfnWndProc = GlassTextProc; wc.lpszClassName = L"dwmxblurwatch"; RegisterClassW(&wc);
    HWND bg = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_LAYERED, L"dwmxbigchecker", L"", WS_POPUP, 600, 250, 1000, 650, nullptr, nullptr, wc.hInstance, nullptr);
    SetLayeredWindowAttributes(bg, 0, 255, LWA_ALPHA);
    HWND fg = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, L"dwmxblurwatch", L"dwmx blurwatch", WS_OVERLAPPEDWINDOW, 700, 320, 500, 380, nullptr, nullptr, wc.hInstance, nullptr);
    BOOL dark = TRUE; DwmSetWindowAttribute(fg, 20, &dark, sizeof dark);
    int sbt = 3; DwmSetWindowAttribute(fg, 38, &sbt, sizeof sbt);
    MARGINS mg{ -1, -1, -1, -1 }; DwmExtendFrameIntoClientArea(fg, &mg);
    ShowWindow(bg, SW_SHOWNOACTIVATE); ShowWindow(fg, SW_SHOWNOACTIVATE);
    DWORD end = GetTickCount() + 1500;
    while (GetTickCount() < end) { MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m); Sleep(5); }
    Dup dup; if (!dup.Init()) return 1;
    RECT fb; DwmGetWindowAttribute(fg, DWMWA_EXTENDED_FRAME_BOUNDS, &fb, sizeof fb);
    // checker edges at bg x = 120*k: profile a row across x = 840 (screen), 60 px each side, middle of the glass
    int y = (fb.top + fb.bottom) / 2, x0 = 600 + 240 - 60;
    std::vector<int> ref; int frames = 0, hist[8]{}; DWORD t0 = GetTickCount(), lastPaint = 0;
    std::vector<int> series;
    while (GetTickCount() - t0 < (DWORD)ms) {
        MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
        if (GetTickCount() - lastPaint > 30) { InvalidateRect(fg, nullptr, FALSE); lastPaint = GetTickCount(); }
        if (dup.Frame(0, 0, 0) < 0) continue;
        std::vector<int> p; for (int x = x0; x < x0 + 120; x += 2) p.push_back(dup.Luma(x - dup.ox, y - dup.oy));
        if (GetTickCount() - t0 < 300) continue;
        if (ref.empty()) { ref = p; wprintf(L"profile:"); for (size_t i = 0; i < p.size(); i += 6) wprintf(L" %d", p[i]); wprintf(L"\n"); }
        int d = 0; for (size_t i = 0; i < p.size(); i++) d = max(d, abs(p[i] - ref[i]));
        static bool shown; if (d >= 8 && !shown) { shown = true; wprintf(L"other:  "); for (size_t i = 0; i < p.size(); i += 6) wprintf(L" %d", p[i]); wprintf(L"\n"); }
        hist[min(7, d / 4)]++; frames++; series.push_back(d);
    }
    wprintf(L"%d frames; max diff from first frame: 0-3:%d 4-7:%d 8-11:%d 12-15:%d 16-19:%d 20-23:%d 24-27:%d 28+:%d\n", frames, hist[0], hist[1], hist[2], hist[3], hist[4], hist[5], hist[6], hist[7]);
    int flips = 0; for (size_t i = 1; i < series.size(); i++) flips += (series[i] >= 8) != (series[i - 1] >= 8);
    wprintf(L"flips: %d\n", flips);
    DestroyWindow(fg); DestroyWindow(bg);
    return 0;
}

static int AnimShot() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Dup dup;
    if (!dup.Init()) { wprintf(L"desktop duplication unavailable\n"); return 1; }
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hbrBackground = CreateSolidBrush(RGB(255, 0, 255));
    wc.lpszClassName = L"dwmxanimshot";
    RegisterClassW(&wc);
    const int X = 980, Y = 520, W = 600, H = 400;
    HWND h = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOPMOST, wc.lpszClassName, L"dwmx animshot", WS_OVERLAPPEDWINDOW, X, Y, W, H, nullptr, nullptr, wc.hInstance, nullptr);
    auto watch = [&](const wchar_t* what, int cmd) {
        LARGE_INTEGER f, a, b; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&a);
        ShowWindow(h, cmd);
        int frames = 0, partial = 0, last = -2, dumped = 0;
        wchar_t dumpDir[MAX_PATH]; bool dumping = GetEnvironmentVariableW(L"DWMX_DUMP", dumpDir, MAX_PATH) > 0;
        wchar_t dumpFile[MAX_PATH];
        for (;;) {
            MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
            QueryPerformanceCounter(&b);
            double ms = (b.QuadPart - a.QuadPart) * 1000.0 / f.QuadPart;
            if (ms > 800) break;
            if (dumping && ms >= dumped * 60.0 && dumped < 10) { swprintf(dumpFile, MAX_PATH, L"%s\\%s_%03d.bmp", dumpDir, what, (int)ms); dup.dumpPath = dumpFile; dumped++; }
            int n = dup.Frame(X - 200, X + W + 200, Y + H / 2);
            if (n < 0) continue;
            frames++;
            const int full = (W / 4) * (H / 4) * 8 / 10;   // client area is a bit smaller than the window
            if (n > 20 && n < full) partial++;
            if (n != last) { wprintf(L"  %s %6.1f ms  px=%6d  box %d,%d - %d,%d  topW=%d botW=%d\n", what, ms, n, dup.box.left, dup.box.top, dup.box.right, dup.box.bottom, dup.topW, dup.botW); last = n; }
        }
        wprintf(L"%s: %d frames, %d in between\n", what, frames, partial);
    };
    watch(L"open", SW_SHOWNOACTIVATE);
    watch(L"minimize", SW_SHOWMINNOACTIVE);
    watch(L"restore", SW_SHOWNOACTIVATE);
    DestroyWindow(h);
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    if (argc > 1 && wcscmp(argv[1], L"animshot") == 0) return AnimShot();
    if (argc > 1 && wcscmp(argv[1], L"drag") == 0) return Drag();
    if (argc > 1 && wcscmp(argv[1], L"shadow") == 0) return ShadowProbe();
    if (argc > 1 && wcscmp(argv[1], L"wobble") == 0) return WobbleShot();
    if (argc > 2 && wcscmp(argv[1], L"behind") == 0) return Behind(argv[2]);
    if (argc > 1 && wcscmp(argv[1], L"blurwatch") == 0) return BlurWatch(argc > 2 ? _wtoi(argv[2]) : 5000);
    if (argc > 1 && wcscmp(argv[1], L"edge") == 0) {   // dwmxtest edge <class>: shadow profile right of an existing window
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        HWND h = FindWindowW(argc > 2 ? argv[2] : L"CabinetWClass", nullptr);
        if (!h) { wprintf(L"no window\n"); return 1; }
        RECT fb; DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &fb, sizeof fb);
        Dup dup; if (!dup.Init()) return 1;
        int n = -1; for (int i = 0; i < 200 && n < 0; i++) n = dup.Frame(0, 0, 0);
        wprintf(L"active=%d frame %d,%d-%d,%d\n", GetForegroundWindow() == h, fb.left, fb.top, fb.right, fb.bottom);
        for (int y = fb.top + 100; y < fb.bottom; y += 150) {
            wprintf(L"y=%d:", y);
            for (int x = fb.right - 2; x < fb.right + 30; x++) wprintf(L" %d", dup.Luma(x, y));
            wprintf(L"\n");
        }
        return 0;
    }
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
