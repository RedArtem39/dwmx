// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <windows.h>

// dwmx glass material: our own composition effect graph, built on DWM's compositor.
struct MaterialParams {
    float blur = 36;          // gaussian standard deviation in px (visible radius ~3x)
    float saturation = 1.7f;
    DWORD tintDark = 0x2A161A22;   // ARGB, alpha = tint strength
    DWORD tintLight = 0x40F4F6FA;
    float luminosity = 0.10f; // 0..1 lift toward the theme base color
    float grain = 0.025f;     // 0..1
    bool inactive = true;     // keep the material on inactive windows (stock DWM shows a solid color)
    bool operator==(const MaterialParams&) const = default;
};

// Returns an ABI ICompositionBrush* (owned by the material cache, valid until MaterialShutdown),
// built on the compositor of `stockBrush`. nullptr on failure (caller keeps the stock brush).
void* MaterialGetBrush(void* stockBrush, bool dark, const MaterialParams& p);
// Number of our effect-description objects still referenced (by DWM or us). 0 = safe to unload.
long MaterialLiveObjects();
void MaterialShutdown();
