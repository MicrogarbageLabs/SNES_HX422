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
- **816-tcc is slow at some things**: locals are slower than globals (they live on the stack);
  divides, 32-bit shifts and shifts by more than 4 become library calls or loops. Keep the frame
  loop on plain variables, and leave the heavy lifting to the FPGA's units (mixer, actor engine,
  mode 7) and their macros. With the fork, a global array indexed by a variable is
  `ldx` + `lda arr,x`, and a multiply runs on the cart's multiplier:
- **`-mhx422`**: the builds compile with it (the fork only): C's `a * b`, and the 16×16→32 step of
  32-bit multiplies, use the HX-422 multiplier at `$3C30` (about 30 cycles, where `tcc__mul` took
  about 125); `__HX422_MUL__` is defined. There is one multiplier, so a vblank callback written in C
  mustn't multiply, or build with `-NoHwMul`.
- **`HX_FAST`** (`hx422.h`, the fork only): `u16 HX_FAST step(u16 x, u16 y);` passes the first 4
  parameters of 2 bytes or less in direct page slots instead of on the stack, about 4 cycles less
  an argument and no pop after the call. Put it on the prototype and the definition. Its parameters
  have no address (`&x` won't compile: copy it to a local). Worth it on small functions called
  every frame; an assembly function can't be `HX_FAST` unless it reads `tcc__a0`.. itself.
- **Globals live in cart RAM** (the fork only, on by default). Every C global lives in PSRAM bank
  `$C8`, not WRAM, and the data bank register points there:
  - **Faster:** a file's own globals are read DB-relative at FastROM speed, about 12% faster than
    from WRAM, and 25% for initialised ones.
  - **More room:** a whole 64 KB bank.
  - **The switches:** `build.ps1 -CartRam C8 -CartRamSize 10000` sets the bank and how much of it
    the globals may use (hex). The build fails if they outgrow it. `-NoCartRam` puts them back in
    WRAM.
  - **`HX_WRAM`** (`hx422.h`) keeps one variable in WRAM, zeroed at start-up:
    `u8 HX_WRAM hdma_table[64];`. Use it for an HDMA table, a DMA source read during a release,
    or anything a release touches, because a release takes PSRAM away from the SNES.
  - **The allocator:** the fast PSRAM stack starts at the bank after cart RAM.
- **Inline asm works with operands** (the fork only): GCC-style
  `asm("lda.b %1\n sta.b %0" : "=r"(x) : "r"(y));`. The constraints are in the fork's Readme. For
  bigger routines, put assembly in a `.asm` file in the project. The ABI is in the runtime's
  comments (arguments on the stack, after `php` at `5,s`; results in `tcc__r0`).

## Compiler traps

816-tcc miscompiles some ordinary C, silently. Each of these was found on the cart. Sizes first:
`int` and `long` are 16 bits, `long long` (and so `u32`/`s32`) is 32, a pointer is 24 bits in 4 bytes.

The build uses our 816-tcc fork when it's there (`build.ps1` prints which compiler ran). The fork
types constants the C99 way for those sizes, so `0x410000UL` is a 32-bit `unsigned long long`.
The fork also keeps the bank in static pointer initialisers and in `(u32)` casts of pointers.
PVSnesLib's own 816-tcc does none of this. With it:
- anything up to `$7FFFFFFF` is a 16-bit `int`, so a `?:` between two such constants, or one plus
  a 16-bit variable, loses the bank: use if/else and `p = 0x410000UL; p += off;`;
- `static u8 *p = (u8 *)0xC80000UL;` keeps the low 16 bits only: assign it inside a function;
- `(u32)&var` sign-extends the address instead of taking the bank, so anything at `$2000` and up
  lands in bank `$00`.

| Don't | Do | Why |
|---|---|---|
| `x & ~3UL` | `x & ~3ULL`, or `x & 0xFFFFFFFCUL` | `UL` is 16 bits here (`long` is), so `~3UL` is `$FFFC` and the mask clears the high word. A small 32-bit constant needs `ULL`. |
| `j < 65000` with a `u16 j` | `j < 65000u`, or hex | A decimal constant over 32767 is `long long`: the compare becomes 32-bit and slow. |
| `#define M(n) ((n) < 0 ? -1 : 1)` in a constant | arithmetic only (`+ - * / >=`) | A `?:` of constants isn't folded: it becomes runtime branches. |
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
