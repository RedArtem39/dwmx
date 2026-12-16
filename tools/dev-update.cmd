@echo off
rem Dev only: reload the engine from Desktop\dwmx\out. Run by the dwmx-update task (elevated).
C:\ProgramData\dwmx\dwmxctl.exe stop
C:\Users\User\Desktop\dwmx\out\dwmxctl.exe install
copy /Y C:\Users\User\Desktop\dwmx\out\dwmxctl.exe C:\ProgramData\dwmx\ >nul
C:\ProgramData\dwmx\dwmxctl.exe start
