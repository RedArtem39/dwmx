// SPDX-License-Identifier: GPL-2.0-or-later
// dwmx-setup.exe - dwmx's own installer. Everything it installs is embedded as RCDATA resources.
//   dwmx-setup.exe              install / reinstall / remove (window)
//   dwmx-setup.exe /uninstall   opened from "Apps" in Settings: straight to the remove screen
// Installs binaries to %ProgramFiles%\dwmx, settings and runtime data to %ProgramData%\dwmx, a logon task that runs
// dwmxd.exe (the autostart agent) elevated in the user's session, and an entry in Apps.
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>
#include <tlhelp32.h>
#include <string>
#include <vector>
#include <thread>
#include <atomic>
#include <mutex>
#include <cmath>
#include <cstdio>
#include <io.h>
#include <fcntl.h>
#include "setup_res.h"

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "ole32.lib")

static const wchar_t kVersion[] = L"0.9";
static const DWORD kMinBuild = 26100;   // Windows 11 24H2: the uDWM/dwmcore layouts dwmx was built against

// ---------------------------------------------------------------- paths / helpers
static std::wstring Env(const wchar_t* name) { wchar_t b[MAX_PATH]{}; GetEnvironmentVariableW(name, b, MAX_PATH); return b; }
static std::wstring AppDir() { return Env(L"ProgramFiles") + L"\\dwmx"; }
static std::wstring DataDir() { return Env(L"ProgramData") + L"\\dwmx"; }
static std::wstring SelfPath() { wchar_t p[MAX_PATH]; GetModuleFileNameW(nullptr, p, MAX_PATH); return p; }
static bool Exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

static DWORD WindowsBuild() {
    using RtlGetVersion_t = LONG(WINAPI*)(OSVERSIONINFOW*);
    auto f = (RtlGetVersion_t)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    OSVERSIONINFOW v{ sizeof v };
    return f && f(&v) == 0 ? v.dwBuildNumber : 0;
}

static DWORD Run(const std::wstring& cmdline, DWORD timeoutMs = 600000) {
    STARTUPINFOW si{ sizeof si };
    PROCESS_INFORMATION pi{};
    std::wstring c = cmdline;
    if (!CreateProcessW(nullptr, c.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return (DWORD)-1;
    DWORD code = (DWORD)-1;
    if (WaitForSingleObject(pi.hProcess, timeoutMs) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return code;
}

static bool Launch(const std::wstring& exe, const std::wstring& args = L"") {
    STARTUPINFOW si{ sizeof si };
    PROCESS_INFORMATION pi{};
    std::wstring c = L"\"" + exe + L"\" " + args;
    if (!CreateProcessW(exe.c_str(), c.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr, &si, &pi)) return false;
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return true;
}

static void KillByName(const wchar_t* exe) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W pe{ sizeof pe };
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
        if (_wcsicmp(pe.szExeFile, exe) == 0)
            if (HANDLE p = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID)) { TerminateProcess(p, 0); WaitForSingleObject(p, 3000); CloseHandle(p); }
    CloseHandle(snap);
}

static bool EngineAlive() {
    HANDLE m = OpenFileMappingW(FILE_MAP_READ, FALSE, L"Local\\dwmx-state-v1");
    if (!m) return false;
    auto v = (const LONG*)MapViewOfFile(m, FILE_MAP_READ, 0, 0, 16);
    bool alive = v && v[2] != 0;
    if (v) UnmapViewOfFile(v);
    CloseHandle(m);
    return alive;
}

// Writes a file; if it is in use, the old one is moved aside and removed at the next reboot.
static bool WriteFileSafe(const std::wstring& path, const void* data, DWORD size) {
    auto write = [&] {
        HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return false;
        DWORD w = 0; BOOL ok = WriteFile(f, data, size, &w, nullptr);
        CloseHandle(f);
        return ok && w == size;
    };
    if (write()) return true;
    std::wstring old = path + L".old" + std::to_wstring(GetTickCount64());
    if (!MoveFileExW(path.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) return false;
    MoveFileExW(old.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    return write();
}

static bool Extract(int id, const std::wstring& path) {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
    HGLOBAL g = r ? LoadResource(nullptr, r) : nullptr;
    return g && WriteFileSafe(path, LockResource(g), SizeofResource(nullptr, r));
}

static void DeleteTree(const std::wstring& dir) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            std::wstring p = dir + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) DeleteTree(p);
            else if (!DeleteFileW(p.c_str())) MoveFileExW(p.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);   // e.g. still mapped in dwm.exe
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (!RemoveDirectoryW(dir.c_str())) MoveFileExW(dir.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
}

static const char kPresetIni[] =
    "; dwmx settings. Saved changes apply right away, no restart needed.\r\n"
    "; Per program: add a section like [app:notepad.exe] with the [global] keys.\r\n"
    "\r\n"
    "[global]\r\n"
    "; corner_radius = 8              ; window corners in DIPs, 0 = square\r\n"
    "; border_color = #5B8CFF         ; #RRGGBB, #RRGGBBAA or none\r\n"
    "; border_color_inactive = #FFFFFF20\r\n"
    "; shadow_size = 1.0              ; 1 = stock\r\n"
    "; shadow_opacity = 1.0\r\n"
    "\r\n"
    "[animations]\r\n"
    "; open / close / minimize / restore = stock | none | custom (minimize/restore also: genie)\r\n"
    "open = custom\r\n"
    "close = custom\r\n"
    "minimize = genie\r\n"
    "restore = genie\r\n"
    "genie_duration = 520\r\n"
    "; wobbly windows while dragging\r\n"
    "wobbly = on\r\n"
    "; speed = 1                      ; multiplies every animation duration\r\n"
    "\r\n"
    "[blur]\r\n"
    "; Dual Kawase instead of the stock acrylic blur\r\n"
    "kawase = on\r\n"
    "strength = 1\r\n";

// ---------------------------------------------------------------- install / uninstall (worker thread)
enum class Screen { Welcome, Installed, Busy, Done, Failed };

struct State {
    std::mutex m;
    Screen screen = Screen::Welcome;
    std::wstring status, detail;
    float progress = 0;          // 0..1
    bool indeterminate = false;
    bool uninstalling = false;
};
static State g;
static HWND g_hwnd;

static void Set(const std::wstring& status, float progress, bool indeterminate = false, const std::wstring& detail = L"") {
    { std::lock_guard l(g.m); g.status = status; g.progress = progress; g.indeterminate = indeterminate; g.detail = detail; }
    if (g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE);
    else wprintf(L"%s\n", status.c_str());
}
static void Finish(Screen s, const std::wstring& status, const std::wstring& detail) {
    { std::lock_guard l(g.m); g.screen = s; g.status = status; g.detail = detail; g.progress = 1; g.indeterminate = false; }
    if (g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE);
    else wprintf(L"%s: %s\n", status.c_str(), detail.c_str());
}

static bool CreateTask(std::wstring* err) {
    std::wstring xml =
        L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
        L"<Task version=\"1.3\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n"
        L"  <RegistrationInfo><Description>dwmx: loads the dwmx engine into the desktop window manager at logon.</Description></RegistrationInfo>\r\n"
        L"  <Triggers><LogonTrigger><Enabled>true</Enabled><Delay>PT3S</Delay></LogonTrigger></Triggers>\r\n"
        L"  <Principals><Principal id=\"Author\"><GroupId>S-1-5-32-545</GroupId><RunLevel>HighestAvailable</RunLevel></Principal></Principals>\r\n"
        L"  <Settings>\r\n"
        L"    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>\r\n"
        L"    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>\r\n"
        L"    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>\r\n"
        L"    <AllowHardTerminate>true</AllowHardTerminate>\r\n"
        L"    <StartWhenAvailable>true</StartWhenAvailable>\r\n"
        L"    <IdleSettings><StopOnIdleEnd>false</StopOnIdleEnd><RestartOnIdle>false</RestartOnIdle></IdleSettings>\r\n"
        L"    <AllowStartOnDemand>true</AllowStartOnDemand>\r\n"
        L"    <Enabled>true</Enabled>\r\n"
        L"    <Hidden>true</Hidden>\r\n"
        L"    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>\r\n"
        L"    <Priority>5</Priority>\r\n"
        L"    <RestartOnFailure><Interval>PT1M</Interval><Count>3</Count></RestartOnFailure>\r\n"
        L"  </Settings>\r\n"
        L"  <Actions Context=\"Author\"><Exec><Command>\"" + AppDir() + L"\\dwmxd.exe\"</Command><Arguments>watch</Arguments></Exec></Actions>\r\n"
        L"</Task>\r\n";
    wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp);
    std::wstring file = std::wstring(tmp) + L"dwmx-task.xml";
    std::wstring data = L"\xFEFF" + xml;
    if (!WriteFileSafe(file, data.data(), (DWORD)(data.size() * sizeof(wchar_t)))) { *err = L"не удалось записать " + file; return false; }
    DWORD r = Run(L"schtasks.exe /Create /TN \"dwmx\" /XML \"" + file + L"\" /F", 30000);
    DeleteFileW(file.c_str());
    if (r != 0) { *err = L"schtasks вернул " + std::to_wstring((int)r); return false; }
    return true;
}

static void RegisterUninstall() {
    HKEY k;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\dwmx", 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr)) return;
    auto sz = [&](const wchar_t* n, const std::wstring& v) { RegSetValueExW(k, n, 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * 2)); };
    auto dw = [&](const wchar_t* n, DWORD v) { RegSetValueExW(k, n, 0, REG_DWORD, (const BYTE*)&v, 4); };
    std::wstring setup = AppDir() + L"\\dwmx-setup.exe";
    sz(L"DisplayName", L"dwmx");
    sz(L"DisplayVersion", kVersion);
    sz(L"Publisher", L"dwmx");
    sz(L"DisplayIcon", setup);
    sz(L"InstallLocation", AppDir());
    sz(L"UninstallString", L"\"" + setup + L"\" /uninstall");
    dw(L"NoModify", 1); dw(L"NoRepair", 1);
    dw(L"EstimatedSize", 2048);
    RegCloseKey(k);
}

static void StopEverything() {
    KillByName(L"dwmxd.exe");
    std::wstring ctl = AppDir() + L"\\dwmxctl.exe";
    if (!Exists(ctl)) ctl = DataDir() + L"\\dwmxctl.exe";   // older manual installs
    if (Exists(ctl)) Run(L"\"" + ctl + L"\" stop", 30000);
}

static void InstallWorker() {
    DWORD build = WindowsBuild();
    Set(L"Проверяю систему", 0.04f);
    BOOL wow = FALSE; IsWow64Process(GetCurrentProcess(), &wow);
    if (build < kMinBuild) {
        Finish(Screen::Failed, L"Эта версия Windows не подходит",
               L"dwmx работает на Windows 11 24H2 и новее (сборка " + std::to_wstring(kMinBuild) + L"+). У тебя сборка " + std::to_wstring(build) + L".");
        return;
    }

    Set(L"Останавливаю прошлую версию", 0.10f);
    StopEverything();

    Set(L"Копирую файлы", 0.18f);
    std::wstring app = AppDir(), data = DataDir();
    CreateDirectoryW(app.c_str(), nullptr);
    CreateDirectoryW(data.c_str(), nullptr);
    struct { int id; const wchar_t* name; } files[] = {
        { IDR_DWMX_DLL, L"dwmx.dll" }, { IDR_DWMXCTL, L"dwmxctl.exe" }, { IDR_DWMXD, L"dwmxd.exe" },
        { IDR_DBGHELP, L"dbghelp.dll" }, { IDR_SYMSRV, L"symsrv.dll" },
    };
    for (auto& f : files)
        if (!Extract(f.id, app + L"\\" + f.name)) { Finish(Screen::Failed, L"Не удалось скопировать файлы", std::wstring(f.name) + L" → " + app); return; }
    std::wstring self = SelfPath(), setupDst = app + L"\\dwmx-setup.exe";
    if (_wcsicmp(self.c_str(), setupDst.c_str()) != 0) CopyFileW(self.c_str(), setupDst.c_str(), FALSE);

    Set(L"Создаю настройки", 0.24f);
    std::wstring ini = data + L"\\dwmx.ini";
    if (!Exists(ini)) WriteFileSafe(ini, kPresetIni, sizeof kPresetIni - 1);

    Set(L"Скачиваю символы Microsoft под твою сборку Windows", 0.30f, true, L"Это один раз, около 30 МБ с msdl.microsoft.com");
    DWORD r = Run(L"\"" + app + L"\\dwmxctl.exe\" install");
    std::wstring warn;
    if (r != 0) {
        // Some names missing: the engine turns off just the features that need them. Nothing at all: no internet.
        wchar_t sects[256]{};
        GetPrivateProfileSectionNamesW(sects, 256, (data + L"\\symbols.ini").c_str());
        if (!sects[0]) { Finish(Screen::Failed, L"Не удалось скачать символы", L"Нужен интернет (msdl.microsoft.com). Проверь подключение и запусти установку ещё раз."); return; }
        warn = L"Часть функций на этой сборке Windows может не работать.";
    }

    Set(L"Настраиваю автозапуск", 0.82f);
    std::wstring err;
    if (!CreateTask(&err)) { Finish(Screen::Failed, L"Не удалось настроить автозапуск", err); return; }
    RegisterUninstall();

    Set(L"Запускаю", 0.90f, true);
    Launch(app + L"\\dwmxd.exe", L"watch");
    bool alive = false;
    for (int i = 0; i < 100 && !(alive = EngineAlive()); i++) Sleep(200);   // the agent waits ~5 s for DWM to settle
    if (!alive) {
        Finish(Screen::Failed, L"Установлено, но движок не запустился",
               L"Подробности в " + data + L"\\watch.log и engine.log. Возможно, мешает антивирус.");
        return;
    }
    Finish(Screen::Done, L"Готово", warn.empty() ? L"Сверни окно или потаскай его за заголовок." : warn);
}

static bool g_selfDelete;   // removed: once this exe exits, delete it and the install folder too

// The running exe can't delete itself: a hidden cmd waits for this process to exit, then removes both.
static void SelfDeleteOnExit() {
    if (!g_selfDelete) return;
    std::wstring self = SelfPath(), app = AppDir();
    if (_wcsnicmp(self.c_str(), app.c_str(), app.size()) != 0) return;
    wchar_t sys[MAX_PATH]; GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring cmd = std::wstring(sys) + L"\\cmd.exe /c ping -n 3 127.0.0.1 >nul & del /f /q \"" + self + L"\" & rmdir /q \"" + app + L"\"";
    STARTUPINFOW si{ sizeof si }; PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, sys, &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
}

static void UninstallWorker() {
    Set(L"Останавливаю dwmx", 0.2f);
    StopEverything();
    Set(L"Убираю автозапуск", 0.45f);
    Run(L"schtasks.exe /Delete /TN \"dwmx\" /F", 30000);
    RegDeleteKeyW(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\dwmx");
    Set(L"Удаляю файлы", 0.7f);
    DeleteTree(DataDir());
    DeleteTree(AppDir());   // all but this exe, if it runs from there (see SelfDeleteOnExit)
    g_selfDelete = true;
    Finish(Screen::Done, L"dwmx удалён", L"Обычный вид окон вернулся.");
}

// ---------------------------------------------------------------- UI
static ID2D1Factory* g_d2d;
static IDWriteFactory* g_dw;
static ID2D1HwndRenderTarget* g_rt;
static IDWriteTextFormat *g_fTitle, *g_fSub, *g_fBody, *g_fSmall, *g_fButton;
static float g_dpi = 96;
static D2D1_POINT_2F g_mouse{ -1, -1 };
static bool g_down;

static const float W = 560, H = 400;   // DIPs

struct Button { const wchar_t* text; D2D1_RECT_F r; bool primary; int id; };
enum { B_INSTALL = 1, B_CLOSE, B_UNINSTALL, B_SETTINGS };
static std::vector<Button> g_buttons;

static D2D1_COLOR_F Hex(UINT32 rgb, float a = 1) { return D2D1::ColorF(((rgb >> 16) & 255) / 255.f, ((rgb >> 8) & 255) / 255.f, (rgb & 255) / 255.f, a); }
static const UINT32 kBg = 0x16171B, kCard = 0x202127, kText = 0xF2F3F7, kMuted = 0x9A9CA8, kAccent = 0x7C9CFF, kAccent2 = 0xB58CFF, kBad = 0xFF7A7A;

static IDWriteTextFormat* Font(float size, DWRITE_FONT_WEIGHT w, const wchar_t* family = L"Segoe UI Variable Display") {
    IDWriteTextFormat* f = nullptr;
    g_dw->CreateTextFormat(family, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"ru-ru", &f);
    return f;
}

static void Text(const std::wstring& s, IDWriteTextFormat* f, D2D1_RECT_F r, UINT32 color, float a = 1, DWRITE_TEXT_ALIGNMENT al = DWRITE_TEXT_ALIGNMENT_LEADING) {
    ID2D1SolidColorBrush* b; g_rt->CreateSolidColorBrush(Hex(color, a), &b);
    f->SetTextAlignment(al);
    g_rt->DrawTextW(s.c_str(), (UINT32)s.size(), f, r, b);
    b->Release();
}

static void Layout() {
    g_buttons.clear();
    Screen s; { std::lock_guard l(g.m); s = g.screen; }
    float y = H - 64, x = W - 32;
    auto add = [&](const wchar_t* t, bool primary, int id, float w) { g_buttons.push_back({ t, { x - w, y, x, y + 38 }, primary, id }); x -= w + 10; };
    switch (s) {
    case Screen::Welcome:   add(L"Установить", true, B_INSTALL, 150); add(L"Закрыть", false, B_CLOSE, 110); break;
    case Screen::Installed: add(L"Переустановить", true, B_INSTALL, 170); add(L"Удалить", false, B_UNINSTALL, 110); add(L"Настройки", false, B_SETTINGS, 120); break;
    case Screen::Busy:      break;
    case Screen::Done:      add(L"Готово", true, B_CLOSE, 130); if (!g.uninstalling) add(L"Настройки", false, B_SETTINGS, 120); break;
    case Screen::Failed:    add(L"Закрыть", true, B_CLOSE, 130); break;
    }
}

static bool Hit(const D2D1_RECT_F& r) { return g_mouse.x >= r.left && g_mouse.x < r.right && g_mouse.y >= r.top && g_mouse.y < r.bottom; }

static void Paint() {
    if (!g_rt) {
        RECT rc; GetClientRect(g_hwnd, &rc);
        D2D1_RENDER_TARGET_PROPERTIES p = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(), g_dpi, g_dpi);
        if (FAILED(g_d2d->CreateHwndRenderTarget(p, D2D1::HwndRenderTargetProperties(g_hwnd, D2D1::SizeU(rc.right, rc.bottom)), &g_rt))) return;
        g_rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    }
    Layout();
    Screen screen; std::wstring status, detail; float progress; bool indet, uninst;
    { std::lock_guard l(g.m); screen = g.screen; status = g.status; detail = g.detail; progress = g.progress; indet = g.indeterminate; uninst = g.uninstalling; }
    float t = GetTickCount64() % 100000 / 1000.f;

    g_rt->BeginDraw();
    g_rt->Clear(Hex(kBg));
    ID2D1SolidColorBrush* br; g_rt->CreateSolidColorBrush(Hex(kText), &br);

    // soft glow behind the title
    {
        ID2D1GradientStopCollection* stops; D2D1_GRADIENT_STOP gs[] = { { 0, Hex(kAccent, 0.22f) }, { 1, Hex(kAccent, 0) } };
        g_rt->CreateGradientStopCollection(gs, 2, &stops);
        ID2D1RadialGradientBrush* rg;
        g_rt->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties(D2D1::Point2F(70, 40), {}, 260, 170), stops, &rg);
        g_rt->FillRectangle(D2D1::RectF(0, 0, W, H), rg);
        rg->Release(); stops->Release();
    }

    Text(L"dwmx", g_fTitle, D2D1::RectF(32, 22, W, 80), kText);
    {
        float tw = 110;
        IDWriteTextLayout* tl;
        if (SUCCEEDED(g_dw->CreateTextLayout(L"dwmx", 4, g_fTitle, 400, 80, &tl))) { DWRITE_TEXT_METRICS m; tl->GetMetrics(&m); tw = m.width; tl->Release(); }
        Text(std::wstring(L"версия ") + kVersion, g_fSmall, D2D1::RectF(32 + tw + 12, 47, W, 70), kMuted);
    }
    Text(L"Свои анимации, блюр и желейные окна прямо в DWM", g_fSub, D2D1::RectF(32, 78, W - 32, 110), kMuted);

    if (screen == Screen::Welcome || screen == Screen::Installed) {
        const wchar_t* feats[] = {
            L"Джинн при сворачивании и разворачивании",
            L"Желейные окна, когда их таскаешь",
            L"Плавное открытие и закрытие окон",
            L"Dual Kawase вместо стокового блюра",
        };
        float y = 126;
        for (auto f : feats) {
            br->SetColor(Hex(kAccent));
            g_rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(40, y + 11), 3.5f, 3.5f), br);
            Text(f, g_fBody, D2D1::RectF(54, y, W - 32, y + 24), kText);
            y += 30;
        }
        std::wstring note = screen == Screen::Installed
            ? L"dwmx уже установлен. Настройки в " + DataDir() + L"\\dwmx.ini"
            : L"Нужна Windows 11 24H2 или новее. Всё ставится за полминуты, удаляется через «Приложения».";
        Text(note, g_fSmall, D2D1::RectF(32, 258, W - 32, 300), kMuted);
    } else {
        // status card
        D2D1_ROUNDED_RECT card = { D2D1::RectF(32, 128, W - 32, screen == Screen::Done ? 230 : 296), 12, 12 };
        br->SetColor(Hex(kCard)); g_rt->FillRoundedRectangle(card, br);
        UINT32 sc = screen == Screen::Failed ? kBad : kText;
        Text(status, g_fButton, D2D1::RectF(52, 148, W - 52, 180), sc);
        if (!detail.empty()) Text(detail, g_fSmall, D2D1::RectF(52, 182, W - 52, 240), kMuted);
        // progress bar
        D2D1_RECT_F bar = D2D1::RectF(52, 256, W - 52, 262);
        if (screen != Screen::Done) { br->SetColor(Hex(0x2C2E36)); g_rt->FillRoundedRectangle({ bar, 3, 3 }, br); }
        float bw = bar.right - bar.left;
        D2D1_GRADIENT_STOP gs[] = { { 0, Hex(kAccent) }, { 1, Hex(kAccent2) } };
        ID2D1GradientStopCollection* stops; g_rt->CreateGradientStopCollection(gs, 2, &stops);
        ID2D1LinearGradientBrush* lg; g_rt->CreateLinearGradientBrush({ D2D1::Point2F(bar.left, 0), D2D1::Point2F(bar.right, 0) }, stops, &lg);
        if (screen == Screen::Done) {   // a check mark instead of the finished bar
            D2D1_POINT_2F c = D2D1::Point2F(W - 84, 164);
            g_rt->FillEllipse(D2D1::Ellipse(c, 16, 16), lg);
            ID2D1PathGeometry* pg; g_d2d->CreatePathGeometry(&pg);
            ID2D1GeometrySink* sk; pg->Open(&sk);
            sk->BeginFigure(D2D1::Point2F(c.x - 7, c.y + 0.5f), D2D1_FIGURE_BEGIN_HOLLOW);
            sk->AddLine(D2D1::Point2F(c.x - 2, c.y + 5.5f)); sk->AddLine(D2D1::Point2F(c.x + 7.5f, c.y - 5));
            sk->EndFigure(D2D1_FIGURE_END_OPEN); sk->Close(); sk->Release();
            br->SetColor(Hex(0x101116));
            ID2D1StrokeStyle* ss; D2D1_STROKE_STYLE_PROPERTIES sp{}; sp.startCap = sp.endCap = D2D1_CAP_STYLE_ROUND; sp.lineJoin = D2D1_LINE_JOIN_ROUND;
            g_d2d->CreateStrokeStyle(sp, nullptr, 0, &ss);
            g_rt->DrawGeometry(pg, br, 2.6f, ss);
            ss->Release(); pg->Release();
        }
        else if (screen == Screen::Failed) { br->SetColor(Hex(kBad)); g_rt->FillRoundedRectangle({ D2D1::RectF(bar.left, bar.top, bar.right, bar.bottom), 3, 3 }, br); }
        else {
            float done = bar.left + bw * progress;
            g_rt->FillRoundedRectangle({ D2D1::RectF(bar.left, bar.top, done, bar.bottom), 3, 3 }, lg);
            if (indet && screen == Screen::Busy) {   // a light sweep over the remaining part while waiting
                float k = fmodf(t * 0.6f, 1.f), seg = 90;
                float a = done + (bar.right - done + seg) * k - seg, b = a + seg;
                a = max(a, done); b = min(b, bar.right);
                if (b > a) { br->SetColor(Hex(kAccent, 0.45f)); g_rt->FillRoundedRectangle({ D2D1::RectF(a, bar.top, b, bar.bottom), 3, 3 }, br); }
            }
        }
        lg->Release(); stops->Release();
        (void)uninst;
    }

    for (auto& b : g_buttons) {
        bool hot = Hit(b.r), pressed = hot && g_down;
        D2D1_ROUNDED_RECT rr = { b.r, 9, 9 };
        if (b.primary) {
            D2D1_GRADIENT_STOP gs[] = { { 0, Hex(kAccent, pressed ? 0.8f : 1) }, { 1, Hex(kAccent2, pressed ? 0.8f : 1) } };
            ID2D1GradientStopCollection* stops; g_rt->CreateGradientStopCollection(gs, 2, &stops);
            ID2D1LinearGradientBrush* lg; g_rt->CreateLinearGradientBrush({ D2D1::Point2F(b.r.left, b.r.top), D2D1::Point2F(b.r.right, b.r.bottom) }, stops, &lg);
            g_rt->FillRoundedRectangle(rr, lg);
            if (hot && !pressed) { br->SetColor(Hex(0xFFFFFF, 0.18f)); g_rt->FillRoundedRectangle(rr, br); }
            lg->Release(); stops->Release();
            Text(b.text, g_fButton, D2D1::RectF(b.r.left, b.r.top + 8, b.r.right, b.r.bottom), 0x101116, 1, DWRITE_TEXT_ALIGNMENT_CENTER);
        } else {
            br->SetColor(Hex(hot ? 0x2E3039 : 0x24262D)); g_rt->FillRoundedRectangle(rr, br);
            br->SetColor(Hex(0xFFFFFF, 0.07f)); g_rt->DrawRoundedRectangle(rr, br, 1);
            Text(b.text, g_fButton, D2D1::RectF(b.r.left, b.r.top + 8, b.r.right, b.r.bottom), kText, 1, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
    }
    br->Release();
    if (g_rt->EndDraw() == D2DERR_RECREATE_TARGET) { g_rt->Release(); g_rt = nullptr; }
}

static void StartWork(bool uninstall) {
    { std::lock_guard l(g.m); g.screen = Screen::Busy; g.uninstalling = uninstall; g.detail.clear(); g.progress = 0; }
    SetTimer(g_hwnd, 1, 16, nullptr);
    std::thread(uninstall ? UninstallWorker : InstallWorker).detach();
}

static void OnClick(int id) {
    switch (id) {
    case B_INSTALL: StartWork(false); break;
    case B_UNINSTALL: StartWork(true); break;
    case B_CLOSE: DestroyWindow(g_hwnd); break;
    case B_SETTINGS: ShellExecuteW(g_hwnd, L"open", L"notepad.exe", (L"\"" + DataDir() + L"\\dwmx.ini\"").c_str(), nullptr, SW_SHOWNORMAL); break;
    }
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(h, &ps); Paint(); EndPaint(h, &ps); return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_TIMER: {
        Screen s; { std::lock_guard l(g.m); s = g.screen; }
        if (s != Screen::Busy) KillTimer(h, 1);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSEMOVE: {
        g_mouse = { GET_X_LPARAM(l) * 96.f / g_dpi, GET_Y_LPARAM(l) * 96.f / g_dpi };
        TRACKMOUSEEVENT te{ sizeof te, TME_LEAVE, h }; TrackMouseEvent(&te);
        bool hand = false; for (auto& b : g_buttons) hand |= Hit(b.r);
        SetCursor(LoadCursorW(nullptr, hand ? IDC_HAND : IDC_ARROW));
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_SETCURSOR: if (LOWORD(l) == HTCLIENT) return TRUE; break;
    case WM_MOUSELEAVE: g_mouse = { -1, -1 }; g_down = false; InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_LBUTTONDOWN: g_down = true; SetCapture(h); InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_LBUTTONUP: {
        ReleaseCapture(); g_down = false;
        int id = 0; for (auto& b : g_buttons) if (Hit(b.r)) id = b.id;
        InvalidateRect(h, nullptr, FALSE);
        if (id) OnClick(id);
        return 0;
    }
    case WM_SIZE: if (g_rt) g_rt->Resize(D2D1::SizeU(LOWORD(l), HIWORD(l))); return 0;
    case WM_DPICHANGED: {
        g_dpi = HIWORD(w);
        if (g_rt) { g_rt->Release(); g_rt = nullptr; }
        RECT* r = (RECT*)l; SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_CLOSE: { Screen s; { std::lock_guard l2(g.m); s = g.screen; } if (s == Screen::Busy) return 0; break; }   // don't leave a half install
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR cmd, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\dwmx-setup");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    (void)single;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_d2d))) return 1;
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&g_dw);
    g_fTitle = Font(40, DWRITE_FONT_WEIGHT_BOLD);
    g_fSub = Font(15, DWRITE_FONT_WEIGHT_NORMAL);
    g_fBody = Font(15, DWRITE_FONT_WEIGHT_NORMAL, L"Segoe UI Variable Text");
    g_fSmall = Font(12.5f, DWRITE_FONT_WEIGHT_NORMAL, L"Segoe UI Variable Text");
    g_fButton = Font(15, DWRITE_FONT_WEIGHT_SEMI_BOLD, L"Segoe UI Variable Text");

    bool installed = Exists(AppDir() + L"\\dwmxd.exe");
    g.screen = installed ? Screen::Installed : Screen::Welcome;
    bool wantUninstall = cmd && wcsstr(cmd, L"/uninstall");
    if (cmd && wcsstr(cmd, L"/silent")) {   // no window: dwmx-setup /silent [/uninstall], log on the parent console
        HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
        if ((!out || out == INVALID_HANDLE_VALUE) && AttachConsole(ATTACH_PARENT_PROCESS)) { FILE* f; _wfreopen_s(&f, L"CONOUT$", L"w", stdout); }
        _setmode(_fileno(stdout), 0x20000 /*_O_U8TEXT*/);
        if (wantUninstall) UninstallWorker(); else InstallWorker();
        SelfDeleteOnExit();
        return g.screen == Screen::Done ? 0 : 1;
    }

    WNDCLASSEXW wc{ sizeof wc };
    wc.lpfnWndProc = WndProc; wc.hInstance = inst; wc.lpszClassName = L"dwmxsetup";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    RegisterClassExW(&wc);
    POINT pt; GetCursorPos(&pt);
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    UINT dx = 96, dy = 96;
    using GetDpiForMonitor_t = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    if (HMODULE sh = LoadLibraryW(L"shcore.dll")) if (auto f = (GetDpiForMonitor_t)GetProcAddress(sh, "GetDpiForMonitor")) f(mon, 0, &dx, &dy);
    g_dpi = (float)dx;
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r{ 0, 0, (LONG)(W * g_dpi / 96), (LONG)(H * g_dpi / 96) };
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, (UINT)g_dpi);
    MONITORINFO mi{ sizeof mi }; GetMonitorInfoW(mon, &mi);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    int x = (mi.rcWork.left + mi.rcWork.right - ww) / 2, y = (mi.rcWork.top + mi.rcWork.bottom - wh) / 2;
#ifdef SETUP_PREVIEW   // dev only: render one screen off-screen into a bitmap, no activation, then exit
    x = y = -6000;
    g_hwnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, L"Установка dwmx", style, x, y, ww, wh, nullptr, nullptr, inst, nullptr);
#else
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"Установка dwmx", style, x, y, ww, wh, nullptr, nullptr, inst, nullptr);
#endif
    BOOL dark = TRUE; DwmSetWindowAttribute(g_hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof dark);
    COLORREF cap = RGB((kBg >> 16) & 255, (kBg >> 8) & 255, kBg & 255);
    DwmSetWindowAttribute(g_hwnd, 35 /*DWMWA_CAPTION_COLOR*/, &cap, sizeof cap);
#ifdef SETUP_PREVIEW
    {
        int sc = _wtoi(cmd); g.screen = (Screen)sc;
        g.status = sc == 4 ? L"Не удалось скачать символы" : sc == 3 ? L"Готово" : L"Скачиваю символы Microsoft под твою сборку Windows";
        g.detail = sc == 4 ? L"Нужен интернет (msdl.microsoft.com). Проверь подключение и запусти установку ещё раз." : sc == 3 ? L"Сверни окно или потаскай его за заголовок." : L"Это один раз, около 30 МБ с msdl.microsoft.com";
        g.progress = 0.45f; g.indeterminate = true;
        if (wcsstr(cmd, L"hover")) g_mouse = { W - 100, H - 45 };
        ShowWindow(g_hwnd, SW_SHOWNOACTIVATE);
        UpdateWindow(g_hwnd); Sleep(300); Paint();
        RECT wr; GetWindowRect(g_hwnd, &wr);
        HDC sdc = GetDC(nullptr), mdc = CreateCompatibleDC(sdc);
        HBITMAP bmp = CreateCompatibleBitmap(sdc, wr.right - wr.left, wr.bottom - wr.top);
        SelectObject(mdc, bmp);
        PrintWindow(g_hwnd, mdc, PW_RENDERFULLCONTENT);
        BITMAPINFOHEADER bi{ sizeof bi, wr.right - wr.left, -(wr.bottom - wr.top), 1, 32 };
        std::vector<BYTE> px((size_t)(wr.right - wr.left) * (wr.bottom - wr.top) * 4);
        GetDIBits(mdc, bmp, 0, wr.bottom - wr.top, px.data(), (BITMAPINFO*)&bi, DIB_RGB_COLORS);
        wchar_t out[MAX_PATH]; GetEnvironmentVariableW(L"SETUP_SHOT", out, MAX_PATH);
        HANDLE f = CreateFileW(out, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        BITMAPFILEHEADER fh{ 0x4D42, (DWORD)(sizeof fh + sizeof bi + px.size()), 0, 0, sizeof fh + sizeof bi };
        bi.biHeight = -bi.biHeight; // bottom-up for the file
        std::vector<BYTE> flip(px.size()); int rowb = (wr.right - wr.left) * 4, hgt = wr.bottom - wr.top;
        for (int r = 0; r < hgt; r++) memcpy(&flip[(size_t)r * rowb], &px[(size_t)(hgt - 1 - r) * rowb], rowb);
        DWORD wbytes; WriteFile(f, &fh, sizeof fh, &wbytes, nullptr); WriteFile(f, &bi, sizeof bi, &wbytes, nullptr); WriteFile(f, flip.data(), (DWORD)flip.size(), &wbytes, nullptr); CloseHandle(f);
        return 0;
    }
#endif
    ShowWindow(g_hwnd, SW_SHOWNORMAL);
    if (wantUninstall && installed) StartWork(true);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    SelfDeleteOnExit();
    return 0;
}
