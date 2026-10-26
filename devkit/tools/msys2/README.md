# devkit/tools/msys2

MSYS2 installs to `C:\msys64` and doesn't move, so this folder holds no
files. It only says what's needed from it:

    pacman -S mingw-w64-x86_64-gcc

`gcc` builds the FMV packers in the repo's `tools/` (`hx422_fmvpack.c`,
`hx422_fmv2l_*.c`) the first time an encode needs them. The encoders find
it at `C:\msys64\mingw64\bin`. Building a game doesn't need it.

One known quirk: mingw gcc fails when `TMP` has a space in it. The encode
scripts point `TMP` somewhere without one.
