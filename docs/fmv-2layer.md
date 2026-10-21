# Two-layer FMV: VRAM and DMA plan

Status: **design agreed 2026-10-21, not built.** This replaces the single-layer 4bpp FMV
(tag `fmv-player`) with a 4bpp picture plus a 2bpp grayscale layer added by colour math, with
subtitles as a streamed bitmap. Nothing in the encoder, packer or player implements it yet.

## The shape

- **240×192 at 20 fps**, mode 1, with 16 force-blanked lines top and bottom. That gives each
  vblank a 70-line DMA window.
- **BG1 (4bpp)** is the picture: 7 palettes (1–7), 1¾ buffers, one map rewritten at each flip.
- **BG3 (2bpp)** is the gray layer: a full per-position bitmap (no tile cap), a single fixed
  map, and two frames overlapped in VRAM. It sits on the sub screen and is added to BG1
  (additive colour math, BG1 only). Its palette is CGRAM 0–3.
- **BG2 (4bpp)** carries subtitles: a 21×3-tile (168×24 px) bitmap, drawn over the picture.
- **Each video frame spans 3 refreshes.** Each refresh has a vblank burst (V0 is the flip, then
  V1 and V2) followed by an H-blank siphon during display (S0, S1, S2).
- **No sprites.** OAM isn't uploaded, and the flip vblank has no room for it.

## Bandwidth

| Source | Per refresh | Per video frame |
|---|---|---|
| Vblank, 70 lines × ~163 B | ~11,400 | ~34,200 |
| H-blank siphon, 192 lines × 24 B | 4,608 | 13,824 |
| **Total** | | **~48,000** |

**The 70-line vblank figure is an estimate** from the 62-line window measured on the cart
with `snes/dma_window.s` (10,135 B in one DMA, about 163 B per line). It needs a cart measurement before the flip vblank's
~520 B margin is trusted.

**The siphon is HDMA only, no CPU.** It uses the `hs_d6` layout: ch0 writes `$80` to `$2100`,
ch1–6 are mode 5 to `$2118` (24 B), and ch7 writes `$0F` to `$2100`. That uses all 8 channels.
**It passed on the cart on 2026-10-21:**
- the verify band is exact (114 tiles, the last tile half written as expected);
- the stripe band's left edge is clean on every line, including line 174, where HDMA reloads its
  table, and the bottom of the band.

The H-IRQ + GP-DMA path (`irq_siphon`) reached 26 B a line at HTIME 242. It wasn't chosen,
because it costs a CPU wait on every line. See `snes/hdma_siphon/README.md`.

## Gray overlap

A 2bpp frame is 720 tiles, 11,520 B. The BG3 tile base moves in 8 KB steps, so frame B sits
8 KB above frame A and they share 3,328 B: A's tiles 512–719 are the same bytes as B's tiles
0–207.

At each flip, V0 writes the incoming frame's part of the shared block. That memory has just
stopped being displayed. The non-shared part of the next frame goes in during display through
the siphon, into memory that isn't on screen.

Both frames use the same fixed map (position p → tile p), so the gray layer never needs map
writes. The 4bpp layer uses the same trick with its shared slot 3.

## VRAM map (word addresses)

| Words | Bytes | Contents | Written |
|---|---|---|---|
| `$0000–$0FFF` | 8,192 | **Gray A only:** A's tiles 0–511 | siphon, while B is on screen |
| `$1000–$167F` | 3,328 | **Gray shared:** A's tiles 512–719 = B's tiles 0–207 | V0 |
| `$1680–$267F` | 8,192 | **Gray B only:** B's tiles 208–719 | siphon, while A is on screen |
| `$2680–$31BF` | 5,760 | 4bpp slot 0 (even frames) | V1/V2 |
| `$31C0–$3CFF` | 5,760 | 4bpp slot 1 (even) | V1/V2 |
| `$3D00–$483F` | 5,760 | 4bpp slot 2 (even) | V1/V2 |
| `$4840–$537F` | 5,760 | **4bpp slot 3, shared:** always screen quarter 3 | V0 |
| `$5380–$5EBF` | 5,760 | 4bpp slot 4 (odd) | V1/V2 |
| `$5EC0–$69FF` | 5,760 | 4bpp slot 5 (odd) | V1/V2 |
| `$6A00–$753F` | 5,760 | 4bpp slot 6 (odd) | V1/V2 |
| `$7540–$77FF` | 1,408 | **Subtitle tiles,** 44 (BG2 tiles 340–383) | V1/V2 |
| `$7800–$7AFF` | 1,536 | **Shared map, rows 0–23:** BG1 video map | V0 |
| `$7B00–$7B5F` | 192 | **Shared map, rows 24–26:** BG2 subtitle layout | once per clip |
| `$7B60–$7BFF` | 320 | **Subtitle tiles,** 10 (BG2 tiles 438–447) | V1/V2 |
| `$7C00–$7EFF` | 1,536 | **Gray map, rows 0–23:** fixed, position p → tile p | once per clip |
| `$7F00–$7FFF` | 512 | **Subtitle tiles,** 16 (BG2 tiles 496–511) | V1/V2 |

**Tile numbers stay within 0–1023 of their base:**
- 4bpp: even frames use tiles 104–823 from `$2000`; odd frames use 132–851 from `$4000`.
- Gray: both frames use tiles 0–719.
- Subtitles: 340–511 from `$6000`.

**Tile bases sit on 8 KB boundaries, maps on 2 KB boundaries.**

**The subtitle tiles don't need to be contiguous,** because the BG2 map lists tile numbers freely.
There are 70 of them: 63 for the bitmap, 1 all-zero tile for the blank entries beside the text,
and 6 spare.

**Each memory region is read by only one layer:**
- BG1 never shows map rows 24–31.
- BG3 never shows gray map rows 24–31.
- BG2's tile numbers 0–339 would point into 4bpp slots 5–6, but its map never uses them.

## Registers

| Register | Even frame | Odd frame | Notes |
|---|---|---|---|
| BG12NBA | `$62` | `$64` | BG2 base `$6000` (high nibble), BG1 base `$2000` / `$4000` (low nibble) |
| BG34NBA | `$00` | `$01` | BG3 gray base `$0000` / `$1000` |
| BG1SC, BG2SC | `$78` | `$78` | shared map, 32×32 |
| BG3SC | `$7C` | `$7C` | |

**Even frames** show 4bpp slots 0–3 and gray A. **Odd frames** show slots 3–6 and gray B. V0
writes BG12NBA and BG34NBA together with the flip data.

**Fixed for the clip:**
- **Mode and colour math:** mode 1; additive colour math on BG1 only, with BG3 on the sub screen.
- **BG1 vertical scroll:** places map row 0 on the first picture line.
- **BG2 scroll:** sets where the text sits on screen. Its vertical scroll puts map rows 24–26 on
  the text lines. Video map entries have priority 0 and subtitle entries priority 1, so in mode 1
  the text draws over the picture.
- **BG2 on/off:** BG2 is off at the top of every refresh. One HDMA write to TM turns it on at the
  first text line, and a second turns it off after the band, unless the band ends at the bottom
  of the picture. Without that second write, BG2 would display rows 27–31, which hold tile data,
  as a map. These writes take a channel from the siphon on those lines, a few bytes each.

## CGRAM

| Entries | Use |
|---|---|
| 0 | backdrop / transparent |
| 1–3 | fixed gray values: BG3 palette 0, and BG2's near-black outline/shadow colours |
| 4–15 | 12 free subtitle colours (BG1 palette 0, which the video never uses) |
| 16–127 | video palettes 1–7 |

**The 4bpp encoder must never assign BG1 palette 0.**

## Per-refresh schedule

**Even frame on screen** (slots 0–3, gray A), building the odd frame:

| Phase | Writes | Bytes |
|---|---|---|
| **V0, the flip** | 4bpp quarter 3 → slot 3 (5,760); BG1 map (1,536); palettes (256); gray shared block (3,328); BG12NBA, BG34NBA | 10,880 of ~11,400 |
| S0 | gray B-only, part 1 | 4,608 of 4,608 |
| V1 | 4bpp 8,640 → slots 4–6; subtitle half (1,008) | 9,648 |
| S1 | gray B-only, part 2 | 3,584 of 4,608 |
| V2 | 4bpp 8,640 → slots 4–6; subtitle half (1,008) | 9,648 |
| S2 | free | 0 of 4,608 |

**Odd frames are the mirror image:** quarters 0–2 go to slots 0–2, and the siphon fills gray
A-only.

**The gray non-shared part is one contiguous VRAM run,** so each siphon pass sets VMADD once, in
the vblank before it.

**The subtitle is split across V1 and V2,** so the bitmap's halves change one refresh (about
17 ms) apart. To make every change land at once, put all 2,016 B in V1 (10,656 B, tight).

**Spare per video frame: about 7,100 B** (S2, most of S1, about 1,750 B in each of V1 and V2).
It covers the siphon bytes lost on the TM lines and could later carry an OAM upload in V1 or V2.

## Subtitles

**The encoder renders each cue to a 4bpp bitmap,** so any script works: kanji, both kana sets,
and proportional English. A 12×12 font gives two lines of about 14 Japanese characters.

**The bitmap changes in a vblank, out of phase with the picture flip.** It lands one or two
refreshes (17–33 ms) from the picture change, which isn't visible. It never tears, because the
whole write happens in vblank.

**The record format reserves the subtitle bitmap slot in every frame,** blank when there's no
text, so its bandwidth is always there. It can update at the full 20 fps, so the encoder can
animate a colour wipe (for karaoke), using colours 4–15 for border, fill and wipe.

## Stream per video frame

| Data | Bytes |
|---|---|
| 4bpp tiles | 23,040 |
| BG1 map | 1,536 |
| Palettes | 256 |
| Gray tiles | 11,520 |
| Subtitle bitmap | 2,016 |
| **Total** | **38,368** (~767 KB/s at 20 fps) |

**This is above the 510 KB/s the current FMV streams.** John expects the SD card to handle it.
The 512 KB Bus-2 SRAM ring holds 13 frames at this size.

**No sound effects during FMV:** there's no PSRAM SFX space; a skip-button blip goes through the
APU.

## Work list

1. **Encoder:** extend `tools/hx422_fmv2l_encode.c` (the 2-layer quality probe from 2026-10-19):
   - a 240×192 option;
   - never assign BG1 palette 0;
   - a subtitle input rendered to the 168×24 bitmap.
2. **Packer:** lay each frame out by phase (V0, V1, V2, siphon) into `.hxv` records.
3. **Player:**
   - siphon HDMA tables, with the TM writes for BG2 on the text lines;
   - the 70-line window;
   - BG2/BG3 setup and colour math;
   - reworked WRAM buffers, so siphon sources can be read during display.
4. **Cart checks:**
   - measure the 70-line vblank window;
   - confirm the SD stream rate at about 767 KB/s.
