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

Hardware: FXPak Pro mk3 (Cyclone IV EP4CE15, STM32F401RCT6, 16 MB PSRAM).
