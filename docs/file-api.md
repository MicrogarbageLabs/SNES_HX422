# HX-422 file handles (task T3)

Status: **passed on the cart, 2026-09-19** (firmware 20260919144114, `hx422_t3.sfc`). The 65816 opens
up to **two files** and moves data between the SD card and PSRAM in either direction. The ARM only executes the requests; it keeps no game logic. This
replaces the earlier single-shot `memload` (which is OPEN + READ + CLOSE) and sits beside the ARM's
own stream slots for music and FMV.

## Operations

| Op | Code | Arguments | Effect |
|---|---|---|---|
| **PING** | 1 | payload | T1's round trip. The only op that doesn't run in a release. |
| **LOAD** | 2 | path, file offset, PSRAM destination, length | OPEN + READ + CLOSE in one release, through the stock `file_handle`. It backs `hx_asset_load`. |
| **RELEASE** | 3 | — | An empty release: the ARM answers BUSY with DONE. Bring-up only. |
| **OPEN** | 4 | slot (0/1), path, mode | `f_open` into that slot. Reopening an open slot closes it first. Reports the file size. |
| **READ** | 5 | slot, file offset (32-bit), PSRAM destination (24-bit), length (24-bit) | SD → PSRAM with the stock SD-to-PSRAM DMA (`ff_sd_offload`, the path `load_rom` uses). The first `f_read` covers only the rest of the start sector, so an unaligned offset costs one partial sector and everything after it moves as whole sectors. |
| **WRITE** | 6 | slot, file offset, PSRAM source, length | PSRAM → SD. The ARM reads PSRAM 512 bytes at a time over its FPGA link (`sram_readblock`, the path stock firmware saves cart SRAM with), then `f_write`s them. |
| **CLOSE** | 7 | slot | `f_close`, which flushes. Closing a closed slot is OK. |
| **SDLOCK** | 19 | mode (+20): 1 unlock, 0 lock | The write lock, below. Locking closes every slot open for writing, which flushes it, and DONE comes after that. |
| SPLIT_READ | — | slot, file offset, two PSRAM destinations, block size, length per destination | Block-interleaved stereo to two destinations. |

Results: a status byte, the bytes transferred, and the file size after any op on an open slot.

| Status | Meaning |
|---|---|
| `00` | OK |
| `01` | timed out: set by the 65816 when the ARM never posts DONE |
| `02` | unknown op |
| `03` | bad slot (not 0 or 1) |
| `04` | slot not open |
| `05` | bad path: the sandbox refused it |
| `08` | the card is locked: a write, create or truncate without `hx_sd_unlock` |
| `20` | short: fewer bytes than asked, at end of file or with the disk full |
| `4x` | FatFs error `x` (`FRESULT`): `44` no such file, `45` no such folder, `47` denied, and so on |

**The write lock.** The card is read-only to a game until `hx_sd_unlock`, and the firmware holds
that, so a crashed game writing wild can't damage the card: OPEN for writing and WRITE answer `08`.
Every ROM load and every RESET lock it again. Unlock only for the save itself. `hx_sd_lock` closes
whatever is open for writing and returns when it's on the card, so the game is halted until the
save is safe. Tell the player not to power off or reset until it returns.

```c
hx_text_print(2, 12, "SAVING - DO NOT POWER OFF OR RESET");
hx_sd_unlock();
st = hx_open(0, "save.dat", HX_TRUNC);
if (!st) st = hx_write(0, 0UL, hx_psram_addr(&save), (u32) sizeof(save));
if (!st) st = hx_close(0);
s2 = hx_sd_lock();                      /* always, even after a failure */
if (!st) st = s2;
```

OPEN modes, OR'd together: `HX_READ` 1, `HX_WRITE` 2, `HX_CREATE` 4 (create the file if it's
missing), `HX_TRUNC` 8 (create it, or empty it if it exists). CREATE and TRUNC imply WRITE.

## C API

```c
u16 hx_open(u16 slot, const char *path, u16 mode);
u16 hx_read(u16 slot, u32 offset, u32 dst, u32 len);    /* file -> PSRAM */
u16 hx_write(u16 slot, u32 offset, u32 src, u32 len);   /* PSRAM -> file */
u16 hx_close(u16 slot);
u32 hx_size(void);          /* the size the last file op reported */
extern u32 hx_file_done;    /* the bytes it moved */
u16 hx_load(const char *path, u32 dst, u32 len);
```

Each call is one release and blocks until DONE. The slot and mode are `u16` rather than `u8`
because 816-tcc pushes a `u8` argument as a single byte, which would make every later argument's
stack offset odd.

## Protocol

1. The 65816 fills the command block and bumps its sequence byte.
2. It enters a release: parks in the WRAM stub, sentinel set to BUSY.
3. The ARM's in-game loop sees BUSY. It executes the command, writes the result fields, then sets
   the sentinel to DONE.
4. The 65816 leaves the release and reads the result.

**BUSY is the doorbell, not the sequence byte.** The stub writes it from WRAM and the ARM answers
with DONE, so it is a fresh edge every time. Going by the sequence instead was a bug, found on the
cart at T4: returning to the sd2snes menu reconfigures the FPGA, which zeroes the block, so the
next game's first request repeated a number the ARM had already run. It was ignored, and the 65816
waited in the stub until its watchdog fired. PING has no release and still goes by the sequence,
with the ARM accepting the first one after any game load.

The command block lives in the `$2A00` window, which the ARM already reads and writes through the
stock snescmd path (the one path proven on every sd2snes game). **Settled at T1: `$2B00–$2B9F`.**

The firmware's own use of that window is dense: hook code at `$2A10` (240 bytes, to `$2AFF`), WRAM
cheat patches growing upward from `$2AD8` at six bytes each, NMI variables at `$2BA0–$2BFF`, and
the execute area at `$2C00`. Cheats alone would reach `$2B00` after about five patches. So for
HX-422 carts the firmware now skips both the in-game hook and cheat programming: the lean core has
no cheat or hook engine, so neither could ever run, and the window stays ours.

The layout as built. T1 fixed the first eight bytes and T2 the sentinel, so the slot and mode
moved up from the draft's `+2`/`+3`.

| Offset | Field |
|---|---|
| 0 | sequence (bump to submit) |
| 1 | op |
| 2 | ack: the ARM echoes the sequence here |
| 3 | status (ARM → SNES) |
| 4–7 | file offset (PING: payload at 4–5, reply at 6–7) |
| 8–10 | PSRAM address |
| 11–13 | length |
| 14 | sentinel: BUSY `$A5` from the parked stub, DONE `$5A` from the ARM, last |
| 15–17 | bytes transferred (ARM → SNES), updated as it goes |
| 18 | stage (bring-up): how far the ARM got |
| 19 | slot |
| 20 | mode |
| 24–27 | file size (ARM → SNES) |
| 32–95 | path, NUL-terminated (OPEN and LOAD) |

## Rules

- **Only inside a release.** READ's SD DMA takes the whole PSRAM bus, so the CPU must be parked in
  WRAM. WRITE doesn't strictly need a release, but one protocol is simpler.
- **The PSRAM destination can be anywhere the ARM can write, including the SNES's read-only low
  512 KB.** So a game can load a code bank or overlay while it's parked. Only the SNES itself is
  barred from writing there.
- **Path sandbox:** paths resolve inside the folder the ROM was loaded from, so a game bug can't
  damage the rest of the card. HX-421's dev mode used the same pattern.
  - The folder comes from `current_filename`, which `load_rom` copies from the name it actually
    opened. **Not `file_lfn`:** that is a scratch buffer, and what it holds depends on how the ROM
    was launched (browsed, picked from recents, a favourite, autoboot). On the cart that gave FatFs
    "no such path" (status `45`) for a game whose data file was sitting right beside it, while the
    same build worked for a ROM launched another way.
  - After OPEN and LOAD the ARM echoes the path it resolved into its own field, `$2B4A-$2B6F`
    (`HX_REL_PATH`: NUL terminated, the last 37 characters of a longer path), so a game (or a test
    ROM) can show exactly what was tried. The name field (`+32`, 31 characters + NUL) is only ever
    read. Until firmware 2026-10-19 the echo went back over the name, 63 bytes of it running into the
    clock at `$2B40`, and a second resolve of the same block put the ROM's folder in twice.
  - A leading `/` means the game's folder, not the card's root.
  - Backslashes, drive colons, control characters, and empty, `.` or `..` components are refused
    with status `05`. Subfolders are fine.
- **The DMA bypasses FatFs's sector cache.** Before a READ on a file open for writing, the ARM
  flushes it with `f_sync`. After any READ it marks the cache empty (`dsect = 0`), so a later
  partial WRITE re-reads the sector instead of merging stale bytes.
- **A failed offloaded read leaves FatFs's offload flags set,** which would send the firmware's own
  later reads to PSRAM. The ARM clears them after every READ and LOAD.
- **Leaving the game closes its files.** When the loaded ROM is no longer an HX-422 one (back in the
  menu, say), the ARM closes both slots, which flushes them.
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

A test ROM (`hx422_t3.sfc`, [bringup.md](bringup.md)):
1. Opens a known file and reads it into PSRAM.
2. Checks every byte.
3. Modifies a region.
4. Writes it to a new file.
5. Closes and re-opens that file, reads it back, and verifies.

The new file must also compare correctly on a PC.

The ROM also:
- reads part of the file from an unaligned offset;
- keeps both slots open at once;
- patches the new file with an unaligned write, which must not truncate it;
- checks three refusals: a `..` path, a missing file, and a read on a closed slot.
