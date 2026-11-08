@echo off
rem Walk the 3D reference model's world live: the flat wrapping map, 1,024 cells, true curvature.
rem Extra arguments go after "live": the walking and flying curvature k, e.g. r3d-live.bat 50 201
rem Keys: WASD move, arrows turn/tilt, Shift run, Space airship/land, E/Q climb/descend,
rem       T fast time, C curvature mode, L lanterns, V to the volcano, Esc quit.
cd /d "%~dp0.."
if not exist build\r3d_live.exe (
    echo build\r3d_live.exe is missing. Build it from MSYS2 mingw64:
    echo   gcc -O2 -Wall -o build/r3d_live.exe fpga/hx422_3d/ref/r3d_live.c -lm -lgdi32 -lwinmm
    pause
    exit /b 1
)
start "" build\r3d_live.exe -clouds -volcano -worldc 1024 -curvc -flatmap 60 -sunk 0.25 -skyk 0.015625 live %*
