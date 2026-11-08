@echo off
rem Fly round a whole world in the 3D reference model: 1,024 x 1,024 cells, unique (no repeating tile),
rem continents and seas, 40 places (towns, castles, windmills) spread as far apart as fit, one volcano.
rem The flat wrapping map, true curvature for 1,024 (k 201), stars at 1/64.
rem You start at the place nearest the volcano. A map is written to build\r3d_world1024_map.png
rem (towns white, castles magenta, windmills yellow, the start cyan, the volcano a red ring).
rem Keys: WASD move, arrows turn/tilt, Shift run, Space airship/land, E/Q climb/descend,
rem       T fast time, C curvature mode, L lanterns, V to the volcano, Esc quit.
rem       Walk up to a place: its name shows over it; Enter (the game's A) enters it.
cd /d "%~dp0.."
if not exist build\r3d_world1024.exe (
    echo build\r3d_world1024.exe is missing. Build it from MSYS2 mingw64:
    echo   gcc -O2 -Wall -DGN=1024 -o build/r3d_world1024.exe fpga/hx422_3d/ref/r3d_live.c -lm -lgdi32 -lwinmm
    pause
    exit /b 1
)
start "" build\r3d_world1024.exe -clouds -volcano -worldc 1024 -curvc -flatmap 60 -sunk 0.25 -skyk 0.015625 live %*
