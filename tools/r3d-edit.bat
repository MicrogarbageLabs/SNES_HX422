@echo off
rem r3d-edit.bat -- builds and runs the 3D world's terrain editor (tools/r3d_edit.c).
rem Edits go to tools\r3d_edits.txt; the model (-matedit) and the emulator load it.
setlocal
set PATH=C:\msys64\mingw64\bin;%PATH%
set TMP=C:\mgtmp
set TEMP=C:\mgtmp
cd /d "%~dp0.."
if not exist build mkdir build
gcc -O2 -w -DGN=2048 -mwindows -o build\r3d_edit.exe tools\r3d_edit.c -lm -lgdi32 || exit /b 1
start "" build\r3d_edit.exe %*
