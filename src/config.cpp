// SPDX-License-Identifier: GPL-2.0-or-later
// dwmx.ini reader.
//   [global]                 applies to every window
//   [app:notepad.exe]        overrides for one program
// Keys (all optional, missing = system default):
//   corner_radius = 12            DIPs; 0 = square
//   border_color = #RRGGBB | #AARRGGBB | none
//   border_color_inactive = ...
//   shadow_size = 1.0             multiplier
//   shadow_offset = 1.0           multiplier
//   shadow_opacity = 1.0          multiplier, active windows
//   shadow_opacity_inactive = 1.0 multiplier, inactive windows
//   excluded = 1                  leave this program to stock DWM
//   backdrop = glass | stock      glass replaces Mica/Acrylic of windows that use a system backdrop
//   glass_blur = 90               visible blur radius in px
//   glass_saturation = 1.7
//   glass_tint_dark = #161A222A   #RRGGBBAA, alpha = tint strength (dark theme windows)
//   glass_tint_light = #F4F6FA40
//   glass_luminosity = 0.10       lift toward the theme base color
//   glass_grain = 0.025
//   glass_inactive = 1            keep the glass on inactive windows (stock: solid color)
#include "config.h"
#include <cwchar>
#include <cwctype>
#include <vector>

static std::wstring Get(const wchar_t* sect, const wchar_t* key, const wchar_t* ini) {
    wchar_t buf[256];
    GetPrivateProfileStringW(sect, key, L"", buf, 256, ini);
    std::wstring s = buf;
    if (size_t c = s.find(L';'); c != std::wstring::npos) s.resize(c);
    while (!s.empty() && iswspace(s.back())) s.pop_back();
    size_t i = 0; while (i < s.size() && iswspace(s[i])) i++;
    return s.substr(i);
}

static bool Float(const std::wstring& s, float* out) {
    if (s.empty()) return false;
    wchar_t* end; float v = wcstof(s.c_str(), &end);
    if (end == s.c_str()) return false;
    *out = v; return true;
}

static bool Color(const std::wstring& s, DWORD* out) {
    if (s.empty()) return false;
    if (_wcsicmp(s.c_str(), L"none") == 0) { *out = 0; return true; }
    if (s[0] != L'#') return false;
    DWORD v = wcstoul(s.c_str() + 1, nullptr, 16);
    if (s.size() == 7) *out = 0xFF000000u | v;          // #RRGGBB
    else if (s.size() == 9) *out = (v >> 8) | (v << 24); // #RRGGBBAA -> ARGB
    else return false;
    return true;
}

static Rule ReadRule(const wchar_t* sect, const wchar_t* ini) {
    Rule r;
    float f;
    if (Float(Get(sect, L"excluded", ini), &f)) { r.hasExcluded = true; r.excluded = f != 0; }
    if (Float(Get(sect, L"corner_radius", ini), &f) && f >= 0) { r.hasRadius = true; r.radius = f; }
    r.hasBorder = Color(Get(sect, L"border_color", ini), &r.border);
    r.hasBorderInactive = Color(Get(sect, L"border_color_inactive", ini), &r.borderInactive);
    if (Float(Get(sect, L"shadow_size", ini), &f) && f >= 0) { r.shadow.hasSize = true; r.shadow.size = f; }
    if (Float(Get(sect, L"shadow_offset", ini), &f)) { r.shadow.hasOffset = true; r.shadow.offset = f; }
    if (Float(Get(sect, L"shadow_opacity", ini), &f) && f >= 0) { r.shadow.hasOpacityActive = true; r.shadow.opacityActive = f; }
    if (Float(Get(sect, L"shadow_opacity_inactive", ini), &f) && f >= 0) { r.shadow.hasOpacityInactive = true; r.shadow.opacityInactive = f; }
    std::wstring b = Get(sect, L"backdrop", ini);
    if (_wcsicmp(b.c_str(), L"glass") == 0) { r.hasBackdrop = true; r.backdrop = BACKDROP_GLASS; }
    else if (_wcsicmp(b.c_str(), L"stock") == 0) { r.hasBackdrop = true; r.backdrop = BACKDROP_STOCK; }
    MaterialParams& m = r.material;
    bool any = false;
    if (Float(Get(sect, L"glass_blur", ini), &f) && f > 0) { m.blur = f / 3; any = true; }
    if (Float(Get(sect, L"glass_saturation", ini), &f) && f >= 0) { m.saturation = f; any = true; }
    any |= Color(Get(sect, L"glass_tint_dark", ini), &m.tintDark);
    any |= Color(Get(sect, L"glass_tint_light", ini), &m.tintLight);
    if (Float(Get(sect, L"glass_luminosity", ini), &f) && f >= 0) { m.luminosity = f; any = true; }
    if (Float(Get(sect, L"glass_grain", ini), &f) && f >= 0) { m.grain = f; any = true; }
    if (Float(Get(sect, L"glass_inactive", ini), &f)) { m.inactive = f != 0; any = true; }
    r.hasMaterial = any;
    return r;
}

Config LoadConfig(const wchar_t* ini) {
    Config c;
    c.global = ReadRule(L"global", ini);
    std::vector<wchar_t> names(32768);
    DWORD n = GetPrivateProfileSectionNamesW(names.data(), (DWORD)names.size(), ini);
    for (const wchar_t* p = names.data(); p < names.data() + n && *p; p += wcslen(p) + 1) {
        if (_wcsnicmp(p, L"app:", 4) != 0) continue;
        std::wstring exe = p + 4;
        for (auto& ch : exe) ch = towlower(ch);
        c.apps[exe] = ReadRule(p, ini);
    }
    return c;
}
