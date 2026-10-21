# HDMA siphon test

Can HDMA alone (no H-IRQ, no CPU) do *force blank → N VRAM bytes → unblank*
inside H-blank on **every** line, on real hardware? This replaces the old
H-IRQ + GP-DMA siphon, which overran H-blank on silicon (see
`microgarbage/docs/emitter-kernel.md`, "Real-hardware finding").

Per siphon line:

| ch | mode | target | bytes |
|---|---|---|---|
| 0 | 0 | `$2100` | `$80` (blank) |
| 1 | 1 | `$2116` | VMADD (`hs_d5a` only) |
| next `DATA_CH` | **5** | `$2118` | L,H,L,H = 4 VRAM bytes each |
| 7 | 0 | `$2100` | `$0F` (unblank) |

Build: `.\snes\hdma_siphon\build-hdma-siphon.ps1` → `build\snes\hdma_siphon\*.sfc`
(32 KB LoROM, carttype `$00`: ares, bsnes-plus, FXPak as a normal ROM).

## Reading the screen

- **Top band (lines 1–40): the result.** It shows last frame's siphon output.
  Correct = solid colour tiles cycling red → white. **Magenta** = a byte that
  never landed. A tile that changes colour part-way down = a shifted or
  doubled byte. **The very last tile is always part magenta:** the stream
  ends mid-tile (`hs_d5`: 3,020 bytes = 94 tiles + 12 bytes), so only
  magenta *before* that tile is a failure.
- **Siphon band (lines 48–197): the timing.** A static diagonal-stripe BG.
  Black notches or noise at the **left edge** of a line = the blank ran past
  H-blank into that line. Black at the **right edge** = blank started early.
- **Sprite columns (x=8 and x=200):** only with `-D OBJ=1`. Gaps or garbage =
  forced blank broke the next line's OBJ fetch. **All ROMs now build with
  `OBJ=0`** (no sprites in range, OBJ off in TM). On the cart (2026-10-21)
  `hs_d5` passed both with and without sprites, and `hs_d6` (24 B/line) also
  passed the verify band.

## The sweep

Estimated cost: HDMA starts at ~master cycle 1104 of 1364. Each line costs
18 cycles, plus 8 per active channel and 8 per byte.

| ROM | VRAM B/line | est. end of line | notes |
|---|---|---|---|
| `hs_d3` | 12 | 1274 | baseline, lots of room |
| `hs_d4` | 16 | 1314 | |
| `hs_d5` | 20 | 1354 | **the target** |
| `hs_d6` | 24 | 1394 | ~7 dots over |
| `hs_d5a` | 20 | 1378 | hvdma.sfc layout (VMADD every line) |
| `hs_d5_l127` | 20 | 1354 | 127 lines: no mid-band table reload |
| `hs_d6_l127` | 24 | 1394 | |

**Line 174 (SIP_FIRST+126) is expected to be the weak line in the 150-line
ROMs.** Repeat entries max out at 127 lines (header `$80|n`; `$80` is *not*
"repeat 128", because the counter decrements as a whole byte). The line that
loads the next header costs an extra 8 cycles per channel: about 306 cycles
for `hs_d5`, which ends ~11 dots into line 175. The last band line pays the
same for the `$00` terminator, so the band's bottom edge (line 198) is
another place to look. Compare against `_l127`.

Knobs (`ca65 -D`): `DATA_CH` 1–6, `VMADD_CH` 0/1, `SIP_FIRST` 1–127,
`SIP_LINES`, `OBJ` 0/1.

## `irq_siphon.sfc`: H-IRQ + one GP-DMA trigger, swept live

No HDMA. Each line, one `sta MDMAEN` ($07) chains three GP-DMA channels:
ch0 writes `$80` to `$2100`, then ch1 writes N bytes to `$2118`, then ch2
writes `$0F` to `$2100`. No CPU runs between the blank and the unblank.
Interrupts stay masked. The H-IRQ is only a flag the code waits on. The
band's first line comes from an H+V IRQ, and the rest from the every-line
H-IRQ.

| button | effect |
|---|---|
| Left / Right | HTIME −/+ 2 |
| L / R | HTIME −/+ 8 |
| Up / Down | bytes per line +/− 2 (2–32) |
| A | trigger mode: **W** (`wai`, then `sta MDMAEN`) or **S** (spin on TIMEUP) |
| Select | image placement: **L** (flush left) or **C** (centred, 8 px border each side) |

The bottom line shows the live settings, e.g. `H264 B20 W L` (decimal).
Defaults: HTIME 264, 20 bytes, `wai`, flush left.

The siphon band shows a 240 px stripe image with **white marker columns** at
its first and last pixel:

- **Right marker missing:** the blank started inside the image, so HTIME is
  too early for this placement.
- **Notches or noise at the left edge:** the unblank ran into the next line
  (HTIME too late, or too many bytes).
- **Verify band:** magenta = a byte never landed. Black = beyond this
  setting's byte count, so it isn't part of the test.

Suggested sweep: start at B20 W L, step HTIME down until the right marker
breaks, then back off. At that HTIME, raise the bytes until the left edge or
the verify band breaks. Repeat in S mode to see what the spin jitter costs,
and in C to see the centred image's tighter right border.
