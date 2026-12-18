@echo off
rem Dev only: reload the engine from Desktop\dwmx\out. Run by the dwmx-update task (elevated).
rem The dev build is loaded one-shot ("start <dll>"); the installed ProgramData\dwmx\dwmx.dll is never replaced, so a
rem reboot (dwmxd watch) always comes back on the installed engine. Promote a dev build with "out\dwmxctl install".
rem A guard runs first and kills dwm.exe if it hangs; without a guard nothing is loaded.
set OUT=C:\Users\User\Desktop\dwmx\out
set DATA=C:\ProgramData\dwmx
copy /Y %OUT%\dwmxctl.exe %DATA%\guard.exe >nul 2>nul
%DATA%\guard.exe guard 600 || exit /b 1
if exist %OUT%\guardtest.flag (
    del %OUT%\guardtest.flag
    %DATA%\guard.exe guardtest
    exit /b
)
%DATA%\dwmxctl.exe stop
%OUT%\dwmxctl.exe symbols
copy /Y %OUT%\dwmxctl.exe %DATA%\ >nul
%DATA%\dwmxctl.exe start %OUT%\dwmx.dll
