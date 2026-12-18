// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <windows.h>
#include <string>
#include <unordered_map>
#include "material.h"

enum { BACKDROP_STOCK = 0, BACKDROP_GLASS = 1, BACKDROP_NONE = 2 };

struct ShadowRule {
    bool hasSize = false; float size = 1;               // multiplier of the blur radius
    bool hasOffset = false; float offset = 1;           // multiplier of the vertical offset
    bool hasOpacityActive = false; float opacityActive = 1;     // multipliers
    bool hasOpacityInactive = false; float opacityInactive = 1;
    void Merge(const ShadowRule& o) {
        if (o.hasSize) { hasSize = true; size = o.size; }
        if (o.hasOffset) { hasOffset = true; offset = o.offset; }
        if (o.hasOpacityActive) { hasOpacityActive = true; opacityActive = o.opacityActive; }
        if (o.hasOpacityInactive) { hasOpacityInactive = true; opacityInactive = o.opacityInactive; }
    }
};

struct Rule {
    bool hasExcluded = false; bool excluded = false;
    bool hasRadius = false; float radius = 0;
    bool hasBorder = false; DWORD border = 0;
    bool hasBorderInactive = false; DWORD borderInactive = 0;
    ShadowRule shadow;
    bool hasBackdrop = false; int backdrop = BACKDROP_STOCK;
    bool hasMaterial = false; MaterialParams material;
};

struct Config {
    Rule global;
    std::unordered_map<std::wstring, Rule> apps;   // key = lower-case exe name
};

Config LoadConfig(const wchar_t* iniPath);
