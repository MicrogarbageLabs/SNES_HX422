@echo off
rem Double-click: a PowerShell window with the devkit's tools on its path.
if not exist "%~dp0shell.ps1" (
    echo This has to run from the unzipped devkit folder.
    echo Extract the whole zip first, then run it from there.
    pause
    exit /b 1
)
powershell.exe -NoLogo -NoProfile -NoExit -ExecutionPolicy Bypass -File "%~dp0shell.ps1"
