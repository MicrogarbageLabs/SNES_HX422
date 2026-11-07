# Sprites under the siphon

Do sprites survive the 3D core's H-blank siphon? The siphon is `hs_d6`'s, the cart-proven one:
HDMA only, 24 VRAM bytes a line, force blank → data → unblank inside H-blank. Here it runs on
**every shown line, 16–207 (192 lines)**, the 3D core's layout, with the 16-line letterboxes
above and below force-blanked. The PPU fetches each line's sprite tiles in H-blank too, so
this checks whether that fetch, the sprite evaluation and OAM hold up.

Build: `.\snes\obj_siphon\build-obj-siphon.ps1` → `build\snes\obj_siphon\`

| ROM | siphon | starts in |
|---|---|---|
| `obj_siphon.sfc` | 24 B/line, lines 16–207 (the 3D core's) | FIELD |
| `obj_siphon_limit.sfc` | the same | LIMIT |
| `obj_siphon_half.sfc` | 24 B/line, lines 16–111 only: **the lower half has no siphon** (a control on the same screen) | FIELD |
| `obj_siphon_d3.sfc` | 12 B/line, lines 16–207: a shorter blank in each H-blank | FIELD |
| `obj_bands*.sfc` | 24-line siphon bands alternating with 24 skipped lines (see "The band ROMs") | FIELD |

**Telling the cause apart** (2026-11-07, after the first cart run: "parts of them can show"):
- **The status stays dark grey while boxes break up.** The PPU never counted an overflow, so it's not the per-line limit. Neither layout exceeds it anyway.
- **`_half`: boxes whole below line ~112 and broken above.** The siphon's blank is costing the sprite tile fetch. The PPU fetches each line's sprite slivers in H-blank, the same window the siphon force-blanks, so slivers fetched inside the blank come up empty.
- **`_d3`: more of each box survives than in the full ROM.** That confirms it: the window the blank takes is what's lost.

All are 32 KB LoROM, carttype `$00`: ares, bsnes-plus and the FXPak as an ordinary ROM.

**Cart results (2026-11-07):** the full siphon breaks sprites in every variant (including
`irq_siphon_obj` with an earlier blank). The boxes lose whole **horizontal** rows on some lines,
and some junk sticks at the left edge. The 32×32 boxes (OAM 64–67) hold up best. In `_half`,
sprites below line 112 (no siphon) are **clean**. This matches prior art:
- 93143 on nesdev (t=19896, t=23998): "kills sprites… on the line after each data shot".
- The PPU loads each line's sprite slivers in the H-blank before it, and loads nothing while blanked.
- Nobody has reported a safe dot.

Also relevant:
- Switching force blank off resets the internal OAM address to the $2102/$2103 value (superfamicom.org timing doc; MiSTer issue #69). If the unblank spills past dot 0 (`hs_d6` is about 7 dots over), that reset lands in the next line's sprite scan.
- undisbeliever's INIDISP page: HDMA INIDISP writes on every line corrupt object tiles on 3-chip consoles (not on 1-CHIP).

## The band ROMs: the line-skip test

The 3D core's plan is **no siphon in the H-blank before a line with sprites**. The band ROMs
test it. Each splits the band into 8 bands of 24 lines:

| Lines | Band |
|---|---|
| 16–39, 64–87, 112–135, 160–183 | siphon |
| 40–63, 88–111, 136–159, 184–207 | skipped: no blank, no data, except one INIDISP `$0F` write and one dropped data write at each band's first line |

The H-blank after line L affects line L+1, so each siphon band's damage reaches one line past its
end. The FIELD grid drifts through every line.

| ROM | |
|---|---|
| `obj_bands.sfc` | 24 B/line, plain INIDISP writes |
| `obj_bands_ini2.sfc` | the same, INIDISP by mode 1 to `$21FF,$2100` (byte doubled): undisbeliever's 3-chip fix |
| `obj_bands_d3.sfc` | 12 B/line: the unblank lands well before the line ends, so the OAM-address reset can't hit the next line's scan |
| `obj_bands_hi.sfc`, `obj_bands_ini2_hi.sfc` | the same as `obj_bands` / `_ini2`, with the grid (and LIMIT's row) in **OAM 64–127** and the 32×32 boxes in **0–3** (now drawn in front). Tests whether damage depends on OAM index |

`obj_siphon_noblank.sfc` is `obj_siphon` with the blank channel writing `$0F` instead of `$80`.
The timing is identical, but there's no force blank, so it asks whether the VRAM writes land
without one. In ares (2026-11-07), only line 0's 24 B (in the top letterbox, still blanked)
landed, and the rest of the verify band was solid magenta. ares drops VRAM writes made in
H-blank without force blank.

**Cart results, all 2026-11-07:**
- **`obj_bands`:** the skipped bands are clean, and the siphon bands are mangled.
- **`obj_bands_ini2`, `_hi`, `_ini2_hi`:** the siphon bands are still mangled. Neither the 3-chip INIDISP fix nor moving the sprites to OAM 64-127 helps.
- **`obj_siphon_noblank`:** all sprites show, and the verify band is magenta except line 0's tile at the upper left. H-blank VRAM writes need force blank on real hardware too.

**Conclusion:** no siphon in the H-blank above a line with sprites. The 3D core's sprite-line rule
is in `docs/3d-core.md`.

**Reading them:**
- **Skipped bands clean, siphon bands striped:** the line-skip works. Note whether the first line or two of each skipped band are damaged; that sets how many lines of margin the core skips.
- **`_ini2` siphon bands cleaner than `obj_bands`:** the console is 3-chip, and the core uses mode 1 to `$21FF`.
- **`_d3` siphon bands cleaner:** the reset/spill is part of it, and the core's per-line burst has to end before dot 0.
- **The verify band (top), a core-design question:** each skipped band's first line makes one unblanked 24 B data write. If the PPU drops it but still advances the VRAM address, the stream has **4 magenta gaps** (one per skipped band). If the address doesn't advance, the stream ends early with **3 magenta tiles at its end** instead of a part tile. If neither shows, the writes landed. ares drops such writes (see `obj_siphon_noblank`), so check the ares capture before trusting this case.

## What's on screen

- **FIELD:** 64 16×16 boxes in an 8 × 8 grid. They drift right and down a pixel a frame, so
  every line and every x is covered every 32 frames. There are 8 on each line (16 of the
  PPU's 34 slivers), across all 8 OBJ palettes, plus 4 32×32 boxes sliding across. Lower OAM
  numbers draw in front, so the grid's boxes cover the big ones' corners.
- **LIMIT:** 17 16×16 boxes in one row. That's 34 slivers on its lines, the PPU's exact
  maximum (not over it). The row sweeps up and down the band.
- **Each box** has a 1-pixel frame, both diagonals, and a fill.

| What you see | What failed |
|---|---|
| A missing or doubled line in a frame | a line's sprite fetch |
| Bent diagonals | a shifted fetch |
| A box blinking out | a dropped sprite |

## STATUS: the background behind the stripes

The status is latched. **B** clears it, and **A** toggles FIELD / LIMIT.

| Background | Meaning |
|---|---|
| dark grey | clean |
| **red** | the PPU's range-over flag (`$213E` bit 6, more than 32 sprites on a line) |
| **blue** | the PPU's time-over flag (bit 7, more than 34 slivers on a line) |
| **green** | OAM read back in vblank differs from what the previous vblank wrote |

Mixes can appear, such as magenta for red and blue. Neither layout ever goes over the
limits, so red or blue means the siphon upset the PPU's sprite count, and green means OAM
itself got corrupted.

## The light layer

BG3 is grey columns on the subscreen: no light, then +4, +8 and +12 grey, 64 px each, from
about line 57 down. Colour math adds it to BG2 and OBJ, as the 3D core adds its light layer.

Only OBJ palettes 4–7 take colour math. Their boxes brighten column by column, split exactly
at a column's edge. Their twins in palettes 0–3 have the same fill hues and stay flat. If a
palette 4–7 box doesn't brighten, colour math on OBJ isn't working.

## The verify band (lines ~17–56)

This is `hs_d6`'s check: last frame's siphon output, as solid tiles cycling red to white.
**Magenta** is a byte that never landed. The last tile is always part magenta, because the
stream ends mid-tile.

## Results

- **ares v148 (2026-11-07):** clean in both modes. Frames and diagonals are whole. The light
  splits at column edges and only palettes 4–7 shade. The status stayed dark grey for 25 s,
  and the verify band shows no magenta. ares may not model the fetch's interaction with
  forced blank, so **the cart is the test.**
- **History:** `hdma_siphon.s` has an `OBJ=1` option (two sprite columns). Its build script
  notes that `hs_d5_noobj` worked on the cart where `hs_d5` with sprites did not. Its README
  records `hs_d5` passing with and without sprites on 2026-10-21. This ROM settles it at the
  siphon's full rate with sprites everywhere.
