#pragma once
#include <windows.h>

struct GenieConfig {
    bool enabled = false;      // [animations] minimize = genie
    bool log = false;
    DWORD duration = 520;      // ms (the theme storyboard is set to the same length)
    float neckPhase = 0.45f;   // share of the animation in which the funnel forms
    int grid = 20;             // mesh cells per side
    int test = 0;              // 1: mesh stays undeformed (debug)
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
    void* CreateMeshGeometry2dProxy;
    void* MeshGeometry2dUpdate;
    void* CreateGeometry2dGroupProxy;
    void* Geometry2dGroupUpdate;
    void* DrawMesh2DCreate;
    void* ClearInstructions;
    void* Release;
    void** DesktopManagerInstance;
};

using GenieHook = bool (*)(void* target, void* detour, void** orig, const wchar_t* name);
bool GenieStart(const GenieSyms& syms, GenieHook hook);
void GenieSetConfig(const GenieConfig& c);
void GenieStop();
