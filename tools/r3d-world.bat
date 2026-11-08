@echo off
rem Fly round a whole world in the 3D reference model: 2,048 x 2,048 cells, unique (no repeating tile),
rem continents and seas, 40 places (towns, castles, windmills) ~190 cells apart, one volcano.
rem The flat wrapping map, true curvature for 2,048 (k 101), stars at 1/32.
rem You start at the place nearest the volcano. A map is written to build\r3d_world2048_map.png
rem (towns white, castles magenta, windmills yellow, the start cyan, the volcano a red ring).
rem Keys: WASD move, arrows turn/tilt, Shift run, Space airship/land, E/Q climb/descend,
rem       T fast time, C curvature mode, L lanterns, V to the volcano, Esc quit.
rem       Walk up to a place: its name shows over it; Enter (the game's A) enters it.
cd /d "%~dp0.."
if not exist build\r3d_world.exe (
    echo build\r3d_world.exe is missing. Build it from MSYS2 mingw64:
    echo   gcc -O2 -Wall -DGN=2048 -o build/r3d_world.exe fpga/hx422_3d/ref/r3d_live.c -lm -lgdi32 -lwinmm
    pause
    exit /b 1
)
start "" build\r3d_world.exe -clouds -volcano -worldc 2048 -curvc -flatmap 60 -sunk 0.25 -skyk 0.03125 live %*
