# HX-422 math unit (T13)

Status: **multiply built (core rev 0.35, `hx_mul.v`); trig, rotate, magnitude and divide proposed.**

## Multiply, as built (rev 0.35)

| Address | | |
|---|---|---|
| `$3C30-31` | R/W | A, 16 bit |
| `$3C32-33` | R/W | B, 16 bit |
| `$3C34-37` | R | A × B unsigned, 32 bit |
| `$3C38-3B` | R | A × B signed, 32 bit |

- **No start bit, no busy flag.** Both products are recomputed every clock from the operands, two
  clocks (21 ns) after a write. A store and then a load always sees the new product.
- **Shifted views for free:** a 16-bit read at `$3C35` is `(A × B) >> 8` unsigned and at `$3C39`
  signed (8.8 fixed point); `$3C36` and `$3C3A` are the high words.
- **Two 18×18 multipliers** (4 of the 112 9-bit elements), registered in and out. The core went
  from 10,030 to 10,263 LE, mostly the read mux, and timing was unchanged.
- **From C:** `HX_MULU(a, b)`, `HX_MULS(a, b)`, `HX_MUL88(a, b)` and the `HX_MUL_*` registers in
  `hx422.h`. The same one-user rule as below applies: the vblank handler mustn't multiply.
- **Tests:** `tb/hx_mul_tb.v` (edges against each other, 2,000 random pairs, the decode and the
  views; five negative controls in `run-tb.sh`), and the M1 ROM on the cart (bringup.md).

The rest of this page is the original T13 proposal.

Trig and arithmetic in FPGA registers. The 65816 writes operands and reads results with ordinary
stores and loads, at any time. The registers are FPGA fabric, not PSRAM, so they work during game
logic and need no release or job.

## Why

- **The 65816 has no trig**, and the SNES's own multiply and divide are small and unsigned: an 8×8
  multiply and a 16÷8 divide at `$4202–$4206`, with results after 8 and 16 CPU cycles.
- **Top-down games use these all the time:** aiming at the player, turning an angle into a
  velocity, distance checks, and rotating offsets around an actor.
- **In software,** sine tables cost ROM and atan2 and square roots are slow.

## Functions

| Function | In | Out |
|---|---|---|
| sin, cos | angle (u16; 65536 = one full turn) | s16, Q1.14 (16384 = 1.0) |
| rotate | x, y (s16), angle | x′, y′ (s16) |
| atan2 | y, x (s16) | angle (u16) |
| magnitude | x, y (s16) | u16, √(x² + y²) |
| multiply | a, b (s16 or u16) | 32-bit product |
| divide | 32-bit dividend, 16-bit divisor | 16-bit quotient and remainder, plus a divide-by-zero flag |

- **One CORDIC engine covers the first four.** Rotation mode gives sin, cos and rotate. Vectoring
  mode gives atan2 and magnitude at the same time. It takes one step per result bit, about 16
  cycles at 96 MHz, and needs no table beyond 16 arctangent constants.
- **Rotate and magnitude** need CORDIC's fixed gain removed. That's one multiply by a constant,
  sharing the multiplier.
- **Multiply** uses one 18×18 hardware multiplier (two of the chip's 9-bit multipliers).
- **Divide** is iterative, about 16–32 cycles.

## No busy flag

After the 65816 writes an operand, its next read can't happen for about 1 µs. The next
instruction's opcode and address bytes come first: at least 4 CPU cycles at 3.58 MHz. That's about
100 cycles at 96 MHz, and every function finishes well inside it. So the interface is just write,
then read. A status bit exists anyway, for debugging.

**One user at a time.** An interrupt that uses the math unit between a write and its read would
change the result. So the vblank callback shouldn't use it, or has to save and restore the
operands.

## From C

The registers sit in the I/O banks, and `816-opt` compiles a store to a constant address into
`sta.l` (verified). So the C API is macros: a sine is one store and one load, with no call
overhead.

```c
#define HX_SIN(a)       (HX_MATH_ANGLE = (a), HX_MATH_SIN)
#define HX_ATAN2(y, x)  (HX_MATH_X = (x), HX_MATH_Y = (y), HX_MATH_ATAN)  /* writing Y starts it */

s16 dx = HX_SIN(player_angle);
```

Asm uses the same registers directly. The register map is fixed at T13.

## Budget (estimate)

About **700–1,100 LE**, 2 of the 112 9-bit multipliers, and no M9K. My collider estimate came in
at about half the real figure, so treat this as a floor. The fit at T13 gives the real number.

## Gate (T13)

- **Offline:**
  - a C golden model of every function, which fixes the exact rounding;
  - a bit-exact co-sim across sweeps: all 65,536 angles for sin and cos, and a grid plus edge
    cases for the rest (zero, −32,768, divide by zero);
  - negative controls;
  - a standalone fit at 96 MHz.
- **On the cart:** a test ROM computes a table through the registers and compares it with the
  golden model's table stored in the ROM.
