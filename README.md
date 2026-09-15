# HX-422

Experimental successor to the HX-421 (FXPak Pro SNES coprocessor cart).
- **SNES:** runs the game from PSRAM like a normal cart, at FastROM speed.
- **FPGA:** a lean core that gains fixed-function engines one at a time: the mixer, the collider,
  the copy engine and the metatile fetcher.
- **STM32:** only handles files and streams.
- **Sharing PSRAM:** when the FPGA or ARM needs it, the SNES parks in WRAM for a "bus release".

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
- [docs/sorter.md](docs/sorter.md) — proposed actor sorter: depth-ordered OAM for top-down games,
  with flicker only on overloaded scanlines.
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
