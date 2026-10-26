# Two-layer FMV: VRAM and DMA plan

Status: **plays on the cart (2026-10-22).** This replaces the single-layer 4bpp FMV
(tag `fmv-player`) with a 4bpp picture plus a 2bpp grayscale layer added by colour math, with
subtitles as a streamed bitmap. Encoder, packer, stream port (core rev 0.36) and player are built;
see the work list for what's left.

## The shape

- **240×192 at 20 fps**, mode 1, with 16 force-blanked lines top and bottom. That gives each
  vblank a 70-line DMA window.
- **BG1 (4bpp)** is the picture: 7 palettes (1–7), 1¾ buffers, one map rewritten at each flip.
- **BG3 (2bpp)** is the gray layer: a full per-position bitmap (no tile cap), a single fixed
  map, and two frames overlapped in VRAM. It sits on the sub screen and is added to BG1
  (additive colour math, BG1 only). Its palette is CGRAM 0–3.
- **BG2 (4bpp)** carries subtitles: a 21×3-tile (168×24 px) bitmap, drawn over the picture,
  with a switchable translucent box behind the text (see Subtitles).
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
- **Mode and colour math:** mode 1; additive colour math on BG1 and the backdrop, with BG3 on the
  sub screen.
- **The side columns (x 0–7, 248–255):** window 1 is x 8–247, and TMW/TSW mask BG1 (main) and
  BG3 (sub) outside it, so the backdrop (CGRAM 0, black) plus COLDATA (black) shows there. Until
  the subtitle box this was colour window 1's clip to black; the colour window is the box's now.
- **BG1 vertical scroll:** places map row 0 on the first picture line.
- **BG2 scroll:** sets where the text sits on screen. Its vertical scroll puts map rows 24–26 on
  the text lines. Video map entries have priority 0 and subtitle entries priority 1, so in mode 1
  the text draws over the picture.
- **BG2 on/off:** BG2 must show only on the band, map rows 24–26 (at most lines 177–200);
  elsewhere it would display the BG1 map and rows 27–31, which hold tile data, as a map. Until the
  box, TM switched it on in line 176's hblank and off in line 200's. Now TM has BG2 for the whole
  clip (with subtitles on), and BG2 is masked by window 1 OR NOT window 2 (window 2, the box,
  lies inside window 1, or is empty), which is the whole line: TMW masks BG2 on every line but the
  band's, t+1..b (176 and 200, or the box's lines from the stream). On a refresh with a siphon,
  channel 6's line at t and b writes TMW, TSW, CGWSEL and CGADSUB (mode 4 at `$212E`; see the
  player below); without one, the CPU writes them in those hblanks itself.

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

**The box (2026-10-25, built, not yet on the cart).** John asked for a switchable translucent box
behind the text, sized by the stream, so the text reads over any picture.
- **On screen:** on the box's lines the picture (BG1 and the backdrop) is halved inside the box:
  CGWSEL `$10` (colour math inside colour window 2 only, with the fixed colour, black) and
  CGADSUB `$61` (add, half). Halving works with the fixed colour; with the sub screen it's skipped
  wherever the sub screen is transparent. BG2's text has no colour math, so it stays at full
  brightness. Every other line keeps `$02`/`$21`.
- **The cost:** one colour-math setting per line, so on the box's lines no gray is added anywhere,
  beside the box too. The encoder fits those rows without gray for every track's box at once (the
  union), so a frame shows the same whichever track plays, box on or off. On the 30 s test clip,
  with text in 87% of frames, 17 rows a frame: 33.08 → 32.71 dB. `-NoBox` keeps the gray there.
- **In the stream:** 4 bytes after each track's bitmap: x0, x1 (screen x, WH2/WH3), t (the line
  whose hblank starts it) and b (its last line), the text's bounds plus `-BoxMargin` (4,2); all zero
  with no text. In the record they follow V2's subtitle half, so the ARM's track swap carries them
  with no firmware change (half B is 1,012 B; header +238), and they land with the text. They
  aren't a DMA run: header +218 says how many bytes the player reads itself from the port after
  V2's runs (4; 0 in older files, which play as before). The record payload is 38,372 B, still 75
  sectors.
- **The player:** reads the 4 bytes after V2's burst, checks them (176 ≤ t, t + 4 ≤ b ≤ 200,
  8 ≤ x0 ≤ x1 ≤ 247; anything else is no box), sets WH2/WH3, and moves channel 6's two band lines
  to t and b (it rewrites three counts in the table). So BG2 shows on the box's lines only, which
  keeps a 1-line cue's band short, and the siphon's lines and reloads are as before: channel 6
  alone, two lines.
- **Switching:** SELECT in `hx_fmv2_play`; `hx_fmv_set_box(on)` under a game (`fmv_game`: Y) or
  before a play (`hx_fmv2_nobox`). With subtitles off there's no box.
- **Checked:** the encoder's `--no-box` output is byte-identical to the committed encoder's, and so
  is the packer's for a file without a box. The packer's self-check refuses a box out of range,
  with no lines, or with text outside its lines (3 broken files tried). `hx422_fmv2l_play` draws
  the box as the cart would (`--no-box` without it). The PPU setup (masks, BG2's window, the half
  inside window 2, no gray on the band, text unhalved) was run on bsnes-plus in a test ROM using
  channel 6's mode-4 write; the player itself needs the cart.

## Stream per video frame

| Data | Bytes |
|---|---|
| 4bpp tiles | 23,040 |
| BG1 map | 1,536 |
| Palettes | 256 |
| Gray tiles | 11,520 |
| Subtitle bitmap | 2,016 |
| Subtitle box | 4 (files with the box) |
| **Total** | **38,368**, 38,372 with the box (~767 KB/s at 20 fps) |

**This is above the 510 KB/s the current FMV streams.** John expects the SD card to handle it.
The 512 KB Bus-2 SRAM ring holds 13 frames at this size.

**No sound effects during FMV:** there's no PSRAM SFX space; a skip-button blip goes through the
APU.

## Work list

1. **Encoder:** extend `tools/hx422_fmv2l_encode.c` (the 2-layer quality probe from 2026-10-19).
   **Done 2026-10-21:**
   - `--height 192` (`-Height 192` in `tools/encode-fmv2l.ps1`); 33.06 dB on Big Buck Bunny against
     33.10 at 200;
   - BG1 palette 0 is never assigned (it already wasn't);
   - **2026-10-25: colour error weighted 3:6:2** (R:G:B, `--weights`; `1,1,1` is the old
     encoder byte for byte). With plain RGB, green tiles joined palettes of teal, blue and gray,
     so grass and bushes came out as colder, darker 8×8 blocks that popped. On 30 s of Big Buck
     Bunny (from 60 s): tiles 3+ luma darker than their neighbours 3.3 → 0.3 a frame, tiles
     jumping 3+ on a still source 20 → 9, for −0.36 dB of plain-RGB PSNR (33.44 → 33.08).
   - **Measured and dropped, 2026-10-25: more gray palettes.** BG3 could take 3 per-tile gray
     palettes (CGRAM 0–11), at the cost of a per-frame BG3 map that VRAM has no room for. On the
     same clip: per-tile 33.41–33.43 dB against 33.44, and the best of 8 gray triples chosen per
     frame only 33.55. The gray layer adds neutral steps, and the 7 main palettes already adapt,
     so neutral levels have nothing to fix. A tinted BG3 palette (green, warm) is the version
     that could help green tiles further, if the weighting isn't enough;
   - subtitles: `-Subs file.srt|.ass` renders the text with ffmpeg's libass at 240×192 and crops
     the 168×24 band at x 36, y 160. At 192 with 2 layers the `.fmv3` always carries the 2,016 B
     slot, blank without `-Subs`. Colours 4–15 are one palette fitted to the whole clip, so they
     never change mid-clip and the bitmap can land in any vblank. ASS karaoke (`\kf`) gives the
     colour wipe. `hx422_fmv2l_play` draws the band in its preview.
2. **Packer:** lay each frame out by phase (V0, V1, V2, siphon) into `.hxv` records.
   **Done 2026-10-21:** `tools/hx422_fmv2l_pack.c` (run by `encode-fmv2l.ps1 -Height 192`).
   - **Record n holds frame n,** in the order it's used while frame n−1 is on screen:
     S0, V1, S1, V2, (S2 empty), V0 with the flip. That's 38,368 B, padded to 75 sectors
     (38,400 B, 750 KB/s).
   - **The siphon passes carry 4,096 B each,** not 4,608 + 3,584. That leaves 512 B a pass for
     the TM-write lines.
   - **The subtitle lands with frame n's record,** one or two refreshes before frame n's flip.
   - **Frames only need their parity,** so the player can skip them in pairs.
   - **The header (version 3, 256 B)** lists all 12 DMA runs (record offset, length, phase, VMADD
     for each parity), the flip and fixed registers, and the scrolls. The static block holds the
     gray map and the BG2 layout.
   - **The packer replays its output through a VRAM model** and refuses to write unless every
     check passes: the frame on screen after every phase, each subtitle, and no siphon or V1/V2
     write to a word the frame on screen reads. Eight deliberately broken layouts all fail it.
   - **Transport: the stream port** (decided 2026-10-21, core rev 0.36, `fpga/hx422_lean/hx_fstream.v`).
     The staging copier's 8,704 B window can't carry the bigger parts, and doubling a whole refresh
     in BRAM would take about 30 M9K. WRAM staging was rejected: it needs a long general DMA during
     display every refresh, which halts the 65816 and overlaps the siphon HDMA.
     - **How it works:** the stream port reads the ring on the second bus in record order into a
       2 KB FIFO (2 M9K). Every SNES read of `$33:6000–$7FFF` returns the next byte.
     - **Vblank:** the vblank DMA reads the port in fixed-address mode.
     - **Siphon:** its six data channels use indirect HDMA with pointers into the port. HDMA reads
       them in channel order, 4 bytes each per line, which is the gray data's own order.
     - **The 65816 never moves video data.**
     - **Flow control:** the SNES grants whole records once the ARM has written them (`GRANT`).
       A skip is a `SEEK`. The port skips each record's sector padding by itself.
     - **Bench:** 11,000 bytes through a 3-slot ring with the real arbiter, a busy mixer and SD
       blocks at twice the real rate. The FIFO never fell below 1,925 bytes while records were
       granted ahead.
     - **Build:** 10,648 LE, 50 of 56 M9K, setup slack +1.24 ns at 96 MHz.
     - **Cart (2026-10-22, `snes/fs1_stream`): FS1 PASS.** Using the player's ring (8 × 38,400 B
       from `$28000`, filled with the self-test's address hash), every byte arrived in VRAM
       correctly in all five tests: a fixed-address DMA of a whole record, a DMA stepping through
       `$6000–$7FFF`, the indirect HDMA siphon (24 B a line for 12 frames, screen on), 16 reads past
       the end returning `$00` as counted underruns, and a seek across the ring wrap. The pop
       counter moved by exactly the bytes read in every test, and the FIFO never fell more than
       2 bytes below full, even at full DMA speed.
3. **Player.** **Done 2026-10-22:** `snes/hxrt/fmv2.asm` (the frame loop, from WRAM, one long
   release), `snes/hxaudio/hx_fmv2.c` (header, PPU, port, soundtrack), `snes/ex_fmv2` (the
   example ROM, plays `fmv2.hxv`). No firmware change: op 16 takes any sector-sized record.
   The ring is 9 records of 38,400 B at `$28000`.
   - **HDMA is off in the window.** All 8 channels belong to the siphon, and the vblank burst
     must cross line 0, where HDMA reloads every enabled channel from its registers: a channel the
     burst was using would read its "table" from the port. So the window (line 208's hblank to
     line 16's) runs with `HDMAEN` 0 and one general DMA per run on channel 0. That also avoids
     DMA/HDMA collisions, which can hang a revision-1 CPU.
   - **The channels are started by hand.** In lines 17–34 the CPU writes each channel's table
     address, line counter and indirect address, then sets `HDMAEN` at line 35. Each channel
     starts with a one-line dummy entry that reads work RAM: real hardware, like bsnes, skips the
     transfer on the line HDMA is switched on (the cart showed the dummy's target tile untouched),
     and the dummy makes either behaviour give the same stream.
   - **The siphon is lines 36–207,** every channel indirect: ch0 `$80` and ch7 `$0F` from runs in
     low WRAM, ch1–6 mode 5 from the port. Channels end on lines 207 (1–2), 206 (3–4) and 205
     (5–6), so a pass is exactly 4,096 B. Channel 6's entries on lines 176 and 200 read TM/TS from
     work RAM; the CPU switches its target from `$2118` to `$212C` and back a full line either side.
     (Since the box: lines t and b, TMW/TSW/CGWSEL/CGADSUB, the mode and target both switched.)
   - **FS2** (`snes/fs2_engine`) runs the loop for 60 records of known data (the self-test's address
     hash) and checks every run of the last two records in VRAM and CGRAM, and the exact pop count.
     **It passes on the cart.**
   - **Cart, 2026-10-22: the clip plays,** picture, gray layer, sound and subtitles, with the
     side columns black. Two 816-tcc traps were behind the first runs' faults: a helper taking a
     register address as a `u16` built the pointer's bank from the value (no scroll reached the
     PPU), and `(u32)&var` sign-extends the address instead of taking the bank (the VRAM clear read
     open bus, which showed in the never-written blank subtitle tile).
4. **Cart checks:**
   - record the bursts' line counts (the end screen's LINES: V1, V2, V0 from line 209; in time up
     to 69) to put a number on the window's margin;
   - confirm the SD stream rate at about 767 KB/s over a long clip (STALLS after the start, UND).
5. **Subtitle font** (2026-10-25, built). libass's scaled outline fonts at ~10 px were hard to
   read at 168×24. John: Latin and Japanese, 3 colours, it just has to be readable.
   - **`tools/hx422_subrender.c`** draws an .srt straight into the band frames the encoder takes,
     with a 12-dot bitmap font, pixel for pixel. It uses white text, a 1-pixel black outline all
     round, and yellow inside `<i>`, `<b>` or `<font>`.
   - **Layout:** at most two centred lines on a 12-row pitch; a single line sits low. A cue keeps
     its own line breaks when they fit, else it's rewrapped: at spaces for Latin, and between any
     two characters for Japanese, with simple kinsoku (no `、。」` or small kana at a line's start).
     A line holds about 33 Latin or 13 Japanese characters; longer cues are cut, and counted in
     the tool's output.
   - **Font:** Shinonome 12 (public domain, /efont/), merged by `tools/hx422_subfont.py` from
     `shnm6x12a` (Latin-1) and `shnmk12p` (JIS X 0208, proportional gothic) into
     `third_party/shinonome/shnm12u.bdf`, indexed by Unicode (7,059 glyphs). Latin is set
     proportionally (each glyph's blank columns trimmed, one column between letters); curly
     quotes and dashes become ASCII.
   - **Pipeline:** `encode-fmv2l.ps1` uses it for every .srt; .ass files, `-SubStyle` or
     `-SubLibass` still go through libass. The encoder now takes the subtitle colours as they are
     when there are 12 or fewer: median cut had merged the few yellow pixels into white.
6. **Subtitle and language tracks** (2026-10-22, `.hxv` header version 4; **they work on
   the cart**). One file carries up to 8 subtitle tracks and up to 8 soundtracks, one per
   language; the game picks both at play time: `hx_fmv2_play(path, sub, audio)`, with
   `HX_FMV2_SUBS_OFF` for no subtitles and anything past the last track meaning the last.
   `hx_fmv2_info(path)` gives the counts and language tags without playing.
   - **Subtitle tracks, ARM side.** A file record is the ring record exactly as before, with track
     0's bitmap in place, then tracks 1–7's bitmaps (2,016 B each), padded to whole sectors. The
     ARM (op 16) DMAs the ring record as always; for track k > 0 it then reads k's 2,016 B and
     writes them over the record's two subtitle halves (V1's 1,008 B and V2's 1,008 B) before
     counting the record written. Unchosen tracks are never read, so SD bandwidth is unchanged.
     The track is read from command block `+20` before every record, so it can change mid-clip
     (it shows once the ring has drained, about 0.45 s). The stream port, the ring and the SNES
     loop don't change. The FPGA could have skipped tracks instead, but only by reading them all
     off the card and keeping them in the ring, spending the two tightest resources.
   - **Subtitles off** needs no data: the loop never switches BG2 on (`hx_fv2_tmon` = `$01`).
   - **All tracks share palette 0's colours 4–15**, fitted over every track, since CGRAM is fixed
     for the clip whichever track plays.
   - **Soundtracks are full mixes,** each one contiguous: the default in the WAV's `data` chunk
     (so the file stays a valid WAV), the rest in chunks `hxa1`–`hxa7`, all the same format and
     length. `hx_music_load_at` takes a track's file offset (from the static block's table): the
     head is loaded from there, and op 17 (SOPENTK) streams from there.
   - **Header version 4:** bytes 224–239 hold the counts, the file record stride (sectors), track
     1's offset in a file record, and the two halves' offsets and lengths. The static block grows
     by 96 B: 8 subtitle tags, 8 audio tags (4 B each) and 8 soundtrack offsets; records start at
     2,560. A one-track file is byte-identical to version 3 apart from those.
   - **Encoding:** `encode-fmv2l.ps1 -Subs en.srt,ja.srt -SubLang eng,jpn -Audio a:1,fr.wav
     -AudioLang eng,jpn,fra`. Each soundtrack is cut like the video and brought to the loudness
     reference on its own. The packer checks every subtitle track through the VRAM model, and
     that each one is exactly track 0's records with the two halves replaced.
7. **One entry each side, both modes** (2026-10-22). `.hxv` is one file type for two FMV modes;
   the header's version says which (2 = the 200 mode, 3/4 = 192hq).
   - **Encoding:** `tools/encode-hxv.ps1 movie.mp4 -Mode 200|192hq`. Both modes take `-Seconds`,
     `-Start`, `-Audio`/`-AudioLang` (language soundtracks) and the loudness reference; subtitles
     are 192hq only (the 200 mode leaves room for sprites instead). The 200 mode gets `-Start` and
     the levelled soundtrack without changing the HX-421 encoder: the clip is cut to a lossless
     240×200, 20 fps intermediate carrying the levelled audio, so that encoder's own scale and
     frame rate are no-ops and its audio is ours.
   - **200 soundtracks:** `hx422_fmvpack.c` writes `hxa1`–`hxa7` like the 192hq packer; the count is
     header byte 116, a 64-byte table (tags, offsets) sits after the maps. Still version 2, inside
     what the player already loads: an older player plays track 0. (Version 5 since rev 0.37,
     below.)
   - **Playing:** `hx_fmv_play(path, sub, audio)` reads the header and plays either mode;
     `hx_fmv_info(path)` gives the mode, track counts and tags. `snes/ex_fmv` plays `fmv.hxv` in
     either mode with the track menu (`ex_fmv2` folded into it).
   - **Live switching, both modes:** while a clip plays, L/R change the subtitle track (192hq) and
     Up/Down the soundtrack. The loop writes the choice to the command block (`+20` the subtitle
     track; `+4..7` a soundtrack's file offset, then `+21` bumped); op 16 checks between records.
     A subtitle change also rewrites the records already in the ring, so it shows in a frame or
     two; a soundtrack change moves lane 0 to the same moment of the other track and rewrites
     what it had buffered from ~93 ms past the mixer on, so it's heard within ~0.1 s.
   - **`snes/fmv_demo`** (works on the cart): a black menu choosing `fmv200.hxv` or `fmv192.hxv`,
     the controls listed below, live switching while they play.
   - **The 200 mode under a game** (built 2026-10-22, not yet run on the cart): `hx_fmv_start(path,
     audio)` returns at once and the game keeps running from PSRAM.
     - **No release.** Op 18 (FMVBG) opens the clip and returns; the ARM's main loop then tops the
       ring up a record a pass (op 16's step, factored out), through its own mailbox at `$2BC0`
       (consumed, stop, subtitle, soundtrack switch, written, state), so the game's other commands
       can't overwrite it. A new game or the menu closes it.
     - **Two IRQs a frame** (`fmv.asm`, the loop's work split): line 212 blanks, bursts, flips,
       then does the vblank handler's work (NMI is off: OAM from `hx_oam`, pads, frame count and
       `hx_wait_vblank`'s release, ticks), the bookkeeping and the next copy; line 12 unblanks and
       arms the next window. The handler runs from WRAM through a `jml` trampoline in bank-0 RAM
       that the core's vector block points to while it plays. The game gets lines 13–212.
     - **The game's rules:** sprites only (tiles at VRAM `$6000–$7FFF`, palettes in CGRAM 128–255,
       uploaded before the start, which leaves them alone); no DMA on channels 0–5 or 7; no long
       `sei`; no releases. `hx_fmv_running`, `hx_fmv_stop`, `hx_fmv_set_audio`.
     - **`snes/fmv_game`:** a menu of both modes; in 200, a ship on the d-pad and a bouncing ball over the clip, X/Y to
       add game work, L/R the soundtrack; then lag frames and the video's counts.
     - The 200 player's VRAM clear had the same `(u32)&zero` bank bug as 192hq's (latent: every
       word it cleared was overwritten); fixed.
     - **192hq under a game too** (same `hx_fmv_start(path, sub, audio)`, the mode from the file):
       the loop split into three IRQs (`fmv2.asm`, `hx_fv2bg_*`): line 208 does the window, the
       unblank at 16, the siphon's priming to line 36, the pads and frame count, and the
       housekeeping; IRQs at lines 174 and 198 poll to lines 176 and 200 and switch channel 6 to
       TM and back for one line. The game gets lines 37–207 less the siphon's HDMA and those
       polls, about 7 ms a frame, and nothing on screen: no sprites,
       no PPU registers, no DMA or HDMA. The firmware's op 18 was already mode-blind. A window held
       off past the frame's end restarts the record after a seek (`hx_fv2_stale`); a late TM
       switch tears that frame (`hx_fv2_tmlate`). `hx_fmv_set_sub` changes the subtitle track.
       The game owns every button: `fmv_game`'s HQ loop puts the soundtrack on L/R, subtitles on
       X, a restart (stop + start, as a branch would) on B.
     - **On the cart (2026-10-22): both modes play under a game, restart and replay work, all 128
       sprites upload in the 200 mode.** What it took:
       - `hx_fmvbg_on` sits in bank-0 low RAM, which crt0's clear misses: it came up $5555 and
         every `hx_fmv_start` was refused. `hx_isr_install` zeroes it.
       - **The IRQ way in is ~300 dots** (vector, `jml` trampoline, saves, dispatch, mostly at WRAM
         speed). Timed writes can't be made from the IRQ itself: each IRQ fires early (H 10 for
         the blank/unblank/window, two lines early for 192hq's TM switches) and the handler waits
         for the hblank, or polls to the dot. At H 280 the 200 mode's unblank landed in line 13
         (the top line flickered); one line early, 192hq's TM poll target had often already gone
         by and it waited a whole frame: 40% of windows lost, and each lost window let HDMA run
         the siphon again from line 0 (the picture mangled, frames blank, skips to catch up).
         `hx_fv2_wins` counts the windows: one a frame.
       - The mailbox clear in a loop (`BG_MBOX(i)`) wrote to a garbage bank (816-tcc), leaving the
         last clip's stop flag set: a second start closed at once. Cleared byte by byte.
       - The example's per-frame OAM rewrite of all 128 entries was most of the game's time, and
         the upload caught it half done: now set once, then only the sprites in use.
     - **192hq's sparse black dots (cart, 2026-10-22; 821f7ad).** Two causes, both fixed:
       - The player added the gray to BG1 only (CGADSUB `$2131 = $01`), but the encoder and the
         preview model BG1 + backdrop: a pixel given black (colour 0, transparent) + a gray showed
         pure black. Now `$21`.
       - The encoder picked black + gray 3, a neutral (24,24,24), for single pixels inside
         green and brown where a tile's palette had nothing dark enough. The black slot is now kept
         for targets no brighter than the top gray (`--black N` to change it): dark dots 874 → 7
         on the 30 s test clip, −0.02 dB. Count them with the preview's `--rgb` output: dark
         pixels among clearly brighter neighbours, outside the subtitle band (its outlines are
         meant to be black).
     - **Clean starts and ends (cart, 2026-10-22; 148cc49).**
       - Both players and `hx_fmv_start` blank the screen at a vblank before anything else. The
         header and soundtrack opens are releases, and the release stub painted the backdrop blue
         while parked, with the game's screen still up: two blue flashes and garbage. The stub's
         parked colour is now off unless `hx_rel_show` is set ([bringup.md](bringup.md)).
       - Every end leaves the screen force-blanked, the blank landing at the picture's bottom.
         Unblanked, the letterbox lines nothing blanks any more showed garbage; blanked mid-picture,
         a 200 stop tore. The 200 stop now ends at the engine's next window, like 192hq's, and the
         blocking 200 loop waits for line 212. A game turns the screen back on with its own.
   - **The 200 mode on the stream port; the staging copier removed (core rev 0.37, 2026-10-22).**
     John asked for fewer M9K. The copier's two 8,704 B windows were 18 of the core's 50 M9K, and
     only the 200 mode used them. Now both modes read the ring through `hx_fstream`:
     - **Header version 5** (`hx422_fmvpack.c`): the three parts back to back in the order the
       burst reads them (tiles, then the map high bytes, then part 2's palette), no copier padding:
       25,056 B a record, 49 sectors with the pad (51 before), 490 KB/s. The self-check replays each
       record as the port hands it out and checks the three windows take exactly the payload.
       Version-2 files no longer play: re-encode them (`encode-hxv.ps1 -Mode 200`).
     - **Both 200 engines** DMA channels 1, 3 and 5 from the port (`$33:6000`, fixed), grant it
       what the ARM has finished each pass, and seek it on a skip; a part goes once its record is
       in. `hx_fmv2_port` sets it up for both modes. Firmware unchanged.
     - **The core:** `hx_stage.v` gone, the PSRAM path back to the stock wiring (SD DMA > MCU >
       SNES), its `hx_sram2` client tied idle. **33 of 56 M9K** (50 before), 10,065 LE (10,648),
       worst slack +0.106 ns. Gone with it: `hx_stage_fetch` / `hx_stage_setup` / `hx_stage_upload`,
       the release stub's copy loop, `engine.asm`, the F1 test ROM, `ex_music`'s copier test, and
       the copier's bench and mutants. The vblank handler's staged upload (PSRAM or WRAM sources)
       stays: the text layer's shadow mode uses it.
     - On the cart: both modes play on rev 0.36 with the new player, then on rev 0.37.
