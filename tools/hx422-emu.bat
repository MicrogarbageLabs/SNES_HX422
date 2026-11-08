@echo off
rem Run an HX-422 ROM in bsnes-plus with the HX-422 emulator (emu\, hx422emu.dll).
rem Double-click: the 3D world demo (build\sd\hx422\hx422_r3dg.sfc). Drop any HX-422 .sfc on it to run that.
rem The ROM's folder is its SD card: its files load from there, and writes (T3, saves) land there.
rem Build first, from PowerShell in the repo:  .\emu\build.ps1   (and .\snes\build-rom.ps1 -Project r3d_game)
rem The log (loads, streams, the status every 5 s) goes to build\emu\bsnes.log.
rem 3D demo pad: d-pad forward/back and turn, L/R step aside, A run/boost, Y/B climb/descend, X board/land, SELECT fast time;
rem                on foot, Y held + Up/Down tilts the camera; START the ground's light flat (default) or lit.
cd /d "%~dp0.."
set "BSNES=%~dp0..\..\bsnes-plus\bsnes\out\bsnes.exe"
if not exist "%BSNES%" (
    echo bsnes-plus isn't at %BSNES%
    pause
    exit /b 1
)
set "ROM=%~1"
if "%ROM%"=="" set "ROM=%~dp0..\build\sd\hx422\hx422_r3dg.sfc"
if not exist "%ROM%" (
    echo %ROM% is missing: .\snes\build-rom.ps1 -Project r3d_game
    pause
    exit /b 1
)
if not exist build\emu mkdir build\emu
start "" cmd /c ""%BSNES%" "%ROM%" 2> build\emu\bsnes.log"
