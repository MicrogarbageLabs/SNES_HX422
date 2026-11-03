# HX-422

A coprocessor cart for the Super Nintendo, as an FPGA core and firmware for the FXPak Pro.
- **SNES:** runs the game from PSRAM like a normal cart, at FastROM speed, with up to 8 MB to work in.
- **FPGA:** a 16-voice mixer with echo and reverb, an actor engine (128 sprites sorted, drawn and
  pixel-collided), a multiplier, and a stream port for full-motion video.
- **STM32:** only handles files and streams.
- **Sharing PSRAM:** when the FPGA or ARM needs it, the SNES parks in WRAM for a "bus release".

**To make a game, start at [devkit/README.md](devkit/README.md).** `devkit/package.ps1` builds a zip
with the compiler, libraries, tools and core, ready to unzip and use. The compiler is our
[816-tcc fork](https://github.com/MicrogarbageLabs/tcc-6581SUCKS). Licences are in
[LICENSE.md](LICENSE.md).

The rest of this page is for working on the cart itself. The API is in [docs/api.md](docs/api.md),
and [docs/bringup.md](docs/bringup.md) is the history of what was proven on the hardware and how.

## Where `lean-audio` stands (core rev 0.51)

- **Core:** 14,429 of 15,408 LE (94%), timing met at 96 MHz. This is the core the kit ships.
- **PSRAM window:** `HX_WIN` shows any of five 2 MB windows at `$E0-$FF`, reaching the upper 8 MB.
  Entering a cached map takes 11 ms and no card access. Plan: [docs/areas.md](docs/areas.md), and
  metatiles, the next map format: [docs/metatiles.md](docs/metatiles.md).
- **Mode 7 unit:** in the source but not in the released core. `tools/build-fpga.ps1 -M7` builds it
  in, at 97% and +0.135 ns, but that core lost T3's text on the cart (2026-10-31), so it stays out.
- **FMV:** one `.hxv` file in either of two modes, through the stream port: 240×200 4bpp, leaving
  the sprites free, or 240×192 "HQ" with a gray layer and subtitle tracks; language soundtracks in
  both. `hx_fmv_play` blocks; `hx_fmv_start` plays a clip *under* the game. Encode with
  `tools/encode-hxv.ps1 -Mode 200|192hq`. Details: [docs/fmv-2layer.md](docs/fmv-2layer.md).
- **Test ROMs:** `snes/*`, each built by `snes/build-rom.ps1`. `snes/menu` runs all of them from one
  ROM.
- **Verification:** `fpga/hx422_lean/tb/run-tb.sh` runs a directed bench for every block, with
  negative controls.

## Starting from `leancore-base`

The tag **`leancore-base`** marks the point where everything needed to *move data* is finished and
proven on a real FXPak Pro (T0–T6). A different set of engines can be built on top of it without
revisiting any of the plumbing:

- an 8 MB fixed map with SNES writes above 512 KB, and a signature served from fabric;
- a command window the ARM answers from its in-game loop, plus the published clock;
- the bus release: the 65816 parks in WRAM, the ARM or an engine takes PSRAM, the CPU resumes;
- file handles with a path sandbox, reading and writing the card;
- an ISR block with the armed vector intercept and a vblank handler that keeps running through a
  release, plus a microsecond counter;
- a copy engine with a 2 KB scratch and an 8 KB staging window, which the handler can DMA into VRAM
  *during* a release;
- the engine and the ARM's SD streaming running together, the engine retrying what the DMA
  interrupts.

Two limits worth knowing before building on it. The engine is **release-gated**: cycle stealing
(running it while the 65816 executes from PSRAM) kills the CPU on this cart, and three slot rules
were tried before that was established — `docs/bringup.md` has the evidence, don't retry it
without a scope. And PSRAM moves whole 16-bit words, so engine addresses and lengths on that side
round down to even.

`fpga/hx422_lean/tb/run-tb.sh` is the verification: three directed testbenches and 16 negative
controls, each checked to actually apply, build and fail.

- [docs/arm-filestream-manager.md](docs/arm-filestream-manager.md) — what the STM32 does now: the
  file handles, the music and FMV stream slots, and how SD data reaches PSRAM safely while the SNES
  runs.
- [docs/sd-dma.md](docs/sd-dma.md) — SD rework: the STM32 SDIO peripheral with DMA for MCU reads,
  plus an autonomous multi-block FPGA engine with clock-stretch backpressure. It's required before
  SD can stream into PSRAM while the SNES runs from ROM.

- [docs/bringup.md](docs/bringup.md) — build the HX-422 core, firmware, and probe ROM, and read the
  on-cart result.
- [docs/lean-core-architecture.md](docs/lean-core-architecture.md) — **the current direction**: lean
  core, bus release, vectors/ISR in BRAM, per-frame schedule, actor collider, FMV mode, audio plan.
- [docs/mixer.md](docs/mixer.md) — the 16-channel mixer with channel state in block RAM: built,
  co-simulated, fit.
- [docs/math-unit.md](docs/math-unit.md) — proposed trig and arithmetic registers: sin, cos,
  atan2, magnitude, multiply and divide, usable by the 65816 at any time.
- [docs/actor-engine.md](docs/actor-engine.md) — proposed actor engine: 128 actors, depth-ordered OAM,
  per-line flicker and pixel-exact collision, with no release.
- [docs/scaler.md](docs/scaler.md) — proposed, optional image scaler: scale and rotate a PSRAM image
  into SNES tiles, clipped to a box.
- [docs/plan.md](docs/plan.md) — **the build order**: a bottom-up waterfall of tasks T0–T16, each
  with its own gate. [docs/plan.html](docs/plan.html) is the rendered companion: a lane diagram,
  the task table, the file-handle byte map and the open questions. The Markdown stays canonical.
- [docs/file-api.md](docs/file-api.md) — two file handles for the 65816: open / read / write /
  close between SD and PSRAM.
- [docs/api.md](docs/api.md) — the game API in C on PVSnesLib: what `816-tcc` actually does, the
  two-entry calling convention, the frame loop, memory rules, and the header draft.

Hardware: FXPak Pro mk3 (Cyclone IV EP4CE15, STM32F401RCT6, 16 MB PSRAM).

## Layout

| Path | What |
|---|---|
| `fpga/hx422_lean/` | **Lean core (rev 0.2), the default.** Fixed 8 MB map, SNES writes above 512 KB, 928 LE. |
| `fpga/hx422/` | Reference core (rev 0.1): stock `sd2snes_base` imported verbatim (commit `ceed1b4`) plus a signature window. |
| `fpga/cores/collider/` | Actor collider: RTL, C golden model, co-sim, negative controls, standalone fit. |
| `fpga/cores/mixer/` | 16-channel mixer with channel state in block RAM: same verification kit. |
| `firmware/` | `sd2snes-hx422.patch` (registers carttype `$E3` → `fpga_hx422.bi3`) and the out-of-tree build. |
| `snes/` | Test ROMs (ca65). |
| `tools/` | `build-fpga.ps1` (Quartus in a copy, then pack) and `rlepack.c` (self-verifying `.bi3` packer). |
| `third_party/sd2snes` | Upstream sd2snes, pinned; never modified. |
| `build/` | All output. `build/sd/` mirrors the SD card. |
