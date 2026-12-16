@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Insiders\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d %~dp0
cl /nologo /O2 /DUNICODE shot.cpp /Fe:shot.exe /link user32.lib gdi32.lib
