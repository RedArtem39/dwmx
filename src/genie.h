// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <windows.h>

struct GenieConfig {
    bool enabled = false;      // [animations] minimize = genie
    bool log = false;
    DWORD duration = 520;      // ms (the theme storyboard is set to the same length)
    float neckPhase = 0.45f;   // share of the animation in which the funnel forms
    int grid = 20;             // mesh cells per side
    int test = 0;              // 1: mesh stays undeformed (debug)
    bool wobbly = false;       // [animations] wobbly = on
    DWORD wobblySettle = 2500; // ms: safety cap for settling after the drag ends
    float wobblyStiffness = 260;   // springs between neighbouring control points
    float wobblyRestore = 35;      // pull of every point back to the window shape
    float wobblyDamping = 9;       // velocity damping per second
    bool wobblyLiveBlur = false;   // [blur] jelly: keep the blur inside a wobbling window live
    bool wobblyRealGlass = false;  // windows with blur: move the real window (stretch and lean, no bending), blur stays DWM's own
};

struct GenieSyms {
    void* CreateTransformMatrix;
    void* EnsureSecondaryWindowRepresentation;
    void* GetAnimationIds;
    void* SendSetOpacity;
    void* EnsureRenderData;
    void* DrawBitmapCreate;
    void* CviUpdate;
    void* SetClip;
    void* OnOffsetUpdated;
    void* StartAnimation;
    void* ValidateVisual;
    void* RegisterGlobalTime;
    void* UnregisterGlobalTime;
    void* TlwShowWindow;
    void* CreateMeshGeometry2dProxy;
    void* MeshGeometry2dUpdate;
    void* CreateGeometry2dGroupProxy;
    void* Geometry2dGroupUpdate;
    void* DrawMesh2DCreate;
    void* ClearInstructions;
    void* Release;
    void* StopAnimation;
    void* VisualUnhide;
    void* CreateMatrixTransformProxy;
    void* MatrixTransformUpdate;
    void* SetTransform;
    void* GetBackdropType;
    void** DesktopManagerInstance;
    CRITICAL_SECTION* DwmLock;
};

using GenieHook = bool (*)(void* target, void* detour, void** orig, const wchar_t* name);
bool GenieStart(const GenieSyms& syms, GenieHook hook);
void GenieSetConfig(const GenieConfig& c);
void GenieStop();
