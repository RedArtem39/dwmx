@echo off
rem Dev only: reload the engine from Desktop\dwmx\out. Run by the dwmx-update task (elevated).
rem The dev build is loaded one-shot ("start <dll>"); the installed ProgramData\dwmx\dwmx.dll is never replaced, so a
rem reboot (dwmxd watch) always comes back on the installed engine. Promote a dev build with "out\dwmxctl install".
C:\ProgramData\dwmx\dwmxctl.exe stop
C:\Users\User\Desktop\dwmx\out\dwmxctl.exe symbols
copy /Y C:\Users\User\Desktop\dwmx\out\dwmxctl.exe C:\ProgramData\dwmx\ >nul
C:\ProgramData\dwmx\dwmxctl.exe start C:\Users\User\Desktop\dwmx\out\dwmx.dll
