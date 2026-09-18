# HX-422 file handles (task T3)

Status: **design draft.** The 65816 opens up to **two files** and moves data between the SD card
and PSRAM in either direction. The ARM only executes the requests; it keeps no game logic. This
replaces the earlier single-shot `memload` (which is OPEN + READ + CLOSE) and sits beside the ARM's
own stream slots for music and FMV.

## Operations

| Op | Arguments | Effect |
|---|---|---|
| **OPEN** | slot (0/1), path, mode: read, write, create, truncate | `f_open` into that slot. Returns status and file size. |
| **READ** | slot, file offset (32-bit), PSRAM destination (24-bit), length (24-bit) | SD → PSRAM via the stock SD-to-PSRAM DMA (`ff_sd_offload`, the path `load_rom` uses) |
| **WRITE** | slot, file offset, PSRAM source, length | PSRAM → SD: the ARM reads PSRAM over its FPGA link in chunks (the path stock firmware uses to save cart SRAM), then `f_write` |
| **CLOSE** | slot | `f_close`, which flushes |
| **LOAD** | path, PSRAM destination, maximum length | OPEN + READ + CLOSE in one release. Used by `hx_load_sfx`. |
| **SPLIT_READ** | slot, file offset, two PSRAM destinations, block size, length per destination | Reads block-interleaved stereo, sending alternate blocks to the two destinations. Used by `hx_load_2ch` for primed heads. |

Results: a status code (FatFs `FRESULT`, 0 = OK), bytes transferred, and the file size after OPEN.

## Protocol

1. The 65816 fills the command block and bumps its sequence byte.
2. It enters a release: parks in the WRAM stub, sentinel set to BUSY.
3. The ARM's in-game loop sees the new sequence number. It checks and executes the command, writes
   the result fields, then sets the sentinel to DONE.
4. The 65816 leaves the release and reads the result.

The command block lives in the `$2A00` window, which the ARM already reads and writes through the
stock snescmd path (the one path proven on every sd2snes game). **Settled at T1: `$2B00–$2B9F`.**

The firmware's own use of that window is dense: hook code at `$2A10` (240 bytes, to `$2AFF`), WRAM
cheat patches growing upward from `$2AD8` at six bytes each, NMI variables at `$2BA0–$2BFF`, and
the execute area at `$2C00`. Cheats alone would reach `$2B00` after about five patches. So for
HX-422 carts the firmware now skips both the in-game hook and cheat programming: the lean core has
no cheat or hook engine, so neither could ever run, and the window stays ours.

| Offset | Field |
|---|---|
| 0 | sequence (bump to submit) |
| 1 | op |
| 2 | slot |
| 3 | mode / flags |
| 4–7 | file offset |
| 8–10 | PSRAM address |
| 11–13 | length |
| 14 | status (ARM → SNES) |
| 15–17 | bytes transferred (ARM → SNES) |
| 18–21 | file size (ARM → SNES, after OPEN) |
| 32–95 | path, NUL-terminated (OPEN only) |

## Rules

- **Only inside a release.** READ's SD DMA takes the whole PSRAM bus, so the CPU must be parked in
  WRAM. WRITE doesn't strictly need a release, but one protocol is simpler.
- **The PSRAM destination can be anywhere the ARM can write, including the SNES's read-only low
  512 KB.** So a game can load a code bank or overlay while it's parked. Only the SNES itself is
  barred from writing there.
- **Path sandbox:** paths resolve inside the game's own folder, and `..` is rejected, so a game bug
  can't damage the rest of the card. HX-421's dev mode used the same pattern.
- **Two handles, separate from the stream slots.** Music streams A and B and the FMV stream belong
  to the ARM's stream command and don't use these two slots.
- **Speed:**
  - READ runs at SD DMA speed, several MB/s.
  - WRITE is slower because PSRAM is read over the MCU link. That's fine for saves and logs.
  - Very long operations get split into chunks by the ARM. The 65816 just waits on the sentinel,
    and gives up after a frame-count watchdog.
- **Saves** become ordinary files, which also covers HX-421's no-cart-RAM decision: explicit
  serialize to PSRAM, then WRITE.

## Gate

A test ROM:
1. Opens a known file and reads it into PSRAM.
2. Checksums it.
3. Modifies a region.
4. Writes it to a new file.
5. Closes and re-opens that file, reads it back, and verifies.

The new file must also compare correctly on a PC.
