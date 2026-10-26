# HX-422 devkit

Everything needed to make an HX-422 game in one place: a build that turns a
project folder into a ROM plus its files on the SD card, templates to
start from, and folders to drop the tools into.

## Setting up (once)

1. **PVSnesLib 4.5.0**: unzip it into `devkit/tools/pvsneslib/`
   ([tools/pvsneslib/README.md](tools/pvsneslib/README.md)). This is the only tool a game needs.
2. **The core and firmware**: put `fpga_hx422.bi3`, `firmware.img` and `firmware.stm` in
   `devkit/core/` ([core/README.md](core/README.md)). In the repo, the build already takes them from
   `build/sd/sd2snes/`.
3. For FMV only: ffmpeg, MSYS2 gcc and, for the 240×200 mode, the HX-421 encoder
   ([tools/README.md](tools/README.md)).

## A game in three commands

```powershell
.\devkit\new-project.ps1 mygame              # templates\game -> devkit\projects\mygame
.\devkit\build.ps1 projects\mygame           # -> devkit\out\sd
# copy devkit\out\sd\* to the SD card's root, then run /mygame/mygame.sfc
```

`build.ps1` builds any project folder, so the templates build as they are:
`.\devkit\build.ps1 templates\minimal`.

## Templates

| Template | What it is |
|---|---|
| `minimal` | Text, the pad and a frame loop. Nothing else in the way. |
| `game` | A game's shape: boot, title, play, pause and the frame loop, with sound handles, a sound steered every frame with the player (`HX_STEER`), one-shots panned to where the player is, and optional looping music. |

## A project folder

| File | |
|---|---|
| `main.c` | `main()`. The one C file built against the project's `hdr.asm`. |
| `hdr.asm` | The ROM header and vectors. Change `NAME`, leave the rest: map `$31`, carttype `$E3` and the runtime's vectors are what make it an HX-422 game. `build.ps1` checks them. |
| `*.c`, `*.asm` | Any more source files. All of them are built. |
| `assets/` | Copied next to the ROM. Everything the game loads by name. |

The output is `out/sd/sd2snes/` (the core) and `out/sd/<name>/`, which holds the ROM, its `.sym`
(for a debugger) and the assets. A game's file calls can only see its own folder (the path
sandbox: `".."`, `":"` and `"\"` are refused), so each game gets a folder of its own.

## What a game links

| Part | What it is |
|---|---|
| **hxrt** (`snes/hxrt`) | The runtime: start-up, the vblank handler (pads, lag count, OAM, shadow text), file handles, bus releases, the actor engine, the multiplier, the mode 7 unit, and text. It's all in `hx422.h`. |
| **hxaudio** (`snes/hxaudio`) | Sound effects and handles, music and voice-line streaming, echo and reverb, FMV, and the frame calls and data region. Include `hx_audio.h` for everything. |
| `libtcc.obj` | PVSnesLib's compiler helpers. |

Unused code is dropped at link time, so `minimal` comes out at about 4 KB.

## Limits worth knowing now

- **The ROM is 128 KB** (`memmap.asm`'s `.ROMBANKS 2`). Data belongs on the card anyway: sounds,
  music, graphics and FMV are files the game loads.
- **816-tcc is slow at some things**: locals are slower than globals; `array[i]` costs about 20 µs;
  32-bit multiplies and shifts by more than 4 become library calls or loops. Keep the frame loop on
  plain variables, and leave the heavy lifting to the FPGA's units (multiplier, mixer, actor
  engine, mode 7) and their macros.
- **No inline asm** in 816-tcc. Put assembly in a `.asm` file in the project. The ABI is in the
  runtime's comments (arguments on the stack, after `php` at `5,s`; results in `tcc__r0`).

## For a release (later)

`build.ps1` takes the SDK from `devkit/sdk/{hxrt,hxaudio}` when that folder exists, and from the
repo's `snes/` otherwise. A packaged devkit is this folder with `sdk/`, `core/` and `tools/` filled
in and each tool's license alongside it.

Public domain (CC0). No warranty.
