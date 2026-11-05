# HX-422 game API (C on PVSnesLib)

How a game is built and how it runs on the cart. Every call is listed in
[reference.md](reference.md), which is generated from the headers.

## Toolchain

- **PVSnesLib 4.5 is the development base, not the runtime.** We use its `816-tcc`, WLA-DX,
  `816-opt`, its helper libraries and its asset tools. The game's start-up code, header, vblank
  handler, pads and OAM upload are ours (see *Runtime* below).
- **Build** with `HIROM=1 FASTROM=1`, which puts code at bank `$C0` and up.
- **The game's `hdr.asm`** sets map mode `$31` and cart type `$E3`, so the firmware loads
  `fpga_hx422.bi3`.
- **Language split:** game logic in C. Loops, and anything done once per item, in asm (`.asm`
  files).

## What the compiler does

Verified 2026-09-14 by compiling small test files with the installed 4.5 toolchain and reading the
`816-opt` output.

| Topic | Behaviour |
|---|---|
| Inline asm | **Not supported** (`inline asm() not supported`). Asm goes in `.asm` files. |
| Fastcall | **None.** `__attribute__((fastcall))` and `regparm(3)` are accepted but ignored: the code is identical to a plain call. |
| Sizes | `int` and `long` are 2 bytes; `long long` and pointers are 4. PVSnesLib's `u32` is `unsigned long long`. |
| Arguments | Pushed right to left. Calls use `jsl` and the caller pops the arguments afterwards. The first argument is at `4,s` on entry. **A `u8` argument is pushed as one byte**, which shifts every later offset. |
| Returns | 16-bit values in `tcc__r0`. Pointers in `tcc__r0` + `tcc__r0h` (bank). `u32` in `tcc__r0` + `tcc__r1`. |
| Registers | C runs with D = `$0000` (the `tcc__r*` pseudo-registers) and DB = `$7E`. |
| Pointer maths | Adds the low word only, so the bank never carries. With a `long long` index the bank byte is lost entirely and the read hits bank `$00`. |
| Constant addresses | `*(volatile u8 *)0x002B00 = v` compiles to `sta.l $002B00`, so plain register pokes can be C macros. |

## Calling convention

The runtime's assembly routines follow the compiler's convention, so C calls them directly.

- **Arguments are on the stack,** right to left, and the caller pops them. After the routine's `php`
  the first is at `5,s`.
- **A result comes back in `tcc__r0`** (32 bits: `tcc__r0` and `tcc__r0h`).
- **`HX_FAST` functions** take up to four small parameters in `tcc__a0`–`tcc__a3` instead.

```asm
; u16 hx_release_hold(u16 ms)
hx_release_hold:
        php
        rep #$30
        lda 5,s                 ; ms
        ...
        sta.b tcc__r0           ; the result
        plp
        rtl
```

Rules that follow from the compiler:

- **Scalars are `u16` or `s16`.** Avoid `u8` parameters.
- **A PSRAM address is a `u32`, not a pointer,** because pointer maths can't cross a bank.
  `hx_psram_ptr` turns one into a C pointer for access inside that bank.
- **Asm that touches the cart windows at `$00:2A00–$3FFF` uses long addressing,** or sets DB and
  restores it. DB points at cart RAM, so `sta $2B00` writes there, not to the window.

### What a call costs

Cycles for a 4-argument routine, counted from the generated code:

| Call path | Cycles |
|---|---|
| C to asm: stack arguments, then the shim | about 83 |
| C to asm: arguments stored in globals first | about 84 (no cheaper; `816-tcc` writes globals with `sta.l`) |
| asm to asm through the fast entry | about 34 |
| C to asm with no arguments | 14 |

A C call costs about 50 cycles more than the asm version: about 0.1% of a frame per call. So:

- **One call per job, not per item.** The game fills tables in memory and one store hands them over,
  as the actor engine's table does.
- **Hot loops can go in asm** as whole routines. The 816-tcc fork makes this rarer: see its Readme.

## Runtime: what comes from PVSnesLib and what's ours

The game owns the NMI outright. PVSnesLib's start-up code calls `consoleInit()` before `main`, and
that turns NMI on with PVSnesLib's own handler (`nmiSet(consoleVblank)`). So we replace the
start-up code as well.

**Ours:**

- **Start-up code (crt0)**, derived from PVSnesLib's. It keeps what C needs:
  - the `tcc__r*` register page at `$0000`;
  - the memcpy/memmove stubs;
  - the `.data` copy and the `.bss` clear.

  Then it calls `hx_init()` and `main()`. It doesn't call `consoleInit()`.
- **`hdr.asm`:** map mode `$31`, cart type `$E3`, and RESET pointing at our crt0. NMI and IRQ point
  at a ROM stub that only returns. It's used only until `hx_init()` arms the BRAM vector table.
- **The vblank handler, the pads, the OAM upload, and the frame and lag counters** (below).

**From PVSnesLib, as is:**

- the compiler, assembler, linker and optimizer, plus the asset tools (`gfx4snes` and the rest);
- the compiler's helper library (`libtcc`), `libc` and `libm`;
- DMA, decompression and background helpers. Call them outside a release, since their sources are
  usually in ROM.

**From PVSnesLib, not used:**

- its vblank module (`VBlank`, `nmiSet`, `WaitForVBlank`);
- its pads (which read its handler's variables);
- its sprites (`oamSet` writes a buffer its handler uploads);
- its console (`consoleInit`);
- its fade, mosaic and screen-on helpers (they wait on its `WaitForVBlank`).

Some modules we keep refer to its vblank variables. For example, the HDMA wave helper in `dmas.asm`
reads `snes_vblank_count`. T1's link settles the exact module list. Where a kept module needs a
symbol, our runtime can export a compatible one; `WaitForVBlank` in particular is a few
instructions.

## Frame loop

```c
for (;;) {
    hx_wait_vblank();           /* last frame's OAM goes up; the pads are read */
    /* still vblank: PPU registers, small uploads */
    hx_frame_begin();           /* queued data copies, and last frame's collision results */
    /* the game: read the pads, move things */
    hx_frame_end();             /* the actor engine sorts, draws OAM and collides (a -Collide core) */
}
```

- **`hx_wait_vblank()`** marks the game as waiting and spins until the handler has run. A vblank
  that arrives before the game gets here is a lag frame (`hx_lag_frames`). It spins rather than
  `wai`: an NMI landing between the flag check and a `wai` would sleep through a whole extra frame.
- **`hx_frame_begin()` and `hx_frame_end()` are for games using the actor engine or the data
  region** (`hx_frame.h`). A game with neither needs only `hx_wait_vblank()`, as the templates
  `minimal` and `sprites` show.
- **Audio never needs pumping.** The mixer runs on its own, in and out of releases. Starting a sound
  and changing its volume or pan are register writes that take effect immediately.

## Vblank handler

**One handler serves every NMI, and it lives in the BRAM ISR block** (T4).
- **Arming:** `hx_init()` copies it in, writes the BRAM vector table and sets the armed bit.
- **After that,** the FPGA serves the NMI and IRQ vectors from BRAM whether or not a release is
  running.
- **Before that,** at boot, the ROM's own vectors point at the stub that only returns.
- **RESET always comes from ROM.**

Each vblank the handler:

1. **If a block is staged** (the shadow text uses this): uploads it to VRAM.
2. **If the game is waiting in `hx_wait_vblank()`:**
   - uploads the OAM buffer: `hx_oam`, or the actor engine's image after `hx_ae_oam(1)`;
   - reads the pads;
   - counts the frame.

   Otherwise it counts a lag frame and leaves the pads alone. Either way it stores the tick counter
   in `hx_vblank_ticks`.
3. **Outside a release,** calls the game's own callback (`hx_nmi_set()`). First it switches the
   direct page to its own register page, so the interrupted C code's `tcc__r*` registers survive.
   PVSnesLib's handler did the same.

**During a release it reads no PSRAM:** its code is in BRAM and its variables are in WRAM. OAM goes
up at most once per frame.

Rules:

- **Keep HDMA tables and DMA sources in WRAM or the BRAM scratch,** not ROM, whenever a release
  might be running. A release takes PSRAM away from the SNES, and that includes HDMA reading its
  tables during active display.
- **The handler uses DMA channels 0 and 7,** and `hx_vram` and `hx_cgram` use channel 1. HDMA must
  not use those.
- **The game's callback is ROM code,** so it doesn't run during a release.

## During a release

A file load or a `hx_frame_begin` with work to do is a release: the 65816 parks in a small WRAM stub
while the ARM and the FPGA have PSRAM.

- **No game code runs.** ROM and cart RAM are gone, so compiled C can't, and that includes a vblank
  callback.
- **Vblank keeps going.** The handler runs from BRAM, so pads are read and the frame count moves.
- **Sound carries on.** Voices keep playing and the ARM keeps the stream rings full.
- **HDMA tables must be in WRAM** (`HX_WRAM`) or BRAM.

## The T1 blocks, as built

Both live in the snescmd BRAM, which the ARM reaches through the stock path. The firmware keeps
`$2B00-$2B9F` clear for HX-422 carts ([file-api.md](file-api.md)).

**Command block, `$2B00`.** T3 extends this with the file operations.

| Offset | Field |
|---|---|
| +0 | sequence: the 65816 bumps it to submit |
| +1 | op (1 = PING) |
| +2 | ack: the ARM echoes the sequence when the command is done |
| +3 | status from the ARM: 0 = OK |
| +4..5 | payload |
| +6..7 | reply. PING returns the payload inverted with its bytes swapped, so a stale or echoed value can't pass for a real answer. |

**Clock block, `$2B40`,** published once a second.

| Offset | Field |
|---|---|
| +0 | sequence, bumped before and after the update: an odd value means a write is in flight |
| +1 | valid: 0 when the RTC has never been set |
| +2..3 | year |
| +4..6 | month, day, weekday |
| +7..9 | hour, minute, second |

## Time

**Wall clock (T1).**
- **Source:** the ARM publishes the STM32 RTC's date and time into the `$2A00` window once a
  second, with a valid flag. The RTC runs on the board's 32.768 kHz crystal; the firmware starts
  that crystal at boot and waits for it.
- **Power-off:** the time survives only if the board has a backup battery. The valid flag says
  whether the clock has been set since it was last lost.
- **Reading:** `hx_time_poll()` copies the time into `hx_time_year`, `hx_time_hour` and the rest.
  `hx_time_valid` is 0 if the clock has never been set. The ARM bumps a sequence byte before and
  after each update, so a read that catches an update midway is simply retried.

**Tick counter, the stopwatch (T4).** A free-running counter in the FPGA, counting microseconds:
48 bits from core 0.57 (8.9 years before it wraps; the top two bytes read 0), 64 before.
- **Accuracy:** the FPGA's clock input is the MCU's 8 MHz crystal, sent over on MCO1. The PLL
  multiplies it to 96 MHz, and dividing by 96 gives exact 1 µs ticks, as accurate as that crystal
  (typically tens of ppm).
- **Readable any time,** including during a release. It's at `$3C08-$3C0F`, and reading the lowest
  byte latches all eight, so a multi-byte read is consistent. The vblank handler latches it too, so
  `hx_ticks()` retries if the handler ran in the middle of its read: the handler bumps a generation
  count each time.
- **Deltas:** `hx_ticks()` returns the low 32 bits, and `hx_ticks() - start` is correct for spans up
  to 71.6 minutes, wrap included. For longer spans, `hx_ticks64()` reads the whole count, which
  doesn't wrap in practice.
- **Frame timing:** the vblank handler stores the count at every vblank in `hx_vblank_ticks`, so
  frame times and lag can be measured exactly.
- **Cost, measured at T4:** the whole system block (the counter, the 1 KB ISR block, the intercept
  and the registers) took the core from 928 to 1,123 LE plus one M9K.

## Memory

| Region | Use |
|---|---|
| `$C0–$C7` (low 512 KB) | Read-only to the SNES. Code and constant data go here, protected from stray writes. |
| `$C8` (cart RAM) | With the fork (the default), every C global lives here, and DB points here. See "Cart RAM" below. |
| `$C8–$FF` (0.5–4 MB) | Writable at FastROM speed. Whatever the ROM image and cart RAM don't use is game RAM. |
| `$40–$7D` (4–8 MB) | Writable, but always SlowROM speed, since FastROM only applies at `$80` and up. For bulk data that the engines or DMA read, not the CPU. |
| `$00:3400–$3BFF` (2 KB BRAM scratch, T5) | FPGA block RAM at 3.58 MHz, readable and writable any time, releases included. Every engine accepts it as a source or destination and reaches it at full speed. A good home for HDMA tables and small engine results. |
| WRAM | Laid out by our crt0 the way PVSnesLib's is: `tcc__r*` registers at `$0000`, stack at `$1FFF`, bss from `$7E:2000`, heap in `$7F`. The handler's register page, `hx_oam` and the release stub live in RAM sections, so the linker places them. Without cart RAM, the C globals are here too. With it, only `HX_WRAM` variables are. |

C objects must each fit inside one 64 KB bank. The ROM is 128 KB unless `devkit\build.ps1 -RomSize`
sets it, up to 2 MB, and a `const` table of 4 KB or more can go in any of its banks
(`devkit/README.md`). Past 512 KB the ROM isn't write-protected, and cart RAM moves up to the bank
after it.

**Cart RAM** (the 816-tcc fork's `-mcartram`; `build-rom.ps1` and `devkit\build.ps1` turn it on
unless `-NoCartRam`): every C global lives in PSRAM bank `$C8`. `-CartRam` names another bank and
`-CartRamSize` limits how many bytes from its start the globals may use (hex).
- **What changes at start-up:** `crt0` sets DB to that bank, clears the area, and copies the
  initialised globals into it. The vblank handler sets the same DB before calling the game's C
  callback.
- **Speed:** a file's own globals are read DB-relative at FastROM speed, 30 master cycles a 16-bit
  load against 34 from WRAM (40 for initialised globals, which used to need long addressing).
  Externs and `const` data stay long, so they can live anywhere.
- **What must stay in WRAM:** a release takes PSRAM away from the SNES, so anything a release
  touches gets `HX_WRAM` (`u8 HX_WRAM table[64];`). That means HDMA tables and DMA sources read
  during a release. Such variables start zeroed and take no initial value.
- **The allocator:** `hx_psram_alloc`'s fast stack starts at the bank after cart RAM, `$09:0000`
  for `$C8` (`HX_PSRAM_FAST_BASE`), and ends under the window at `$DF:F7FF`, about 1.4 MB.
- **The helper library:** the build assembles the fork's copy of `libtcc` instead of PVSnesLib's.
  Its divide routine read the direct page through DB, which was only right while DB was `$7E`.

**The PSRAM window (core rev 0.51):** `HX_WIN` picks which 2 MB the 65816 and DMA see at `$E0-$FF`:

```c
HX_WIN = HX_WIN_B;                          /* HX_WIN_OWN, the default, or HX_WIN_A-D */
hx_map_load("town.hxm", 0xE0);              /* loads through the selected window */
HX_WIN = HX_WIN_A;
hx_map_enter(0xE0);                         /* a map already there: no card, 11 ms for the town */
```

- **Everything stays where it was put.** A store is the whole switch, so a window keeps its contents.
- **`hx_asset_load` takes a PSRAM address,** so it can fill any window, selected or not:
  `HX_WIN_PSRAM(HX_WIN_B)` is where that window starts.
- **Switch between frames,** with no vblank list or playing stream pointing into the old window.
- **Below `$E0` never moves.** C globals, shadow text and the fast stack are there, so they're safe in
  any window.
- **`hx_psram_ptr` and `hx_psram_addr`** follow the selected window, and `$E0` up only means what's in
  that window.
- **Startup puts the window back to `HX_WIN_OWN`,** because the register outlives a reset.
- **A 2M ROM has no window.** It fills the banks below `$E0`, so `HX_WIN` isn't defined for it, and
  shadow text and the fast stack stay in `$E1-$FF`.
- **`hx_area.h` manages them for you.** `hx_area_load` keeps five areas: a cached one is a switch of
  0.76 ms, and a new one loads over the least recently used. `hx_area_pin` keeps one for good, and
  `hx_zone_enter` starts a zone. Use it or `HX_WIN`, not both.
- **Exits fire hooks.** `HX_ROOM_EXIT(x, y)`, once a frame with the player's feet, is an inline test
  that calls `hx_room_exit` only when the feet have reached another cell, and gives a hook's number on
  arriving at an exit, otherwise 0. The game can drop or change it, then `hx_hook_go(n)` fades or cuts
  to the target, loading only for an area that isn't kept, and leaves forced blank on with
  `hx_hook_x`, `hx_hook_y` and `hx_hook_face` set. The game places everyone, redraws, and calls
  `hx_hook_show`. Arriving on an exit doesn't fire it. The header comment in `hx_area.h` has the loop.

**Using the scratch:** it's plain memory from C, and engines take the same addresses the 65816
uses (`HX_SCRATCH`). The only rule is that the 65816 and an engine mustn't write the same bytes at
the same moment. Engines mostly run while the CPU is parked, so in practice that rarely comes up.

## Sound

The mixer has **16 voices, every voice mono,** with its own volume and pan. A stereo stream is two
voices panned hard left and right.

- **Sound effects** (`hx_sfx.h`): `hx_sfx_load` reads a WAV into the bank on the cart's second bus,
  and `hx_sfx_set` puts it in a handle. A handle is a record in the FPGA, so playing one is a single
  store, `HX_SFX_PLAY(h)`. `HX_STEER` changes a playing sound's volume, pan and pitch every frame.
- **Music and voice lines** (`hx_stream.h`): `hx_music_load` reads the file's head and
  `hx_music_play` starts it on that frame, while the ARM keeps a ring full behind it.
- **Effects** (`hx_fx.h`): echo and reverb.
- **Formats:** 16-bit or 8-bit PCM, or IMA ADPCM WAVs, at any rate.
- **Hardware detail:** [mixer.md](mixer.md).

## The headers

The headers are the API: every call is there, with its comment, and
[reference.md](reference.md) lists them all. `hx_audio.h` includes all of the library's.

| Header | What's in it |
|---|---|
| `hx422.h` | Start-up checks, the frame wait and pads, ticks and the clock, PPU uploads (`hx_vram`, `hx_cgram`), the multiplier, the actor engine, text, `hx_fail` |
| `hx_map.h` | An overhead map: two scrolling layers, animated tiles, streamed characters ([map-format.md](map-format.md)) |
| `hx_cmd.h` | Status codes, files into PSRAM (`hx_asset_load`), graphics files into the PPU (`hx_load_vram`, `hx_load_cgram`), PSRAM placement (`hx_psram_alloc`) |
| `hx_sfx.h` | Sound effects: handles, loops, pitch, envelopes, `HX_STEER` |
| `hx_stream.h` | Music and voice lines |
| `hx_fx.h` | Echo and reverb |
| `hx_bank.h` | The SFX bank's memory |
| `hx_frame.h` | The frame calls, the data region, collision |
| `hx_fmv.h`, `hx_fmv2.h` | FMV |

File handles are in [file-api.md](file-api.md), the actor engine in
[actor-engine.md](actor-engine.md).

## Decisions

All from John: 2026-09-14, except the NMI, time and scratch decisions (2026-09-15) and the last
item.

- **The game owns the NMI outright.** PVSnesLib is the development base (compiler, assembler,
  linker, helper libraries and asset tools), not the runtime.
- **Time comes from two sources, with no FPGA RTC logic.** The ARM publishes the wall clock once a
  second. A 48-bit microsecond counter in the FPGA serves as the stopwatch.
- **A 2 KB BRAM scratch** at `$3400–$3BFF` is shared by the 65816 and every engine.
- **File calls block, one release per call.** Loads happen at scene changes, and PSRAM is big
  enough to hold whole areas, so there's no need for asynchronous loads. The screen stays alive
  during a long load because the vblank handler runs from BRAM.
- **The 65816 owns all audio memory.** Sound effects, primed heads and rings all go where the game
  says.
- **Streams start from primed heads.** The head is in memory, so a stream starts on the frame it's
  asked for.
