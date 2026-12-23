@echo off
rem Builds out\dwmx.dll, out\dwmx.lib, out\dwmxctl.exe, out\dwmxtest.exe
setlocal
set "VCVARS=C:\Program Files\Microsoft Visual Studio\18\Insiders\VC\Auxiliary\Build\vcvars64.bat"
call "%VCVARS%" >nul 2>nul
cd /d %~dp0
if not exist out mkdir out
if not exist build mkdir build
if not exist build\dwmxd mkdir build\dwmxd
set CF=/nologo /bigobj /permissive- /std:c++20 /EHsc /O2 /W3 /utf-8 /MT /DUNICODE /D_UNICODE /Fo:build\
set MH=third_party\minhook\src\hook.c third_party\minhook\src\buffer.c third_party\minhook\src\trampoline.c third_party\minhook\src\hde\hde64.c

cl %CF% /LD src\dllmain.cpp src\engine.cpp src\config.cpp src\api.cpp src\material.cpp src\animation.cpp src\genie.cpp src\blur.cpp src\tile.cpp src\layerguard.cpp %MH% /Fe:out\dwmx.dll /link user32.lib advapi32.lib d3d11.lib d2d1.lib dxguid.lib windowsapp.lib uxtheme.lib || exit /b 1
cl %CF% src\dwmxctl.cpp src\portal.cpp /Fe:out\dwmxctl.exe /link dbghelp.lib advapi32.lib || exit /b 1
cl %CF% tests\dwmxtest.cpp /Fe:out\dwmxtest.exe /link out\dwmx.lib user32.lib gdi32.lib dwmapi.lib d3d11.lib dxgi.lib || exit /b 1
copy /Y "C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\dbghelp.dll" out\ >nul
copy /Y "C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\symsrv.dll" out\ >nul
rem dwmxd.exe: the same tool without a console, run at logon as "dwmxd watch"
cl %CF% /Fo:build\dwmxd\ src\dwmxctl.cpp src\portal.cpp /Fe:out\dwmxd.exe /link dbghelp.lib advapi32.lib /SUBSYSTEM:WINDOWS /ENTRY:wmainCRTStartup || exit /b 1
rem dwmx-setup.exe: the installer, with everything above embedded
rc /nologo /fo build\setup.res src\setup.rc || exit /b 1
cl %CF% src\setup.cpp build\setup.res /Fe:out\dwmx-setup.exe /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /MANIFESTUAC:"level='requireAdministrator' uiAccess='false'" || exit /b 1
rem dwmx-config.exe: the settings window, a separate program
rc /nologo /fo build\config.res gui\config.rc || exit /b 1
cl %CF% gui\config.cpp build\config.res /Fe:out\dwmx-config.exe /link /SUBSYSTEM:WINDOWS || exit /b 1
echo Build OK
