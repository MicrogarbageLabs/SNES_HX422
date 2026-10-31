# HX-422 mode 7 math unit (DSP-1 style)

**Not in the released core.** Rev 0.50 with the unit fits (14,887 LE, 97%, +0.135 ns), but on the cart
T3's text came out mangled, then with rows missing, and T3 was fine on the same firmware with the
core built without it (2026-10-31). The cause isn't known.

Status: **RTL built and in the lean core** (rev 0.48, `fpga/cores/m7/`, 2026-10-24): bit-exact
against the golden model (`fpga/cores/m7/ref/`) on 827 co-sim cases; the whole core fits at 14,622
LE (95%) with +0.137 ns slack. Not yet run on the cart. Where this doc and `m7_ref.h` differ in
detail, the header is the definition.

John (2026-10-24): drop the metatile fetcher (an RPG can do it in software, and it would cost SRAM
and make dynamic levels harder) and the sprite scaler/rotator, and build DSP-1 style math instead:
mode 7 tables from a simple camera, pointing the camera at a point, rotation, and projecting x, y, z
to the screen. Echo and reverb are wanted after it if they fit.

## What it does

| Command | In | Out |
|---|---|---|
| TABLE | the camera | the per-line M7A-M7D for HDMA, the frame's M7X/M7Y/M7HOFS/M7VOFS, the first floor line |
| POINT_AT | a target x, y, z | the camera's yaw and pitch, so the target is at the screen centre |
| PROJECT | up to 128 points x, y, z | screen x, y, a scale (pixels per texel), in-front and on-screen flags |
| PICK | a screen pixel | the floor point under it |
| SINCOS | an angle | sine, cosine |
| ATAN2 | y, x | the angle, the length |
| ROTATE | x, y, an angle | x, y turned by it |

The camera is a position (x, y, z), a yaw (0 faces up the map, clockwise from above), a pitch (> 0
looks down), a focal length in pixels (256 gives a 53° view across the 256-pixel line), the
screen's centre line and a far clip. Positions are texels with 4 fraction bits (s12.4: a 1024 ×
1024 map is ±2048 texels), angles 65536 to a turn. The floor is z = 0.

## The line table

For each screen line the unit finds where the camera's rays for that line meet the floor: how many
texels a pixel covers (s) and how far ahead the line is (F). Then the line's M7A = s·cos(yaw) and
M7C = s·sin(yaw) step along it pixel by pixel, and M7B, M7D place the line's start. A line whose
rays miss the floor, are past the far clip, or would need more than 128 texels a pixel is sky:
all four zero, and FLOOR_LINE says where the floor starts, for a window or a BG-mode split.

The PPU adds M7B × (its line counter + M7VOFS − M7Y) to the origin. The unit fixes M7VOFS − M7Y at
−256 for the whole frame, so each line's M7B and M7D carry that line's offset divided by its
distance from line 256; M7X, M7Y are the camera's whole texels and its fraction rides in M7B, M7D.
The game writes M7X, M7Y, M7HOFS, M7VOFS once a frame (the unit hands them over) and HDMAs the
four matrix registers.

**HDMA:** four tables, one per register, at +0, +512, +1024, +1536 in a 2 KB double-buffered
window, each in mode 2 (one register written twice a line): $F0, 112 × {lo, hi}, $F0, 112 × {lo,
hi}, $00. Four HDMA channels, pointed once; a LATCH at vblank swaps buffers as the actor engine's
OAM does.

## Precision (the model's self-test)

The test re-derives the geometry in floating point and runs the PPU's own mode 7 formula (bsnes's:
the 10-bit clip and the quarter-texel truncation of the origin terms) on the unit's registers:

- sine and cosine within 1/16384 at every angle; ATAN2 within 0.8/65536 of a turn. The CORDIC runs
  18 steps with the angle carried to 2^20 a turn; ATAN2 first shifts its inputs up to full width
  (without that, short vectors came out wrong: |1, 1| was 3).
- the floor: everything beyond the registers' own precision lands within **0.9 pixels** on screen
  over 3,000 random cameras (484,147 floor lines). The floor math uses sine and cosine to 2^16
  (18 bits, a DSP block's width); at 2^14 a grazing row was 42 pixels off.
- the registers' own precision is the PPU's: M7A to 1/256 over 128 pixels is ¼ texel at the screen
  edge, and M7B, M7D to 1/256 times up to 255 lines is ½ texel at the top. That is invisible while
  a texel is a few pixels, but **a camera within a couple of texels of the floor, where one texel
  covers tens of pixels, shows it** (the test found 0.86 texels = 60 pixels with a texel 70 pixels
  wide). Keep the camera high enough that the nearest texels stay under ~8 pixels.
- PICK skips the 8.8 registers, so it's the more exact of the two (within 1/16 texel); PROJECT of a
  picked point comes back to its pixel.

**VERIFY ON HARDWARE:** which PPU line count goes with screen line 0 (`M7_YB`, 1 as in bsnes), and
the HDMA first-line timing.

## The RTL: a microcoded engine

The first RTL, a state machine with an adder, a register and a divider of its own for each step,
was bit-exact but cost **4,477 LE** and missed timing by 4 ns: every formula had its own wide
adders. The built unit is a small microcoded machine instead (`hx_m7.v`, microcode `m7.asm`
assembled by `m7asm.py`):

- one 44-bit accumulator and one adder, used for everything: adds, the shifts (a bit a clock),
  CLAMP, and division (`DIVS`, a restoring step a clock through the same adder);
- a 32 × 18 multiplier as two DSP partials (6 multiplier elements);
- a 128 × 32 register file in two M9K copies (the SNES's registers, the working values, the
  constants: K, the CORDIC table);
- CORDIC, the floor rows, projection and the rest as microcode routines (475 of 512 words).

An instruction takes four clocks (A fetch and address, B0 operands kept, B run, C write back), so the
adder starts from registers: **1,216 LE** standalone, +1.04 ns slack. Where a product would pass
2^43 the microcode splits it with floor((a·2^k + b)/2^(k+m)) = floor((a + floor(b/2^k))/2^m), which
keeps every result exact (F = s·fcv, and the CORDIC gain in ATAN2's length).

The register file takes no byte enables (Quartus built the byte-enabled one from 4,096 flip-flops),
so the SNES's byte writes keep a low byte and write it with the high one: **write 16-bit registers
low byte first** (a 16-bit store does); a low byte alone clears the high byte.

Speed (the co-sim, at 96 MHz): a TABLE is up to 142,465 clocks (1.5 ms; 1.0 ms on average, sky
lines are quick), PROJECT about 570 clocks a point (0.75 ms for 128), PICK 3,500, ATAN2 3,200,
SINCOS and ROTATE 1,600. Both run while the 65816 does other
work: write the camera, command, and collect at the next vblank.

Negative controls: `tb/run-negative.sh`, 30 deliberately broken copies of the RTL and the microcode, all caught (one, ATAN2's length without its split, only after 400 more ATAN2 cases: it moves the result in a few percent of cases).

## Registers and windows (`hx_m7_if.v`, rev 0.48)

| Address | | |
|---|---|---|
| `$3CC0` | W | command: bit 0 POINT_AT, 1 TABLE, 2 PROJECT, 3 PICK, 4 SINCOS, 5 ATAN2, 6 ROTATE (run in that order), 7 LATCH |
| | R | status: bit 0 busy, bit 1 a newer table than the one latched |
| `$3CC1` | | PROJECT's point count (0 = 128) |
| `$3CC2-$3CCF` | | camera: x, y, z (s12.4), yaw, pitch, focal (1-1023), centre line |
| `$3CD0` | | far clip (texels) |
| `$3CD2-$3CD7` | | in0-in2 (target; angle; y, x; x, y, angle; PICK's pixel) |
| `$3CD8-$3CDB`, `$3CDE` | R | out0, out1, out flags |
| `$34:6000-$67FF` | R | the latched table image: HDMA tables at +$000, +$200, +$400, +$600; the frame's registers at +$7F4 |
| `$34:6800-$6FFF` | R/W | the point table, 16 bytes a point: x, y, z in; sx, sy, scale, flags at +8 |

The runtime's names are `HX_M7_*` in `hx422.h`.

## Next: echo and reverb (if they fit)

An SNES-style echo is a delay line in the second-bus SRAM (the DSP's is up to 240 ms at 32 kHz;
at 46.875 kHz, 100 ms stereo 16-bit is 18.75 KB) with feedback and an 8-tap FIR on the output,
mixed back at its own volume. The cost is a second-bus port (one read and one write per output
frame, ~94 KB/s, beside the streams' rate) and the mixer's time for the taps on its shared
multiplier. Reverb is the same delay line with several taps and a low-pass in the feedback.
Sized once the mode 7 unit's real LE count is known.
