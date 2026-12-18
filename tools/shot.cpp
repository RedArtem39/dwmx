// SPDX-License-Identifier: GPL-2.0-or-later
// shot <out.bmp> x y w h  - capture a screen rectangle (dev tool for checking what DWM draws)
#include <windows.h>
#include <cstdio>
#include <cstdlib>
int wmain(int argc, wchar_t** argv) {
    if (argc < 6) return 2;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    int x = _wtoi(argv[2]), y = _wtoi(argv[3]), w = _wtoi(argv[4]), h = _wtoi(argv[5]);
    HDC scr = GetDC(nullptr), mem = CreateCompatibleDC(scr);
    BITMAPINFO bi{}; bi.bmiHeader = { sizeof(BITMAPINFOHEADER), w, -h, 1, 24, BI_RGB };
    void* bits; HBITMAP bmp = CreateDIBSection(scr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    SelectObject(mem, bmp);
    BitBlt(mem, 0, 0, w, h, scr, x, y, SRCCOPY | CAPTUREBLT);
    int stride = (w * 3 + 3) & ~3;
    BITMAPFILEHEADER fh{ 0x4D42, (DWORD)(sizeof fh + sizeof bi.bmiHeader + stride * h), 0, 0, sizeof fh + sizeof bi.bmiHeader };
    FILE* f = _wfopen(argv[1], L"wb");
    fwrite(&fh, sizeof fh, 1, f); fwrite(&bi.bmiHeader, sizeof bi.bmiHeader, 1, f); fwrite(bits, stride * h, 1, f); fclose(f);
    return 0;
}
