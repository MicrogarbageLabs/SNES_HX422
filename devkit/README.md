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

## Compiler traps

816-tcc miscompiles some ordinary C, silently. Each of these was found on the cart. Sizes first:
`int` and `long` are 16 bits, `long long` (and so `u32`/`s32`) is 32, a pointer is 24 bits in 4 bytes.

| Don't | Do | Why |
|---|---|---|
| `x & ~3UL` | `x & 0xFFFFFFFCUL` | `~` on a 32-bit constant flips only the low word: `~3UL` is `$0000FFFC`. |
| `f(c ? 0x7F0000UL : 0x410000UL)` | `if (c) f(0x7F0000UL); else f(0x410000UL);` | A `?:` between 32-bit values comes out 16 bits: the bank is lost. |
| `#define M(n) ((n) < 0 ? -1 : 1)` in a constant | arithmetic only (`+ - * / >=`) | A `?:` of constants isn't folded: it becomes runtime branches. |
| `p = 0x410000UL + off;` (`u16 off`) | `p = 0x410000UL; p += off;` | A big constant plus a 16-bit variable loses the high word. Pass whole addresses from the call site. |
| `static u8 *p = (u8 *)0xC80000UL;` | `p = (u8 *)0xC80000UL;` inside a function | A static pointer initialiser keeps the low 16 bits only. |
| `u32 a = (u32)&var;` | an asm label, or keep it a pointer | `(u32)&var` rebuilds the bank from the address: anything at `$2000` and up lands in bank `$00`. |
| `void set(u16 reg, u16 v) { REG(reg) = v; }`, `REG(0x2BC0 + i)` | a macro on a constant address, one per register | A register address from a variable gets a garbage bank. A constant address is one `sta.l`. |
| `if (x != 0xFFFFFFFFUL && x >= y)` | nested `if`s | A 32-bit `!=` on the left of `&&` is inverted. |
| `p[i]` with a `u32 i`; one object across a bank line | `u16` indexes; objects inside one 64 KB bank | Pointer + `long long` miscompiles, and pointer + `u16` never carries into the bank. `hx_psram_alloc` keeps blocks of 64 KB or less inside a bank. |
| `REG(0x2137);` to latch or acknowledge | `dummy = REG(0x2137);` | A bare volatile read is dropped. |

When something reads wrong, look at what the compiler made of it: `out/obj/<project>/main.asm`, and
search for the function. A `pea.w`, `lda.w #` or `stz` of the high word shows a bank being kept or lost.

## For a release (later)

`build.ps1` takes the SDK from `devkit/sdk/{hxrt,hxaudio}` when that folder exists, and from the
repo's `snes/` otherwise. A packaged devkit is this folder with `sdk/`, `core/` and `tools/` filled
in and each tool's license alongside it.

Public domain (CC0). No warranty.
