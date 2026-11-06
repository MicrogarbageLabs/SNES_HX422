# The mixer's control engine

**Agreed 2026-11-04 (John: "go microcoded control engine", time is fine). BUILT in core rev
0.53, passed on the cart 2026-11-04 (in rev 0.54). As shipped (`hx_mctl.v`, `mctl.asm`, 462 of
512 words):** a three-stage pipeline (ROM out, register file out, execute; the result written on
execute's last edge), forwarding from execute and the clock after, no copies kept while stalled,
memory addresses straight from execute; shifts on the multiplier, its high word read from the held
product, a 16-bit quotient. The fill precomputes each envelope voice's fields into W23-W31 (`prep`)
so the job is shorter, and each group's job starts as soon as the pass is past its four voices; a
pass waits at a voice whose group's job hasn't finished. Measured: engine 1,171-1,249 LE, the
whole core 11,807 LE at 0.53 (12,503 at 0.52); every voice with envelopes (scene 12) worst pass
1,531 of 2,048 clocks; all 12 scenes bit-exact. The first, two-clock-per-instruction engine fit at
11,604 LE but missed timing by 3.4 ns and its envelope job overran the frame (2,136 clocks).
Rev 0.55: a special-register read (LDS) takes two clocks, its value held a clock, which took
the path from the request queue into forwarding off the critical list (whole core 9,459 LE,
+0.082 ns); the worst pass is unchanged.

The design as agreed, below.
It replaces two blocks of dedicated logic in `fpga/hx422_lean/hx_mix.v` with one small microcoded
processor, keeping every feature and staying bit-exact to `ref/mix_ref.c`, which is the
specification. It frees logic elements for the overworld work.

## Why

Measured 2026-11-04 by synthesising the mixer with one feature cut out at a time (synthesis
estimates; a fit runs about 8% higher):

| Block | Logic elements |
|---|---|
| The whole mixer, effects included | 5,511 |
| The play machine: handles, voice pick, the gain law, overrides, steering | about 2,280 |
| The envelope engine: ADSR, release, pitch sweep | about 1,460 |

Both are control work that runs rarely: a play once per play, the envelopes four voices after
each pass. Neither touches the per-sample path. So they can be programs on one engine instead of
logic of their own, as the effects already are (`hx_fx.v`).

**Expected saving: about 1,200-1,800 LE**, to be measured as it's built. Not all of the play
machine moves: what has to happen at once stays hardware (below).

## What stays hardware, and why

- **The voice pick and `tg_last`.** `HX_SFX_PLAY_V` stores a handle and reads the voice it got
  straight back, about 1.1 us (100 clocks) later, and a game can store two plays about 130 clocks
  apart. So at the write, hardware takes the lowest free voice of 3-15, **reserves** it (a mask
  added to "busy", so the next play takes another), publishes it in `tg_last` and records the
  play's request (the handle and the overrides used once) for the engine. The engine fills the
  voice and keys it on later. Plays are no longer dropped for "busy", only when no voice is free,
  which is what `mix_ref.c` already says.
- **The masks:** `active`, `pend_on`, `pend_off`, `envv`, `venv`, `relq`, the voice-to-handle table
  and its valid bits. The pass and the 65816 use them every clock.
- **The override and steering latches**, and **stop by handle** (its match is immediate).

## The engine

A small processor clocked with the mixer, one instruction a clock when nothing waits:

- **Registers:** 32 x 32 bits in block RAM (two copies, for two reads a clock).
- **ALU:** add, subtract, and, or, xor, compare; flags zero, negative, carry.
- **Shifts and multiplies on the DSP blocks**, not in LUTs: `x << n` is `x * 2^n` and `x >> n` the
  high part of `x * 2^(32 - n)`. The core uses 18 of 112 multiplier elements, so they are free and
  logic elements are not.
- **Branches** on the flags, and a loop counter.
- **Memory:** voice words through the voice RAM's port A (a 65816 write in the same clock goes
  first, and the engine waits), the sound records (read; since rev 0.59 on the second bus, so an
  LDH waits for its word's four bytes, fetched while the mixer leaves the port idle), the
  `2^(i/256)` table (read), and a
  small page of special registers: the masks' bits by voice, the requests, `dropped`.
- **The program** in one block RAM, assembled by a script like `fxasm.py`.

Its jobs, in priority order when more than one is waiting:

1. **Fill a reserved voice** from its request: read the record's 8 words, the gain law
   (`trigger` in `mix_ref.c`), the pitch override's ratio, write W0-W7 and W16-W22, set the
   envelope bits, key it on.
2. **A steer:** W3 and W4 again from the record (`steer`).
3. **The envelopes:** after each pass, the four voices of its group (`env_update`), including the
   16-step divide for the effect's progress. They must be done before the next pass, which has
   about 2,048 clocks minus the pass.

## Timing against the model

`mix_ref.c` has no clocks: a play keys on at the next pass. In hardware the fill takes a few hundred
clocks, so a play written just before a pass starts can key on one pass later than before (21 us).
That's inaudible, and the bench writes plays at frame boundaries, where both land in the same pass.
The envelopes keep their exact point: after the pass's voices, before the next pass.

## Verification

- The existing mixer bench, scenes 1-11 of `tb/run-tb.sh` against `mix_ref.c`, bit-exact.
- A bench of its own for the engine's instructions, and negative controls: wrong programs and broken
  instructions that a scene must catch.
- The fit, with timing closed, before the cart.

## Steps

1. The instruction set and the assembler.
2. The engine's RTL and its own bench.
3. The programs: fill, steer, envelopes.
4. Into `hx_mix.v`: the reservation and requests in hardware, the old play machine and envelope
   states out.
5. The mixer bench bit-exact; mutants; the fit; the cart.
