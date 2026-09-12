# HX-422 lean-core architecture

Status: **direction set 2026-09-12; lean core rev 0.2 built, not yet on hardware.** This
supersedes the ARM-mixer plan in [arm-mixer-architecture.md](arm-mixer-architecture.md), which
stays as a record of the options considered.

## The pivot

- **The SNES 65816 runs everything**, from ROM (PSRAM), like a normal cartridge. No WRAM-resident
  engine, no ARM-side game logic.
- **The FPGA gets a minimal base** plus fixed-function engines added one at a time, starting with
  the audio mixer, which fits again once the base is small.
- **The ARM only services load requests**: open a file, seek, and stream a span into PSRAM using
  the stock SD DMA. No mixing, no stream arbiter, no management. Its in-game job is the stock loop
  plus one command handler.
- **No management logic in the FPGA.** Loads are 65816-driven `memload` calls; the 65816 decides
  what is resident. With 8 MB there's no need for a streaming sound-effect engine.

## Lean core (rev 0.2): measured

| | Stock base + signature (rev 0.1) | Lean core (rev 0.2) |
|---|---|---|
| Logic elements | 6,322 (41%) | **928 (6%)** |
| Memory bits | 155,726 (30%) | 8,192 (2%): just the snescmd BRAM |
| DSP multipliers | 2 | 0 |
| Worst setup slack | +0.145 ns | +0.179 ns |
| Packed `.bi3` | 145 KB | 64 KB |

It keeps what the stock firmware needs to load and run a game: the SNES bus synchronisers, SPI and
`mcu_cmd` (synthesis prunes everything it decodes that nothing consumes), SD DMA, the MCU slot state
machine, and the `$2A00`–`$2FFF` snescmd BRAM. The firmware's `load_rom` waits on snescmd for the
menu's reset handshake, so that BRAM is not optional. Everything else is gone: mappers, save RAM,
BS-X, cheats, CTX, the DMA core, MSU-1 and the DAC, RTC/S-RTC, and the `$213F`/`$2100` patches.

### Memory map (SNES address A → PSRAM byte P)

| SNES | PSRAM | |
|---|---|---|
| `$C0-$FF:0000-FFFF` | `0x000000-0x3FFFFF` | 4 MB linear |
| `$40-$7D:0000-FFFF` | `0x400000-0x7DFFFF` | 3.875 MB linear |
| `$00-$3F`,`$80-$BF:8000-FFFF` | = the same offset in `$C0-$FF` | HiROM mirror; vectors come from `0x00FFxx` |

`P = {0, ~A23 & A22, A[21:0]}`, selected by `/ROMSEL` alone. `0x7E0000-0x7FFFFF` sits behind the
WRAM banks and is unreachable, as on any ExHiROM cart. **SNES writes are allowed for
`P >= 0x080000`**; the low 512 KB is the code region and read-only from the SNES. The firmware's
own PSRAM areas (menu, save, scratchpad) are all at `0xC00000` and up, outside the window.

ROMs use the HiROM layout with header byte map `$31` and carttype `$E3`, which the HX-422 firmware
maps to `/sd2snes/fpga_hx422.bi3`.

The signature `'HX422' 0 2 $A5` sits at `$2800-$2807` in the I/O banks. It's fabric, not PSRAM, so
it stays readable while PSRAM is busy.

## Bus release (the HX-420 pattern)

The 65816 hands the PSRAM bus to the FPGA and ARM for a bounded window, then takes it back:

1. The 65816 writes a command block into the BRAM mailbox and rings the doorbell.
2. It jumps to a few bytes of spin code in WRAM and polls a **sentinel** in BRAM (not PSRAM). It
   touches neither PSRAM nor ROM while it spins.
3. The FPGA and ARM own PSRAM: the stock SD DMA can seize the whole bus safely, and FPGA engines
   run at full bandwidth.
4. Completion writes the sentinel; the 65816 returns to ROM.

Rules:

- **Two explicit sentinel values** (e.g. `BUSY=$A5`, `DONE=$5A`). Anything else means keep
  waiting, so open bus or a stale byte can never release the CPU early.
- **The CPU leaves PSRAM before the bus is taken; the bus is returned before DONE is posted.**
- Interrupts are off during a release, or the vectors must point into WRAM (they're read from
  PSRAM `0x00FFxx`).

Releasing the bus also removes the hazard found during the HX-422 SD analysis: stock SD DMA into
PSRAM seizes the bus and would corrupt a ROM-executing CPU. Inside a release that doesn't matter,
so **no new SD engine is needed for loads.**

## `memload` and friends

65816-side routines with one command-block shape each, all executed inside a release:

| Call | Does | Who |
|---|---|---|
| `memload(file, offset, dest, len)` | stream a file span into PSRAM | ARM: FatFs lookup + seek, stock SD DMA to `dest` |
| `memset(dest, value, len)` | fill PSRAM | FPGA or ARM (ARM works today via MCU writes) |
| `memcpy(dest, src, len)` | copy within PSRAM | FPGA copy engine (small) |

`file` is a short path string in the block, or an asset id the firmware maps to a path. Dest and
length are 24-bit PSRAM addresses. No FPGA state survives a call.

The command block lives in snescmd BRAM. The SNES → snescmd → MCU path is the one the stock
in-game hooks already use on every sd2snes, which is safer than the generic config-register path
that failed on HX-421 silicon.

## Per-frame schedule

One short release per frame lets fixed-function engines use PSRAM without contending with a
ROM-executing CPU:

```
|<------------------ frame ------------------>|
 vblank: NMI DMA from BRAM staging -> VRAM/OAM/CGRAM   (PSRAM free: engines run)
 release (~0.5 ms): FPGA copies PSRAM -> BRAM          (mixer queues, next frame's DMA staging)
 active display: 65816 game logic from ROM             (engines finished; results in BRAM)
```

- **Mixer:** during the release the FPGA fills per-channel BRAM queues from PSRAM. The mixer reads
  only BRAM, so it never contends with the CPU. At 44.1 kHz, 8 mono channels × 735 samples × 2 B
  is 11.8 KB per frame. PSRAM moves that in about 0.45 ms; the BRAM queues cost roughly 16 KB of
  M9K for about 1.4 frames of cover per channel.
- **Per-frame DMA data** gets staged into BRAM during the release. **The NMI DMA then reads BRAM**,
  so it works while PSRAM belongs to the engines.
- **While the NMI DMA runs**, the collision solver and the bulk metatile fetcher (the tiles around
  each actor) run against PSRAM. Their results sit in BRAM, ready for next frame's game logic.

## Next steps

1. Hardware: `hx422_memtest.sfc` on the lean core (see [bringup.md](bringup.md)).
2. Bus release: BRAM sentinel plus a WRAM spin stub, then an ARM `memload` handler on snescmd.
3. Mixer back in (it was 3,170 LE on the HX-421), fed from BRAM queues filled in the release.
4. Collision and metatile engines on the NMI-DMA window.
