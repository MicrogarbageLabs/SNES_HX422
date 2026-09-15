# HX-422: SD access rework (real DMA on both sides)

Status: **design, now optional** (see [arm-filestream-manager.md](arm-filestream-manager.md)).
Nothing here is built. Facts cite the vendored sd2snes tree and the HX-421
`fpga/build/h2_base` core.

## What's wrong today

1. **MCU reads are bit-banged.** `stm32f4xx/sdnative.c` clocks every nibble through GPIO, so the
   CPU is 100% busy during the access-latency wait (up to 100 ms by spec) and during the transfer.
2. **FPGA offload is one block at a time, with the MCU doing the hard part.** For every 512-byte
   block the MCU bit-bangs the command, spins until the start bit appears, eats it, then kicks the
   FPGA. It then spins on `GETSTATUS` while the FPGA clocks out 1,042 cycles (`fpga_sddma`,
   `sd_dma.v`). `sd_dma.v` has no start-bit detection and no multi-block mode.
3. **FPGA offload into PSRAM seizes the whole memory bus.** In `main.v`:

   ```verilog
   assign SD_DMA_TO_ROM = (SD_DMA_STATUS && (SD_DMA_TGT == 2'b00));
   wire free_slot = (SNES_cycle_end | free_strobe) & ~SD_DMA_TO_ROM;
   assign ROM_ADDR = (SD_DMA_TO_ROM) ? MCU_ADDR[23:1] : ... : MAPPED_SNES_ADDR[23:1];
   ```

   While a block goes to PSRAM, the PSRAM address bus belongs to the DMA, all other requestors
   stall, and **a SNES ROM fetch reads the wrong address.** Stock sd2snes only targets PSRAM while
   the SNES is held in reset (ROM loading). In-game streaming targets FPGA block RAM instead:
   `TGT=01` is the MSU DAC buffer and `TGT=10` is the MSU data buffer.
   - **HX-422 consequence:** "SNES runs from ROM" plus "refill PSRAM rings during gameplay" with
     the stock engine **would corrupt the running game on every refill.** HX-422 avoids that in two
     ways:
     - stock SD DMA only runs inside a bus release;
     - in-game music refills bounce through ARM SRAM instead
       ([arm-filestream-manager.md](arm-filestream-manager.md)).

     This rework would make the direct path safe during gameplay too. It's optional unless the
     bounce path turns out too slow.
   - **HX-421 heads-up:** the media firmware auto-plays `music1.wav` into a PSRAM ring. Any test ROM
     executing from ROM at the same time is exposed to this during each block.

## The rework

### Side 1: MCU destination → STM32 SDIO peripheral + DMA

The SD pins are already the F401's SDIO pins (AF12): **PC8–PC11 = D0–D3, PC12 = CK, PD2 = CMD**.

- **Clock:** the PLL is configured as HSE 8 MHz / 4 × 168 / 4 = 84 MHz, with PLLQ = 7, so
  **PLL48CLK = 48 MHz** is already running for USB. SDIOCLK = 48 MHz, and `CLKDIV=0` gives an
  SDIO_CK of **24 MHz**. That's default speed, 4-bit, **~12 MB/s**. Avoid the `BYPASS` bit.
- **DMA:** use **DMA2 stream 6, channel 4** for SDIO. SPI1_RX already uses DMA2 stream 0; SPI1_TX
  (for the audio-out fix) gets DMA2 stream 5, channel 3. There are no collisions. Use FIFO mode,
  INCR4 bursts, and the peripheral as flow controller.
- **Hardware does the waiting:** `DTIMER` enforces the read timeout, the DPSM finds the start bit,
  and DATA/CMD CRC is checked in hardware. That's free CRC, where the bit-bang path ignores CRC
  unless `CONFIG_SD_DATACRC` is set. Completion raises an interrupt, so **the CPU cost of a read
  is a few register writes.**
- **Errata to check in the F401 sheet before trusting it:** hardware flow control (`HWFC_EN`;
  leave it off), `NEGEDGE` clock dephasing (leave it off), and a spurious `CCRCFAIL` on R3
  responses such as ACMD41 (ignore it for R3).
- **Keep the proven bit-bang init.** `sdn_initialize` already handles the "card still sending
  from before reset" deselect dance. Once the card is selected and in 4-bit mode, switch the pins
  to AF12 and hand transfers to SDIO. The card doesn't care who clocks it.

### Side 2: FPGA destination → an autonomous multi-block engine

Replace the one-block `sd_dma.v` with an engine that:

1. **Drives the clock and finds the start bit itself.** It clocks while watching DAT0, and a
   timeout counter raises an error flag.
2. **Runs N blocks back-to-back.** For each block it captures 1,024 nibbles, skips the CRC and end
   bit, and waits for the next start bit. It stops with the clock parked high and raises `DONE`.
3. **Writes PSRAM through the arbiter like any other requestor.** No more `SD_DMA_TO_ROM` bus
   seizure. Bytes pack into 16-bit words in a small FIFO (half the PSRAM slots). The FIFO drains
   in `free_strobe` slots, the same gating that fixed the mixer's `cycle_end` corruption in 6b.
4. **Backpressure by stopping the SD clock.** When the FIFO is near full, it doesn't toggle CLK.
   The SD spec lets the host stop the clock mid-read; STM32 hardware flow control does the same
   thing. So **a busy PSRAM bus slows the burst down instead of dropping bytes.** The current
   `sd_dma.v` clocks blindly, which is only safe because it owns the bus.
5. **Checks CRC16 on all four data lines** (~100 LE) and sets an error flag so the firmware can
   retry. This also catches the rare handoff race below.
6. **Keeps the legacy mode** (single block, MCU-eaten start bit, partial start/end ranges) behind
   the old command, so `load_rom` works unchanged.

Estimated cost: ~300–500 LE plus possibly one M9K (unmeasured).

### The handoff (one burst)

1. The **MCU sets the PSRAM destination** (`set_mcu_addr`, existing) and **sends CMD18 through the
   SDIO command path only** (CPSM, `PWRSAV=1` so the clock runs only while the bus is busy). It
   checks the R1 response. This takes a few µs in hardware.
2. **PC12 goes to input mode**, the same move `fpga_sddma` makes today. The FPGA then owns the
   clock. The CLK pull-up (`sdn_init`) holds the line high, and the engine starts high, so there's
   no glitch edge. The SDIO clock idles low, so check the one pull-up rising edge on a scope; it
   lands in the access-latency gap, where the card ignores it.
3. The MCU **kicks the FPGA** ("autonomous, N blocks") and **returns immediately**. It doesn't spin.
4. The FPGA handles the access-latency wait, N blocks, backpressure, and CRC.
5. The **main loop polls status once per pass** (one short SPI read, never a spin inside chip
   select). On `DONE`, PC12 goes back to AF12, the MCU sends **CMD12** via the CPSM, and checks
   busy on DAT0 via IDR (readable in AF mode). The next burst can start.

**Race:** if the card emits the first start bit during the CMD18 response clocks, the FPGA arrives
late. The existing code prints "data start during response" for this case. It's rare, because the
first-block access latency is normally hundreds of µs against ~2 µs of response. The FPGA CRC check
turns it into a clean retry. A fallback if it shows up in practice: read a sacrificial lead-in
sector (S−1) through the SDIO data path, then hand off for S…S+N−1.

### Streaming on top: no FatFs in the hot path

`_USE_FASTSEEK` is already enabled in `ffconf.h`. At stream open, build the cluster link-map
table, which translates file offsets to sectors. The streamer then issues raw async bursts
(sector, count, destination) with no FAT reads during playback. The firmware can also warn if an
asset is fragmented. FatFs keeps using a blocking `disk_read` wrapper over the SDIO driver for
metadata, saves, and the menu.

## What it buys

| | Today | Reworked |
|---|---|---|
| CPU during access-latency wait | 100% (bit-bang spin) | 0 |
| CPU during transfer, MCU destination | 100% at ~2–4 MB/s (estimate) | ~0, 12 MB/s DMA |
| CPU during transfer, FPGA destination | spin on status for every block | ~0, one kick per burst |
| Worst-case blocking call | unbounded (100 ms spec) | a few µs of register and SPI work |
| SD→PSRAM while the SNES runs from ROM | **corrupts SNES fetches** | safe; the burst just slows under contention |
| Data CRC | off by default | hardware (MCU), RTL (FPGA) |

Since the mixer moved back into the FPGA, the ARM has no real-time audio loop to protect. This
rework is now about speed and CPU time, not correctness; see
[arm-filestream-manager.md](arm-filestream-manager.md).

## Bench ladder

1. **SDIO read into SRAM** after bit-bang init. Read a known file, compare CRC32, measure MB/s and
   the access-latency distribution. This is firmware-only and runs on the stock core.
2. **Legacy offload still works** after the pin-mode dance, using the stock `load_rom` path.
3. **New engine in simulation:** an iverilog SD-card model with a configurable access-latency gap
   and gaps between blocks, a start bit placed during the response, and a PSRAM model that
   withholds slots. Assert byte-exact output, no drops, and that CRC errors get flagged.
4. **Contention test on hardware:** a ROM-resident SNES program checksums its own code or data
   every frame while the M4 streams continuous bursts into a PSRAM ring. Expect zero SNES
   mismatches and a byte-exact ring, and measure burst throughput under ROM execution.
5. **Hook into the stream arbiter:** replace the blocking `offload` seam in `hx421_stream` with
   async submit plus poll. The host tests already mock that seam.
