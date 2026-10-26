# devkit/tools/pvsneslib

Unzip PVSnesLib 4.5.0 (Windows, 64-bit) here so that this file exists:

    devkit/tools/pvsneslib/devkitsnes/bin/816-tcc.exe

The build uses only these parts of it:

- `devkitsnes/bin/`: 816-tcc (the C compiler), wla-65816 and wlalink (the assembler and linker)
- `devkitsnes/tools/`: 816-opt and constify, run after the compiler
- `pvsneslib/lib/HiROM_FastROM/libtcc.obj`: the compiler's helper routines (multiply, divide, shifts)
- `pvsneslib/include/`: just `snes/snestypes.h` (u8, u16, s16 ...)

None of PVSnesLib's runtime is linked. The HX-422 runtime (`hxrt`) has its
own start-up code, vectors and interrupt handlers.

Already have it installed somewhere else? Set `PVSNESLIB_HOME` to that
folder or pass `-Pvsneslib`. The path from the devkit to it may contain a
space, because the build copies what it needs.

License: PVSnesLib and the tools it bundles each have their own. Keep the
install's license files.
