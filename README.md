# HX-422

Experimental successor to the HX-421 (FXPak Pro SNES coprocessor cart). The main departure is
that the STM32 M4 mixes audio in software instead of the FPGA. That frees roughly 20% of the
EP4CE15 and all its DSP multipliers, and it lets the SNES run from ROM like a normal cart.
During FMV the SNES is parked in WRAM (the "cart release") and DMAs straight from a PSRAM ring.

- [docs/arm-mixer-architecture.md](docs/arm-mixer-architecture.md) — the design consideration:
  CPU/SRAM/SPI budgets, where the latency buffers live, the reflow question, and the FMV release
  protocol.
- [docs/sd-dma.md](docs/sd-dma.md) — SD rework: the STM32 SDIO peripheral with DMA for MCU reads,
  plus an autonomous multi-block FPGA engine with clock-stretch backpressure. It's required before
  SD can stream into PSRAM while the SNES runs from ROM.

- [docs/bringup.md](docs/bringup.md) — build the HX-422 core, firmware, and probe ROM, and read the
  on-cart result.
- [docs/lean-core-architecture.md](docs/lean-core-architecture.md) — **the current direction**: lean
  core, bus release, vectors/ISR in BRAM, per-frame schedule, actor collider, FMV mode, audio plan.
  (It supersedes `arm-mixer-architecture.md`.)
- [docs/mixer.md](docs/mixer.md) — the 16-channel mixer with channel state in block RAM: built,
  co-simulated, fit.
- [docs/plan.md](docs/plan.md) — **the build order**: a bottom-up waterfall of tasks T0–T13, each
  with its own gate. [docs/plan.html](docs/plan.html) is the rendered companion: a lane diagram,
  the task table, the file-handle byte map and the open questions. The Markdown stays canonical.
- [docs/file-api.md](docs/file-api.md) — two file handles for the 65816: open / read / write /
  close between SD and PSRAM.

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
