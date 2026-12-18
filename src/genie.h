// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <windows.h>

// Minimize or restore drawn by dwmx on a mesh: [animations] minimize = genie | shrink | swirl | wave | squash | fall
struct MeshAnim {
    bool enabled = false;
    int style = 0;             // warp::Style
    DWORD duration = 520;      // ms (the theme storyboard is set to the same length)
    float amount = 1;          // strength of the effect, 0..2
    float curve[4] = { 0, 0, 1, 1 };
};

struct GenieConfig {
    MeshAnim minimize, restore;
    MeshAnim close;            // [animations] close = portal
    DWORD portalHold = 2000;   // ms the portal stays after the window is gone
    DWORD portalColor = 0;     // 0xRRGGBB
    bool log = false;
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
    void* Destructor;          // CTopLevelWindow3D::~CTopLevelWindow3D
    void** DesktopManagerInstance;
    CRITICAL_SECTION* DwmLock;
};

// Called on DWM's UI thread when a window starts falling into its portal. Must not block.
using PortalSink = void (*)(const RECT& window, DWORD pull, DWORD hold, DWORD color);
using GenieHook = bool (*)(void* target, void* detour, void** orig, const wchar_t* name);
bool GenieStart(const GenieSyms& syms, GenieHook hook, PortalSink portal);
void GenieSetConfig(const GenieConfig& c);
void GenieStop();
