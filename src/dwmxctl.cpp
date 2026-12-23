// SPDX-License-Identifier: GPL-2.0-or-later
// dwmxctl - installs dwmx.dll and loads/unloads it in dwm.exe. Needs an elevated prompt.
//   dwmxctl install   copy dwmx.dll + default dwmx.ini to %ProgramData%\dwmx, resolve symbols
//   dwmxctl symbols   (re)resolve uDWM symbols for the current Windows build
//   dwmxctl start     load the engine into dwm.exe
//   dwmxctl stop      unload it (stock DWM look comes back)
//   dwmxctl status
//   dwmxctl guard N   dev safety net: for N seconds, kill dwm.exe if it stops presenting for 4 s (Windows restarts it
//                     clean, without dwmx). Returns once the detached guard is running. Log: guard.log
//   dwmxctl guardtest freeze dwm.exe for at most 12 s to prove that the guard works
//   dwmxctl portal    draws the portals of [animations] close = portal; started by the agent when that is on
//   dwmxctl watch     autostart agent (built windowless as dwmxd.exe): loads the engine into every new dwm.exe of
//                     this session, refreshes symbols after Windows updates, backs off if DWM keeps crashing
#include "portal.h"
#include <windows.h>
#include <tlhelp32.h>
#include <dbghelp.h>
#include <aclapi.h>
#include <sddl.h>
#include <cstdio>
#include <io.h>
#include <cstdarg>
#include <string>
#include <vector>
#include <ctime>

static std::wstring DataDir() {
    wchar_t p[MAX_PATH];
    GetEnvironmentVariableW(L"ProgramData", p, MAX_PATH);
    return std::wstring(p) + L"\\dwmx";
}

static std::wstring SelfDir() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    *wcsrchr(p, L'\\') = 0;
    return p;
}

static bool EnableDebugPrivilege() {
    HANDLE tok;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) return false;
    TOKEN_PRIVILEGES tp{ 1 };
    LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &tp.Privileges[0].Luid);
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    AdjustTokenPrivileges(tok, FALSE, &tp, 0, nullptr, nullptr);
    bool ok = GetLastError() == ERROR_SUCCESS;
    CloseHandle(tok);
    return ok;
}

static DWORD DwmPid() {
    DWORD sess = 0, pid = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &sess);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W pe{ sizeof pe };
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        DWORD s = 0;
        if (_wcsicmp(pe.szExeFile, L"dwm.exe") == 0 && ProcessIdToSessionId(pe.th32ProcessID, &s) && s == sess) pid = pe.th32ProcessID;
    }
    CloseHandle(snap);
    return pid;
}

// Every load uses a fresh copy (bin\dwmx-<n>.dll): a previous copy may stay pinned, inert, inside dwm.exe.
// Returns the copy whose engine is live: the newest dwmx-*.dll module.
static HMODULE RemoteModule(DWORD pid, std::wstring* path = nullptr) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
    if (snap == INVALID_HANDLE_VALUE) return nullptr;
    MODULEENTRY32W me{ sizeof me };
    HMODULE r = nullptr;
    std::wstring best;
    for (BOOL ok = Module32FirstW(snap, &me); ok; ok = Module32NextW(snap, &me))
        if (_wcsnicmp(me.szModule, L"dwmx-", 5) == 0 && _wcsicmp(me.szModule, best.c_str()) > 0) { best = me.szModule; r = me.hModule; if (path) *path = me.szExePath; }
    CloseHandle(snap);
    return r;
}

static bool EngineAlive() {
    HANDLE m = OpenFileMappingW(FILE_MAP_READ, FALSE, L"Local\\dwmx-state-v1");
    if (!m) return false;
    auto v = (const LONG*)MapViewOfFile(m, FILE_MAP_READ, 0, 0, 16);
    bool alive = v && v[2] != 0;   // DwmxShared::enginePid
    if (v) UnmapViewOfFile(v);
    CloseHandle(m);
    return alive;
}

static DWORD RunRemote(HANDLE proc, void* fn, void* arg, DWORD timeout = 15000) {
    HANDLE t = CreateRemoteThread(proc, nullptr, 0, (LPTHREAD_START_ROUTINE)fn, arg, 0, nullptr);
    if (!t) { wprintf(L"CreateRemoteThread: %lu\n", GetLastError()); return (DWORD)-1; }
    DWORD code = (DWORD)-1;
    if (WaitForSingleObject(t, timeout) == WAIT_OBJECT_0) GetExitCodeThread(t, &code);
    else wprintf(L"remote thread timed out\n");
    CloseHandle(t);
    return code;
}

// ---- symbols ----
struct Want { const wchar_t* name; DWORD64 rva = 0; int count = 0; };
static std::vector<Want>* g_want;
static DWORD64 g_base;

static BOOL CALLBACK SymCb(PSYMBOL_INFOW s, ULONG, PVOID) {
    for (Want& w : *g_want)
        if (wcscmp(s->Name, w.name) == 0) { if (!w.count++) w.rva = s->Address - g_base; }
    return TRUE;
}

// Resolves the wanted names in one system DLL and writes them to symbols.ini under [<dll>-<timestamp>-<size>].
static int ResolveModule(HANDLE h, const std::wstring& dir, const wchar_t* dll, std::vector<Want>& want) {
    wchar_t sysdir[MAX_PATH]; GetSystemDirectoryW(sysdir, MAX_PATH);
    std::wstring path = std::wstring(sysdir) + L"\\" + dll;
    g_base = SymLoadModuleExW(h, nullptr, path.c_str(), nullptr, 0x10000000, 0, nullptr, 0);
    if (!g_base) { wprintf(L"SymLoadModule %s: %lu\n", dll, GetLastError()); return 1; }
    g_want = &want;
    SymEnumSymbolsW(h, g_base, L"*", SymCb, nullptr);
    SymUnloadModule64(h, g_base);
    // Section name must match what the engine computes from the loaded module.
    HMODULE m = LoadLibraryExW(path.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
    auto nt = (IMAGE_NT_HEADERS*)((char*)m + ((IMAGE_DOS_HEADER*)m)->e_lfanew);
    wchar_t sect[64], low[32];
    wcscpy_s(low, dll); _wcslwr_s(low);
    swprintf(sect, 64, L"%s-%08X-%08X", low, nt->FileHeader.TimeDateStamp, nt->OptionalHeader.SizeOfImage);
    FreeLibrary(m);
    std::wstring ini = dir + L"\\symbols.ini";
    WritePrivateProfileStringW(sect, nullptr, nullptr, ini.c_str());
    int missing = 0;
    for (Want& w : want) {
        if (!w.count) { wprintf(L"  MISSING %s\n", w.name); missing++; continue; }
        wchar_t v[32]; swprintf(v, 32, L"%llx", w.rva);
        WritePrivateProfileStringW(sect, w.name, v, ini.c_str());
        wprintf(L"  %-48s %s%s\n", w.name, v, w.count > 1 ? L"  (overloaded, first taken)" : L"");
    }
    wprintf(L"[%s] -> %s\n", sect, ini.c_str());
    return missing;
}

static int Symbols() {
    std::wstring dir = DataDir();
    std::wstring self = SelfDir();
    // Prefer the dbghelp/symsrv next to us (Windows Kits copies); system dbghelp lacks symsrv.
    SetDllDirectoryW(self.c_str());
    std::wstring sp = L"srv*" + dir + L"\\symcache*https://msdl.microsoft.com/download/symbols";
    HANDLE h = GetCurrentProcess();
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_FAVOR_COMPRESSED);
    if (!SymInitializeW(h, sp.c_str(), FALSE)) { wprintf(L"SymInitialize: %lu\n", GetLastError()); return 1; }
    std::vector<Want> udwm = {
        { L"CTopLevelWindow::GetRadiusFromCornerStyle" }, { L"CTopLevelWindow::GetRoundedBorderColor" },
        { L"CTopLevelWindow::TreatAsActiveWindow" }, { L"CWindowBorder::GetShadowParameters" },
        { L"CTopLevelWindow::UpdateWindowVisuals" }, { L"CTopLevelWindow::GetWindowData" },
        { L"CWindowList::FindWindowDataByHwnd" }, { L"CWindowData::OnColorizationUpdated" },
        { L"CDesktopManager::s_pDesktopManagerInstance" }, { L"CDesktopManager::s_csDwmInstance" },
        { L"CAcrylicSystemBackdropVisual::GetActiveBrush" }, { L"CMicaSystemBackdropVisual::GetActiveBrush" },
        { L"CLightMicaSystemBackdropVisual::GetActiveBrush" }, { L"CTopLevelWindow::GetEffectiveSystemBackdropType" },
        { L"CSystemBackdropVisual::SetState" },
        { L"CTopLevelWindow3D::CreateTransformMatrix" }, { L"CTopLevelWindow3D::EnsureSecondaryWindowRepresentation" }, { L"CTopLevelWindow3D::GetAnimationIds" }, { L"CTopLevelWindow3D::~CTopLevelWindow3D" }, { L"CTopLevelWindow3D::ConvertTimingFunctionToInterpolationParameters" }, { L"CVisual::SendSetOpacity" }, { L"CTopLevelWindow3D::EnsureRenderData" }, { L"CDrawBitmapInstruction::Create" }, { L"CCachedVisualImageProxy::Update" }, { L"CVisualProxy::SetClip" }, { L"CTopLevelWindow3D::OnOffsetUpdated" }, { L"CTopLevelWindow3D::StartAnimation" }, { L"CTopLevelWindow3D::ValidateVisual" }, { L"CDesktopManager::RegisterForGlobalTimeChangeNotification" }, { L"CDesktopManager::UnregisterForGlobalTimeChangeNotification" }, { L"CTopLevelWindow::ShowWindow" }, { L"CCompositor::CreateMeshGeometry2dProxy" }, { L"CMeshGeometry2dProxy::Update" }, { L"CCompositor::CreateGeometry2dGroupProxy" }, { L"CGeometry2dGroupProxy::Update" }, { L"CDrawMesh2DInstruction::Create" }, { L"CRenderDataVisual::ClearInstructions" }, { L"CBaseObject::Release" }, { L"CTopLevelWindow3D::StopAnimation" }, { L"CVisual::Unhide" }, { L"CCompositor::CreateMatrixTransformProxy" }, { L"CMatrixTransformProxy::Update" }, { L"CVisualProxy::SetTransform" }, { L"CDesktopManager::PostStartAnimations" }, { L"CTopLevelWindow::OnOffsetUpdated" }, { L"CTopLevelWindow::OnWindowSizeUpdated" }, { L"CTopLevelWindow::OnGlobalTimeUpdated" }, { L"CWindowList::OnWindowDataDestroyed" },
    };
    std::vector<Want> core = {
        { L"CExternalEffectGraph::Render" }, { L"CBlurRenderingGraph::`vftable'" },
        { L"CDrawingContext::SetEffectInputToTransparentBlack" }, { L"CDrawingContext::GetWindowBackgroundTreatmentEffectInput" }, { L"CVisual::GetBackdropVisualImage" }, { L"CBackdropVisualImage::CanUseAsEffectInput" }, { L"CDesktopTree::`vftable'" },
        { L"CDrawListBitmap::GetShaderResourceView" }, { L"CDrawingContext::FlushD2D" }, { L"CDrawingContext::PushOffScreenRenderingLayer" }, { L"CDrawListBitmap::GetSize" },
    };
    int missing = ResolveModule(h, dir, L"uDWM.dll", udwm) + ResolveModule(h, dir, L"dwmcore.dll", core);
    SymCleanup(h);
    return missing ? 1 : 0;
}

// ---- install ----
static bool GrantSid(const std::wstring& path, const wchar_t* sidStr, DWORD access, DWORD inherit) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    PACL oldAcl = nullptr, newAcl = nullptr;
    if (GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &oldAcl, nullptr, &sd) != ERROR_SUCCESS) return false;
    PSID sid = nullptr;
    ConvertStringSidToSidW(sidStr, &sid);
    EXPLICIT_ACCESSW ea{};
    ea.grfAccessPermissions = access;
    ea.grfAccessMode = GRANT_ACCESS;
    ea.grfInheritance = inherit;
    ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    ea.Trustee.ptstrName = (LPWSTR)sid;
    bool ok = SetEntriesInAclW(1, &ea, oldAcl, &newAcl) == ERROR_SUCCESS &&
              SetNamedSecurityInfoW((LPWSTR)path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, newAcl, nullptr) == ERROR_SUCCESS;
    LocalFree(newAcl); LocalFree(sid); LocalFree(sd);
    return ok;
}

// Window Manager group (DWM-n virtual accounts): read+execute, plus write for engine.log.
// Data dir: only admins/SYSTEM may write (dwm.exe loads code from here); users read; DWM writes its log.
static bool LockDown(const std::wstring& dir) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;BU)(A;OICI;0x1301bf;;;S-1-5-90-0)", SDDL_REVISION_1, &sd, nullptr)) return false;
    BOOL present = FALSE, def = FALSE; PACL acl = nullptr;
    GetSecurityDescriptorDacl(sd, &present, &acl, &def);
    bool ok = SetNamedSecurityInfoW((LPWSTR)dir.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr, acl, nullptr) == ERROR_SUCCESS;
    LocalFree(sd);
    return ok;
}

static bool GrantDwm(const std::wstring& path) {
    return GrantSid(path, L"S-1-5-90-0", FILE_GENERIC_READ | FILE_GENERIC_EXECUTE | FILE_GENERIC_WRITE, SUB_CONTAINERS_AND_OBJECTS_INHERIT);
}

static const char kDefaultIni[] =
    "; dwmx settings. Saved changes apply live.\r\n"
    "; Keys: corner_radius (DIPs, 0 = square), border_color / border_color_inactive (#RRGGBB, #RRGGBBAA, none),\r\n"
    ";       shadow_size, shadow_offset, shadow_opacity, shadow_opacity_inactive (multipliers, 1 = stock), excluded = 1\r\n"
    "; Per program: a section like [app:notepad.exe] with the same keys.\r\n"
    "\r\n[global]\r\n"
    "; corner_radius = 12\r\n"
    "; border_color = #5B8CFF\r\n"
    "; border_color_inactive = #FFFFFF20\r\n"
    "; shadow_size = 1.0\r\n"
    "; shadow_opacity = 1.0\r\n";

static int Install() {
    std::wstring dir = DataDir();
    CreateDirectoryW(dir.c_str(), nullptr);
    if (!LockDown(dir) && !GrantDwm(dir)) wprintf(L"warning: could not set access rights on %s\n", dir.c_str());
    std::wstring src = SelfDir() + L"\\dwmx.dll", dst = dir + L"\\dwmx.dll";
    if (!CopyFileW(src.c_str(), dst.c_str(), FALSE)) {
        // In use by dwm.exe: move the old one aside, it is deleted on next reboot.
        std::wstring old = dst + L".old" + std::to_wstring(GetTickCount64());
        if (!MoveFileExW(dst.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING) || !CopyFileW(src.c_str(), dst.c_str(), FALSE)) {
            wprintf(L"copy %s -> %s failed: %lu\n", src.c_str(), dst.c_str(), GetLastError()); return 1;
        }
        MoveFileExW(old.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    }
    std::wstring ini = dir + L"\\dwmx.ini";
    if (GetFileAttributesW(ini.c_str()) == INVALID_FILE_ATTRIBUTES) {
        HANDLE f = CreateFileW(ini.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
        DWORD w; WriteFile(f, kDefaultIni, sizeof kDefaultIni - 1, &w, nullptr); CloseHandle(f);
    }
    // The settings file is edited without elevation: give the interactive users write access to it.
    GrantSid(ini, L"S-1-5-4", FILE_GENERIC_READ | FILE_GENERIC_WRITE | DELETE, NO_INHERITANCE);
    wprintf(L"installed to %s\n", dir.c_str());
    return Symbols();
}

// ---- start / stop ----
// from: the dll to load (default: the installed %ProgramData%\dwmx\dwmx.dll). A dev build is loaded this way without
// replacing the installed one, so the next boot (dwmxd watch) is back on the installed engine whatever happens.
static int Start(const std::wstring& from = L"") {
    EnableDebugPrivilege();
    DWORD pid = DwmPid();
    if (!pid) { wprintf(L"dwm.exe not found\n"); return 1; }
    if (RemoteModule(pid) && EngineAlive()) { wprintf(L"already running in dwm.exe (pid %lu)\n", pid); return 0; }
    HANDLE p = OpenProcess(PROCESS_ALL_ACCESS, FALSE, pid);
    if (!p) { wprintf(L"OpenProcess(dwm %lu): %lu - run elevated\n", pid, GetLastError()); return 1; }
    std::wstring bin = DataDir() + L"\\bin";
    CreateDirectoryW(bin.c_str(), nullptr);
    std::wstring dll = bin + L"\\dwmx-" + std::to_wstring(time(nullptr)) + L".dll";
    std::wstring src = from.empty() ? DataDir() + L"\\dwmx.dll" : from;
    if (!CopyFileW(src.c_str(), dll.c_str(), FALSE)) { wprintf(L"copy to %s: %lu\n", dll.c_str(), GetLastError()); return 1; }
    SIZE_T bytes = (dll.size() + 1) * sizeof(wchar_t);
    void* mem = VirtualAllocEx(p, nullptr, bytes, MEM_COMMIT, PAGE_READWRITE);
    WriteProcessMemory(p, mem, dll.c_str(), bytes, nullptr);
    void* ll = (void*)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW");
    DWORD r = RunRemote(p, ll, mem);
    VirtualFreeEx(p, mem, 0, MEM_RELEASE);
    CloseHandle(p);
    if (!r) { wprintf(L"LoadLibrary in dwm.exe failed\n"); return 1; }
    wprintf(L"loaded into dwm.exe (pid %lu). Log: %s\\engine.log\n", pid, DataDir().c_str());
    return 0;
}

static int Stop() {
    EnableDebugPrivilege();
    DWORD pid = DwmPid();
    std::wstring remotePath;
    HMODULE remote = pid ? RemoteModule(pid, &remotePath) : nullptr;
    if (!remote || !EngineAlive()) { wprintf(L"not running\n"); return 0; }
    HANDLE p = OpenProcess(PROCESS_ALL_ACCESS, FALSE, pid);
    if (!p) { wprintf(L"OpenProcess: %lu\n", GetLastError()); return 1; }
    HMODULE local = LoadLibraryExW(remotePath.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
    auto stop = (char*)GetProcAddress(local, "DwmxEngineStop");
    if (!stop) { wprintf(L"DwmxEngineStop export not found\n"); return 1; }
    void* remoteStop = (char*)remote + (stop - (char*)local);
    FreeLibrary(local);
    RunRemote(p, remoteStop, nullptr);
    RunRemote(p, (void*)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "FreeLibrary"), remote);
    CloseHandle(p);
    std::wstring still;
    RemoteModule(pid, &still);
    wprintf(still == remotePath ? L"engine stopped; dll stays mapped (pinned) until DWM restarts\n" : L"unloaded\n");
    if (still != remotePath) DeleteFileW(remotePath.c_str());
    return 0;
}

static int Status() {
    EnableDebugPrivilege();
    DWORD pid = DwmPid();
    wprintf(L"dwm.exe pid %lu, dwmx %s\n", pid, EngineAlive() ? L"running" : L"not running");
    return 0;
}

// ---- watch (autostart) ----
static std::wstring ModuleSection(const wchar_t* dll) {
    wchar_t sysdir[MAX_PATH]; GetSystemDirectoryW(sysdir, MAX_PATH);
    std::wstring path = std::wstring(sysdir) + L"\\" + dll;
    HMODULE m = LoadLibraryExW(path.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
    if (!m) return L"";
    auto nt = (IMAGE_NT_HEADERS*)((char*)m + ((IMAGE_DOS_HEADER*)m)->e_lfanew);
    wchar_t sect[64], low[32];
    wcscpy_s(low, dll); _wcslwr_s(low);
    swprintf(sect, 64, L"%s-%08X-%08X", low, nt->FileHeader.TimeDateStamp, nt->OptionalHeader.SizeOfImage);
    FreeLibrary(m);
    return sect;
}

static bool SymbolsCurrent() {
    std::wstring ini = DataDir() + L"\\symbols.ini";
    for (const wchar_t* dll : { L"uDWM.dll", L"dwmcore.dll" }) {
        wchar_t buf[64];
        std::wstring sect = ModuleSection(dll);
        if (sect.empty() || !GetPrivateProfileStringW(sect.c_str(), nullptr, L"", buf, 64, ini.c_str())) return false;
    }
    return true;
}

static void WatchLog(const wchar_t* fmt, ...) {
    std::wstring path = DataDir() + L"\\watch.log";
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"a, ccs=UTF-8") || !f) return;
    SYSTEMTIME t; GetLocalTime(&t);
    fwprintf(f, L"%04d-%02d-%02d %02d:%02d:%02d  ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    va_list a; va_start(a, fmt); vfwprintf(f, fmt, a); va_end(a);
    fwprintf(f, L"\n");
    fclose(f);
}

// A uDWM build where loading the engine crashed DWM twice is skipped until the next Windows update or reinstall.
static std::wstring StatePath() { return DataDir() + L"\\watch.ini"; }

static bool SpawnDetached(const std::wstring& args);
// The portals live in their own process: whatever happens there, the agent and DWM go on.
static void KeepPortalHost() {
    static ULONGLONG next;
    ULONGLONG now = GetTickCount64();
    if (now < next || !PortalWanted()) return;
    if (HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, DWMX_PORTAL_HOST)) { CloseHandle(m); return; }
    next = now + 15000;
    SpawnDetached(L"portal");
}

static int Watch() {
    HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\dwmx-watch");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    (void)single;
    DWORD lastPid = 0, loadedPid = 0, triedPid = 0;
    ULONGLONG pidSeen = 0, loadedAt = 0, symRetry = 0;
    bool debug = EnableDebugPrivilege();   // needed to see dwm.exe's session at all
    WatchLog(L"watch started%s", debug ? L"" : L" (no debug privilege: not elevated?)");
    int noDwm = 0;
    for (;; Sleep(2000)) {
        KeepPortalHost();
        DWORD pid = DwmPid();
        if (!pid) { if (++noDwm == 15) WatchLog(L"no dwm.exe found in this session"); continue; }
        noDwm = 0;
        ULONGLONG now = GetTickCount64();
        std::wstring build = ModuleSection(L"uDWM.dll");
        if (pid != lastPid) {
            if (lastPid && loadedPid == lastPid && now - loadedAt < 60000) {
                int crashes = GetPrivateProfileIntW(build.c_str(), L"crashes", 0, StatePath().c_str()) + 1;
                WritePrivateProfileStringW(build.c_str(), L"crashes", std::to_wstring(crashes).c_str(), StatePath().c_str());
                WatchLog(L"dwm.exe restarted %llu s after loading the engine (%d)", (now - loadedAt) / 1000, crashes);
            }
            lastPid = pid; pidSeen = now;
        }
        if (pid == triedPid) continue;                 // one load per dwm.exe: "dwmxctl stop" stays stopped
        if (now - pidSeen < 5000) continue;            // let a fresh DWM settle first
        if (GetPrivateProfileIntW(build.c_str(), L"crashes", 0, StatePath().c_str()) >= 2) {
            WatchLog(L"not loading: DWM crashed twice with this Windows build (%s)", build.c_str());
            triedPid = pid; continue;
        }
        if (EngineAlive()) { triedPid = pid; continue; }
        if (!SymbolsCurrent()) {
            if (now < symRetry) continue;
            WatchLog(L"downloading symbols for %s", build.c_str());
            Symbols();
            if (!SymbolsCurrent()) { WatchLog(L"symbols not available yet, retrying in a minute"); symRetry = now + 60000; continue; }
        }
        triedPid = pid;
        if (Start() == 0) { loadedPid = pid; loadedAt = GetTickCount64(); WatchLog(L"loaded into dwm.exe %lu", pid); }
        else WatchLog(L"could not load into dwm.exe %lu", pid);
    }
}

// ---- guard (development) ----
static void GuardLog(const wchar_t* fmt, ...) {
    FILE* f = _wfopen((DataDir() + L"\\guard.log").c_str(), L"a+, ccs=UTF-8");
    if (!f) f = _fdopen(_dup(1), "w");   // not elevated: dry runs print instead
    if (!f) return;
    SYSTEMTIME t; GetLocalTime(&t);
    fwprintf(f, L"%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list a; va_start(a, fmt); vfwprintf(f, fmt, a); va_end(a);
    fputwc(L'\n', f); fclose(f);
}

static volatile LONG64 g_lastFlush;
static DWORD WINAPI FlushLoop(void* fn) {
    for (;;) {
        // Returns after DWM's next frame, or with an error while DWM restarts. Never returns while DWM is hung.
        if (FAILED(((HRESULT(WINAPI*)())fn)())) Sleep(50);
        InterlockedExchange64(&g_lastFlush, (LONG64)GetTickCount64());
    }
}

static int GuardRun(DWORD seconds, bool dry) {
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, L"dwmx-guard-ready");
    EnableDebugPrivilege();
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    DWORD pid = DwmPid();
    // Opened up front, so that nothing but TerminateProcess is left to do when DWM hangs.
    HANDLE p = OpenProcess(dry ? PROCESS_QUERY_LIMITED_INFORMATION : PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
    if (!p && !dry) { GuardLog(L"cannot open dwm %lu: %lu", pid, GetLastError()); return 1; }
    void* flush = (void*)GetProcAddress(LoadLibraryW(L"dwmapi.dll"), "DwmFlush");
    InterlockedExchange64(&g_lastFlush, (LONG64)GetTickCount64());
    CreateThread(nullptr, 0, FlushLoop, flush, 0, nullptr);
    GuardLog(L"guarding dwm %lu for %lu s%s", pid, seconds, dry ? L" (dry)" : L"");
    SetEvent(ready);
    ULONGLONG end = GetTickCount64() + seconds * 1000ull;
    LONG64 worst = 0;
    int rc = 0;
    while (GetTickCount64() < end) {
        if (p && !dry && WaitForSingleObject(p, 100) == WAIT_OBJECT_0) { GuardLog(L"dwm %lu exited by itself", pid); rc = 3; break; }
        if (dry) Sleep(100);
        LONG64 gap = (LONG64)GetTickCount64() - g_lastFlush;
        if (gap > worst) worst = gap;
        if (!dry && gap > 4000) {
            BOOL ok = TerminateProcess(p, 1);
            GuardLog(L"HANG: no frame for %lld ms, dwm %lu killed: %d (%lu)", gap, pid, ok, ok ? 0 : GetLastError());
            rc = 4; break;
        }
    }
    GuardLog(L"guard ends, longest gap %lld ms", worst);
    ResetEvent(ready);
    return rc;
}

static bool SpawnDetached(const std::wstring& args) {
    wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(self) + L"\" " + args;
    STARTUPINFOW si{ sizeof si }; PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS, nullptr, nullptr, &si, &pi)) return false;
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return true;
}

static int Guard(DWORD seconds) {
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, L"dwmx-guard-ready");
    ResetEvent(ready);
    if (!SpawnDetached(L"guardrun " + std::to_wstring(seconds)) || WaitForSingleObject(ready, 5000) != WAIT_OBJECT_0) {
        wprintf(L"guard did NOT start\n"); return 1;
    }
    wprintf(L"guard running\n");
    return 0;
}

static int GuardTest() {
    EnableDebugPrivilege();
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    auto suspend = (LONG(NTAPI*)(HANDLE))GetProcAddress(nt, "NtSuspendProcess");
    auto resume = (LONG(NTAPI*)(HANDLE))GetProcAddress(nt, "NtResumeProcess");
    DWORD pid = DwmPid();
    HANDLE p = OpenProcess(PROCESS_SUSPEND_RESUME | SYNCHRONIZE, FALSE, pid);
    if (!p) { GuardLog(L"test: cannot open dwm"); return 1; }
    GuardLog(L"test: freezing dwm %lu", pid);
    suspend(p);
    bool died = WaitForSingleObject(p, 12000) == WAIT_OBJECT_0;
    if (!died) resume(p);
    GuardLog(died ? L"test: dwm was killed, guard works" : L"test: guard FAILED, dwm resumed");
    Sleep(2000);
    GuardLog(L"test: dwm is now %lu", DwmPid());
    return died ? 0 : 1;
}

int wmain(int argc, wchar_t** argv) {
    std::wstring cmd = argc > 1 ? argv[1] : L"";
    if (cmd == L"install") return Install();
    if (cmd == L"symbols") return Symbols();
    if (cmd == L"start") return Start(argc > 2 ? argv[2] : L"");
    if (cmd == L"stop") return Stop();
    if (cmd == L"status") return Status();
    if (cmd == L"watch") return Watch();
    if (cmd == L"portal") return PortalHost(argc > 2 && !wcscmp(argv[2], L"test"));   // test: whatever the settings say
    if (cmd == L"guard") return Guard(argc > 2 ? _wtoi(argv[2]) : 600);
    if (cmd == L"guardrun") return GuardRun(argc > 2 ? _wtoi(argv[2]) : 600, argc > 3);
    if (cmd == L"guardtest") return GuardTest();
    wprintf(L"usage: dwmxctl install | symbols | start | stop | status | watch\n");
    return 2;
}
