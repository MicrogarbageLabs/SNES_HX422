@echo off
rem Walk the 3D reference model's world live: the flat wrapping map at 2,048 cells (2,048 x 1,024),
rem true curvature for that size (k 101), the stars at 1/32 (the same stillness as 1/8 at 8,192).
rem Note: the test terrain is one 256-cell tile repeated, so the volcano comes round every 256 cells
rem whatever the world's size; the size shows in the sky, the sun and the curvature.
rem Keys: WASD move, arrows turn/tilt, Shift run, Space airship/land, E/Q climb/descend,
rem       T fast time, C curvature mode, L lanterns, V to the volcano, Esc quit.
cd /d "%~dp0.."
if not exist build\r3d_live.exe (
    echo build\r3d_live.exe is missing. Build it from MSYS2 mingw64:
    echo   gcc -O2 -Wall -o build/r3d_live.exe fpga/hx422_3d/ref/r3d_live.c -lm -lgdi32 -lwinmm
    pause
    exit /b 1
)
start "" build\r3d_live.exe -clouds -volcano -worldc 2048 -curvc -flatmap 60 -sunk 0.25 -skyk 0.03125 live %*
