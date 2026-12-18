# dwmx

Custom visuals for the Windows 11 desktop compositor. `dwmx.dll` is loaded into `dwm.exe` and hooks Microsoft's own window
code, so the effects apply to real windows of every program. The same DLL is also a small `dwmapi`-style API for apps.

> [!WARNING]
> This patches a live system process using undocumented internals. A bug here can freeze the whole desktop, and a
> Windows update can break it. Save your work before trying it, and don't use it on a machine you can't afford to reboot.

## Features

- **Wobbly windows**: windows bend like jelly while you drag them, and their blur stays live.
- **Genie** minimize and restore and five more styles (shrink, swirl, wave, squash, fall), plus custom open and close animations.
- **Portal** close: the window is twisted into a portal that stays in its place for two seconds, then collapses.
- **Dual Kawase blur** in place of the stock blur in Acrylic and Mica.
- **Own glass material** (blur, tint, luminosity, grain) for windows with a system backdrop.
- **Corners, borders and shadows**, globally or per program.

Settings live in `%ProgramData%\dwmx\dwmx.ini` and apply as soon as the file is saved. `dwmx-config.exe` edits them in a
window with live previews.

## Requirements

- 64-bit Windows 11, build 26100 (24H2) or later. Structure offsets are hardcoded and were worked out on build 26100
  binaries, so a later build may not work even though the installer accepts it.
- Internet access on first start and after Windows updates: function addresses come from Microsoft's public symbols.

## Building

You need Visual Studio with the C++ x64 tools, and the Windows SDK including Debugging Tools for Windows.
Edit the `VCVARS` path at the top of `build.bat` to match your installation, then run it:

```bat
build.bat
```

Everything lands in `out\`. The main results are `dwmx-setup.exe` (the installer), `dwmx-config.exe` (the settings window, a
separate program) and `dwmxctl.exe` (the command-line tool).

## Installing

Run `dwmx-setup.exe`. It installs to `Program Files\dwmx`, starts dwmx at logon, and adds an entry to
**Settings > Apps** for removal. `/silent` and `/silent /uninstall` work without a window.

To try a build without installing it for logon, use an elevated prompt:

```bat
out\dwmxctl install
out\dwmxctl start
out\dwmxctl stop
```

### If the desktop misbehaves

Run `dwmxctl stop` from an elevated prompt. If the screen is frozen, reboot. If it freezes again at logon, boot into
Safe Mode and rename `%ProgramData%\dwmx\dwmx.dll`: dwmx can't load without it. Then boot normally and uninstall.

## Settings

```ini
[global]
corner_radius = 12            ; DIPs, 0 = square
border_color = #5B8CFF        ; #RRGGBB, #RRGGBBAA or none
shadow_size = 1.0             ; 1 = stock
shadow_opacity = 1.0
backdrop = glass              ; replace Mica/Acrylic with the dwmx material

[animations]
open = custom                 ; stock | none | custom
close = custom
minimize = genie              ; stock | none | custom | genie | shrink | swirl | wave | squash | fall
restore = genie
minimize_duration = 520       ; ms; also open_, close_, restore_
minimize_amount = 1           ; strength of the style, 0..2; also restore_
open_curve = 0.16, 1, 0.3, 1  ; cubic bezier; also close_, minimize_, restore_
; close = portal              ; with portal_hold = 2000 (ms) and portal_color = #4F8DFF
wobbly = on
speed = 1                     ; multiplies every animation duration

[blur]
kawase = on
strength = 1
jelly = 1                     ; blur inside wobbling windows: 1 = live, 2 = snapshot, 0 = off (0 needs a restart)

[app:notepad.exe]             ; same keys as [global], for one program
excluded = 1                  ; leave it to stock DWM
```

The full list of `[global]` keys is at the top of [src/config.cpp](src/config.cpp).

## API

```cpp
#include "dwmx.h"   // link dwmx.lib

float radius = 16;
DwmxSetWindowAttribute(hwnd, DWMXWA_CORNER_RADIUS, &radius, sizeof radius);
```

See [include/dwmx.h](include/dwmx.h) for all attributes. Calls fail with `ERROR_SERVICE_NOT_ACTIVE` when the engine
isn't loaded.

## Known limitations

- The blur inside a wobbling window is live, but can trail a sudden change behind the window by a few frames.

## License

Copyright (C) 2026 RedArtem39

This program is free software; you can redistribute it and/or modify it under the terms of the GNU General Public
License as published by the Free Software Foundation; either version 2 of the License, or (at your option) any later
version. See [LICENSE](LICENSE).

[MinHook](third_party/minhook) is included under its own [BSD license](third_party/minhook/LICENSE.txt).
Not affiliated with or endorsed by Microsoft.
