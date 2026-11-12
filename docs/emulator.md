# The PC emulator: the HX-422 in bsnes-plus

HX-422 ROMs run in bsnes-plus with the cart's hardware in a DLL: the lean core's devices, the ARM
firmware's HX-422 service, the mixer, and the 3D core (John, 2026-11-08: "get bsnes or ares updated to
support our 3d coprocessor and audio so far"; bsnes-plus first, ares later; the 2D engines later).

## Running it

    .\emu\build.ps1                          the DLL, bsnes-plus with its chip, r3dlive.hxv
    .\snes\build-rom.ps1 -Project r3d_game   the 3D demo ROM
    tools\hx422-emu.bat                      double-click: the 3D demo; drop any HX-422 .sfc on it

The ROM's folder is its SD card (the firmware's sandbox: a game's paths resolve there, `..` refused),
so `build\sd\hx422` works as it is. The log goes to `build\emu\bsnes.log`: every load, stream and FMV
open, and every 5 s a status line (speed against real time, the mixer, the FMV run, the 3D core).

Environment, for the bsnes chip:

| | |
|---|---|
| `HX422_BRINGUP=1` | the core built with `-BringUp`: its read-backs (voice words, lane write indices, the stream port's settings and level, the checksum). Off, they read 0 as on the shipping core |
| `HX422_NOTHREAD=1` | the mixer on bsnes's own thread, to compare |
| `HX422_INSTANT=1` | SD operations take no emulated time |
| `HX422_LOOSE=1` | PSRAM reads during a release read PSRAM; by default they read garbage (and log a warning once), as on the cart while the SD DMA or the mover owns the bus |
| `HX422_WAV=<file>` | the DAC's output, every frame, as a 46,875 Hz WAV |
| `HX422_TRACE=<file>` | the first 400 bus accesses and ticks, and the log |
| `HX422_DISABLE=1` | load the ROM as an ordinary cart |
| `HX422_R3DSHOT=<folder>` | the 3D core: every 20th frame's picture (`eNNNNN.png`) and its camera (`cam.txt`) to that folder; a still scene (C7): its first two records as delivered (`scene0.frec`, `scene1.frec`) |
| `HX422_R3DGRID=1` | the 3D world as before the triangle mesh (the grid's rings), to compare |

## The 3D demo (snes/r3d_game)

It swaps a 3D core in (`hx_core_swap("fpga_hx422_3d.bi3")`: any core file named `*_3d*` loads the
emulator's 3D core; the file needn't exist), writes the spec's tables as a game would, and walks.

Pad (John, 2026-11-08; on foot 2026-11-09): on foot the d-pad walks the hero that way on the screen
(it faces that way at once, one of 8), L and R turn the camera round it (camera mode 2, orbit), A runs.
Flying: Up and Down forward and back, Left and Right turn, L and R step aside, A boosts, Y and B
climb and descend. X boards the airship or lands it;
SELECT (held) fast time; on foot, Y held turns Up and Down into the camera's tilt behind the hero
(kept until changed; the pitch register is the game's). The ROM maps these onto the core's own pad word (w3d.c: Y forward, X back,
Up/Down climb, B boost), as a game would. The game's part
is the ROM's: the pad word, FRAME DONE, and boarding and landing by flags, the pad's slot and the
followed slot. The core moves, collides, follows and renders.

The world is `r3d-world.bat`'s (2,048 cells, clouds, the volcano, true curvature, the flat wrapping
map), baked by the emulator when the 3D core is first loaded (~9 s; the triangle mesh since 2026-11-11: cliffs, falls, land bridges and tunnels): the cart's world data in SRAM has no
file format yet. The hero starts by the volcano's flow. No places, labels or towns yet (the game's
streaming of the 40 places isn't written).

## How it's built

`emu/` is the DLL, with a flat C interface (`emu/hx422emu.h`), so the bsnes-plus chip
(`emu/bsnes-plus/hx422.cpp`, copied into the bsnes-plus tree by the build) is thin and another
emulator (ares) needs only its own.

| File | |
|---|---|
| `core.c` | main.v's bus decode (PSRAM HiROM map, the window, write protection), the signature, the command block, the system block (ISR RAM, the vector intercept, the tick counter), the multiplier, the mover, the second bus's page, the stream port |
| `mixer.c` | hx_mix, its control engine and effects: **`ref/mix_ref.c` itself**, included with `MIX_REF_LIB`, plus the 65816's register pages as hx_mix.v decodes them |
| `arm.c` | the firmware's `hx422_service` (firmware/sd2snes-hx422.patch), function for function, FatFs on files: PING, LOAD, LOAD2, files, streams, WAVINFO, FMV (fg and bg), SD lock, core swap |
| `r3d.c` | the 3D core: `ref/r3d_ref.c` and `w3d.c` included, behind the spec's windows |

**Time.** bsnes-plus runs the chip at 46,875 Hz, one mixer pass a tick. The firmware's loop runs every
16 passes. An ARM op is carried out at once, but its reply waits until it would have finished on the
cart (0.2 ms plus its bytes at ~1.5 MB/s; a core swap 500 ms).

**Threads** (John: the audio must not choke the emulator's loop, as it did in the FMV work). The mixer
runs on a worker thread that owns its state and mixes up to the pass the emulator has reached; the
emulator takes each frame 512 passes (11 ms) later, long finished. Anything that touches the mixer's
state (a register, the ARM's lane positions) first waits for the worker to reach the present, so it
sees exactly the hardware's state at that pass. The 3D renderer has its own worker; the world steps at
60 Hz on the emulator's thread, which the renderer never reads. Both run at 1.00x real time.

## What's been checked (2026-11-08)

- **The mixer is the spec, bit for bit:** all twelve `mix_ref` scenes (voices, interpolation, ADPCM,
  streams, handles, loops, envelopes, steering, echo, reverb; up to 19,000 passes) replayed through the
  emulator's registers match `mix_ref`'s expected output on every frame, one thread and worker thread
  (scene 3, the 65816 publishing a lane's write index, as the bring-up build: the shipping core ignores
  it, as the emulator does).
- **ROMs in bsnes-plus:** T1 (signature, 7/7 pings, the clock), T2 (release, load, verify), T3 (files:
  read, write, patch, and the refusals: locked card, `..`, missing file, closed slot), G3 (a 44.1 kHz
  stream: 0 underruns, its pitch the WAV's, 110 Hz), G4 (music, the SFX bank), `r3d_play` (the 3D flight
  through the 192hq player: 590 of 590 frames, no skip, stall, late or siphon miss, bursts of 50, 50 and
  63 lines).
- **T4** shows the vblank handler running through a 3 s release and the RTC count; its later lines
  don't appear because it prints straight to VRAM mid-frame, which the PPU ignores, here as on the cart.
- **The 3D core:** the demo runs at 20 frames a second, each rendered in ~6 ms, two records ahead of the
  picture, every snapshot after the game's FRAME DONE. Walking was checked from a harness (the hero walks
  up to the lava and stops); boarding and landing in the ROM are John's to try.

Not checked here: anything that needs the pad (sound handles, effects, the examples' buttons).

## Not modelled

- the actor engine and the mode 7 unit (the 2D side, for later): the table at `$3400` is plain RAM,
  their registers read 0, `$3CC0` reads `$80` ("not built in")
- save states: the cart's state isn't serialised
- cycle timing inside a mixer pass; the stream port's FIFO fills at once from records granted
- the bring-up self-test and SD instruments

## Provisional choices in the 3D core (for John)

- **The register page overlaps the multiplier.** The spec puts yaw, pitch, the pad word, the pad's
  slot, the star rate and the moon at `$3C30-$3C39`, which is the multiplier's (`$3C30-$3C3B`), and
  "The core" keeps the multiplier. The emulator keeps the multiplier and moves those ten bytes, in the
  same order, to `$3CF0-$3CF9` (free in both cores).
- **Delivery.** There's no SNES-side 3D delivery loop yet, so frames go through the 192hq FMV player
  under the game (`hx_fmv_start`) with `r3dlive.hxv` (`tools/r3d_hxv.c -live`: a header marked live, 65,000
  frames, two seconds of silence). On a 3D core, the ARM's background FMV run takes that clip's records
  from the core's renderer instead of the file, three past what the player has used. That player has
  no sprite layer, so the meshes draw in BG1 (anim state byte 3 = 0), and its soundtrack lane is the
  silent clip's.
- **Core-side rules** taken from the live viewer, which the spec has no register for: the curvature
  by the followed sprite's height (k/4 on the ground to k at cruising height), the camera's least
  height (16 cells, the sprite budget's).
- **Reset values** of the page: features `$FE` (all on but the sun's mood, as the world viewer), the
  star rate 8 (`-skyk 0.03125`), time of day 0.
- **The look (2026-11-09):** the world is baked with the model's current options: `-fam -fixedlight
  -skydith -skyhorizon -skycurve -splitmtn -nodusk` (docs/3d-core.md).
  - The render worker runs the colour families' resolve step after the sky.
  - Each record carries their 4 bytes (COLDATA's three writes, the brightness) between V2 and V0.
    The player under a game already applies them.
  - `r3dlive.hxv` must be a families clip (header +221). `emu/build.ps1` makes it again when it isn't.
  - `-graymtn -tall -grassbake -mbsoft 4 -mbfam` too: gray ranges, peaks 1.67x, the grass's light baked,
    soft material borders, neighbouring triangles agreeing at a shared corner (docs/3d-core.md).
  - `-matedit tools/r3d_edits.txt` too: the terrain editor's corrections (tools3d-edit.bat;
    docs/3d-core.md), from the repo the DLL was built from. Restart bsnes-plus after saving edits.
  - `r3d_game` starts with the ground flat (the mountains keep their shading); START toggles it.
  - bsnes's display filters darken it: `video.scanlineAdjust` below 100 dims every other line, and
    `video.enableGammaRamp` (a CRT curve, on by default) crushes the darks (shade 8 of 31 shows as 36
    of 255, the model's 66). To match the model's pictures: scanlines 100, the gamma ramp off,
    brightness 0 (Settings > Video, or `%APPDATA%\.bsnes\bsnes-qt.cfg` with bsnes closed).
- The results at `$32:6800`: 64 x 4 B, the contact count at +`$100`, the pairs from +`$101`, the
  animation frames from +`$181`.

## bsnes-plus, the trap

bsnes-plus's Makefile lists each object's dependencies by hand, and most of them include the `Cartridge`
class. Adding the chip's `has_hx422` flag changed that class's layout, the old objects (May) weren't
rebuilt, and bsnes crashed in msvcrt on every ROM, any ROM, before the CPU's first read. The fix was
rebuilding every object (`obj\*.o` deleted). After any change to a bsnes-plus header, rebuild it all.
