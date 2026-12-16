// dwmx.h - public API of dwmx.dll. Mirrors dwmapi: DwmxSetWindowAttribute(hwnd, attr, &value, sizeof value).
// Link dwmx.lib or LoadLibrary("dwmx.dll"). Works only while the dwmx engine is loaded into dwm.exe
// (DwmxIsEngineRunning). Any window of any process may be targeted, like DwmSetWindowAttribute on your own.
#pragma once
#include <windows.h>

#ifdef DWMX_BUILD
#define DWMXAPI EXTERN_C __declspec(dllexport) HRESULT WINAPI
#else
#define DWMXAPI EXTERN_C __declspec(dllimport) HRESULT WINAPI
#endif

// Colors are 0xAARRGGBB. DWMX_COLOR_DEFAULT = let dwmx config / the system decide. Alpha 0 = no border.
#define DWMX_COLOR_DEFAULT 0x00FFFFFEu

typedef enum DWMXWINDOWATTRIBUTE {
    DWMXWA_CORNER_RADIUS = 1,        // float, in DIPs (96 dpi pixels). < 0 = default. 0 = square.
    DWMXWA_BORDER_COLOR = 2,         // DWORD ARGB, active window
    DWMXWA_BORDER_COLOR_INACTIVE = 3,// DWORD ARGB, inactive window
    DWMXWA_SHADOW = 4,               // DWMX_SHADOW
    DWMXWA_BACKDROP = 5,             // DWMX_BACKDROP (engine stage 2)
    DWMXWA_ANIMATIONS = 6,           // DWMX_ANIMATIONS (engine stage 3)
    DWMXWA_EXCLUDED = 7,             // BOOL: dwmx leaves this window entirely to stock DWM
    DWMXWA_LAST
} DWMXWINDOWATTRIBUTE;

typedef struct DWMX_SHADOW {
    float radius;          // blur radius in DIPs, < 0 = default
    float offsetY;         // DIPs, NAN = default
    float opacityActive;   // 0..1, < 0 = default
    float opacityInactive; // 0..1, < 0 = default
} DWMX_SHADOW;

typedef enum DWMX_BACKDROP_KIND {
    DWMXBD_DEFAULT = 0,    // whatever the app/system asked for
    DWMXBD_NONE = 1,
    DWMXBD_GLASS = 2,      // dwmx material: wide high-quality blur + tint + luminosity + grain
} DWMX_BACKDROP_KIND;

typedef struct DWMX_BACKDROP {
    DWORD kind;            // DWMX_BACKDROP_KIND
    float blurRadius;      // DIPs
    float saturation;      // 1 = unchanged
    DWORD tint;            // ARGB, alpha = tint strength
    float luminosity;      // 0..1 white/black lift
    float grain;           // 0..1 noise amount
} DWMX_BACKDROP;

typedef struct DWMX_ANIMATIONS {
    DWORD enabled;         // 0 = no open/close/minimize animations, 1 = dwmx curves, 2 = stock
    float durationScale;   // 1 = default
} DWMX_ANIMATIONS;

// Same contract as DwmSetWindowAttribute. E_INVALIDARG on wrong size, HRESULT_FROM_WIN32(ERROR_SERVICE_NOT_ACTIVE)
// if the engine is not loaded.
DWMXAPI DwmxSetWindowAttribute(HWND hwnd, DWORD attribute, LPCVOID value, DWORD size);
// Returns what was set through the API (not the effective value). S_FALSE = never set.
DWMXAPI DwmxGetWindowAttribute(HWND hwnd, DWORD attribute, PVOID value, DWORD size);
// Forget every attribute set for hwnd.
DWMXAPI DwmxResetWindow(HWND hwnd);
// S_OK when the engine runs inside dwm.exe, S_FALSE otherwise. version receives the engine protocol version.
DWMXAPI DwmxIsEngineRunning(DWORD* version);
