// SPDX-License-Identifier: GPL-2.0-or-later
// Client side of dwmx.dll: the dwmapi-style exports. Used from any process.
#define DWMX_BUILD
#include "shared.h"
#include <cmath>

static DwmxShared* g_view;
static HANDLE g_event;
static SRWLOCK g_openLock = SRWLOCK_INIT;

static DwmxShared* Open() {
    if (g_view) return g_view;
    AcquireSRWLockExclusive(&g_openLock);
    if (!g_view) {
        HANDLE m = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, DWMX_SECTION);
        if (m) {
            auto v = (DwmxShared*)MapViewOfFile(m, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(DwmxShared));
            CloseHandle(m);
            if (v && v->magic == kDwmxMagic && v->protocol == DWMX_PROTOCOL) {
                g_event = OpenEventW(EVENT_MODIFY_STATE, FALSE, DWMX_EVENT);
                g_view = v;
            } else if (v) UnmapViewOfFile(v);
        }
    }
    ReleaseSRWLockExclusive(&g_openLock);
    return g_view;
}

static bool EngineAlive(DwmxShared* s) { return s && s->enginePid != 0; }

static DwmxSlot* FindSlot(DwmxShared* s, HWND hwnd, bool create) {
    LONG64 h = (LONG64)(ULONG_PTR)hwnd;
    size_t start = ((ULONG_PTR)hwnd >> 1) % DWMX_SLOTS;
    for (size_t i = 0; i < DWMX_SLOTS; i++) {
        DwmxSlot& sl = s->slots[(start + i) % DWMX_SLOTS];
        if (sl.hwnd == h) return &sl;
    }
    if (!create) return nullptr;
    for (size_t i = 0; i < DWMX_SLOTS; i++) {
        DwmxSlot& sl = s->slots[(start + i) % DWMX_SLOTS];
        if (sl.hwnd == 0 && InterlockedCompareExchange64(&sl.hwnd, h, 0) == 0) return &sl;
    }
    return nullptr;
}

static void LockSlot(DwmxSlot* sl) {
    for (;;) {
        LONG a = sl->seq;
        if (!(a & 1) && InterlockedCompareExchange(&sl->seq, a + 1, a) == a) return;
        YieldProcessor();
    }
}
static void UnlockSlot(DwmxSlot* sl) { InterlockedIncrement(&sl->seq); }

static void Notify(DwmxShared* s) {
    InterlockedIncrement(&s->generation);
    if (g_event) SetEvent(g_event);
}

static HRESULT CheckSize(DWORD attr, DWORD size) {
    DWORD need = 0;
    switch (attr) {
    case DWMXWA_CORNER_RADIUS: need = sizeof(float); break;
    case DWMXWA_BORDER_COLOR: case DWMXWA_BORDER_COLOR_INACTIVE: need = sizeof(DWORD); break;
    case DWMXWA_SHADOW: need = sizeof(DWMX_SHADOW); break;
    case DWMXWA_BACKDROP: need = sizeof(DWMX_BACKDROP); break;
    case DWMXWA_ANIMATIONS: need = sizeof(DWMX_ANIMATIONS); break;
    case DWMXWA_EXCLUDED: need = sizeof(BOOL); break;
    default: return E_INVALIDARG;
    }
    return size == need ? S_OK : E_INVALIDARG;
}

static void* Field(DwmxValues& v, DWORD attr) {
    switch (attr) {
    case DWMXWA_CORNER_RADIUS: return &v.radius;
    case DWMXWA_BORDER_COLOR: return &v.border;
    case DWMXWA_BORDER_COLOR_INACTIVE: return &v.borderInactive;
    case DWMXWA_SHADOW: return &v.shadow;
    case DWMXWA_BACKDROP: return &v.backdrop;
    case DWMXWA_ANIMATIONS: return &v.animations;
    case DWMXWA_EXCLUDED: return &v.excluded;
    }
    return nullptr;
}

DWMXAPI DwmxSetWindowAttribute(HWND hwnd, DWORD attribute, LPCVOID value, DWORD size) {
    if (!IsWindow(hwnd) || !value) return E_INVALIDARG;
    HRESULT hr = CheckSize(attribute, size);
    if (FAILED(hr)) return hr;
    if (attribute == DWMXWA_CORNER_RADIUS && !std::isfinite(*(const float*)value)) return E_INVALIDARG;
    DwmxShared* s = Open();
    if (!EngineAlive(s)) return HRESULT_FROM_WIN32(ERROR_SERVICE_NOT_ACTIVE);
    DwmxSlot* sl = FindSlot(s, hwnd, true);
    if (!sl) return E_OUTOFMEMORY;
    LockSlot(sl);
    memcpy(Field(sl->v, attribute), value, size);
    sl->v.mask |= 1u << attribute;
    UnlockSlot(sl);
    Notify(s);
    return S_OK;
}

DWMXAPI DwmxGetWindowAttribute(HWND hwnd, DWORD attribute, PVOID value, DWORD size) {
    if (!value) return E_INVALIDARG;
    HRESULT hr = CheckSize(attribute, size);
    if (FAILED(hr)) return hr;
    DwmxShared* s = Open();
    if (!EngineAlive(s)) return HRESULT_FROM_WIN32(ERROR_SERVICE_NOT_ACTIVE);
    DwmxSlot* sl = FindSlot(s, hwnd, false);
    DwmxValues v{};
    if (!sl || !DwmxReadSlot(*sl, (LONG64)(ULONG_PTR)hwnd, &v) || !(v.mask & (1u << attribute))) return S_FALSE;
    memcpy(value, Field(v, attribute), size);
    return S_OK;
}

DWMXAPI DwmxResetWindow(HWND hwnd) {
    DwmxShared* s = Open();
    if (!EngineAlive(s)) return HRESULT_FROM_WIN32(ERROR_SERVICE_NOT_ACTIVE);
    DwmxSlot* sl = FindSlot(s, hwnd, false);
    if (!sl) return S_FALSE;
    LockSlot(sl);
    sl->v = {};
    UnlockSlot(sl);
    Notify(s);   // engine refreshes the window, then frees slots with an empty mask
    return S_OK;
}

DWMXAPI DwmxIsEngineRunning(DWORD* version) {
    DwmxShared* s = Open();
    if (version) *version = s ? s->protocol : 0;
    return EngineAlive(s) ? S_OK : S_FALSE;
}
