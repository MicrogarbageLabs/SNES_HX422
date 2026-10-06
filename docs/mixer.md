# HX-422 mixer

Asset formats, rates and the loading strategy are in [audio-assets.md](audio-assets.md).

Status: **PASSED on the cart at T8, 2026-09-26** (rev 0.12): fourteen sustained voices with zero
underruns and clean audio, given a 1 ms refill window; six on the vblank handler's own ~350 µs.
A fill costs about 15 clocks, so a voice costs its rate over 60 times that — 58 µs of window at
22,050 Hz, ~115 µs for a 44.1 kHz lane, ~1.05 ms for the planned sixteen. The mixer itself lives in `fpga/cores/mixer/`; the queues, the queue
filler and the control path are `fpga/hx422_lean/hx_audio.v`.

It's HX-421's verified 8-channel mixer (`hx_mixer_seq`) with the per-channel context moved from
registers into block RAM. The channel count becomes a parameter: 16 by default. The datapath
(`hx_produce`: interpolation, volume, pan; 3-stage finalize), the render/prime semantics and the
latency-tolerant read port are unchanged.

## Where the context lives

| Store | Contents | Written by | Read by |
|---|---|---|---|
| Config RAM | `{ch, field}` → 32-bit word: step lo/hi, volume, pan L/R, loop length | control path (`cfg_*`) | sequencer |
| Flag registers | cubic / active / muted / loop, one bit each per channel, **reset to 0** | control path | sequencer |
| State RAM | `{ch, idx}` → phase, source position, taps {1,0}, taps {3,2} | sequencer | sequencer |
| Pos RAM | source position per channel | sequencer, on store | queue filler (`pos_sel` → `pos_out`, one cycle later) |

- **Flags stay in registers** so every channel powers up inactive without a RAM-clearing sweep.
  Write a channel's parameters before activating it.
- **Loading streams 8 words** from the two RAMs into flat working registers, and storing writes 4
  back. That's HX-421's load-context structure, so RAM output only ever feeds a register. It adds
  about 12 cycles per channel.

## Verification

`fpga/cores/mixer/tb/`:

| Script | What it does | Result |
|---|---|---|
| `run-cosim.sh` | **8 channels:** HX-421's own `gen_mix_vectors.c` scene, unchanged, which proves the block-RAM engine matches the HX-421 engine it replaces. **16 channels:** a new scene laid out like the HX-422 audio plan, plus looping, muted, inactive, linear, 8/11/32/48 kHz and step-2.0 voices. Both at read latency 1, 7 and 12. | **Bit-exact to `mixer_render`** everywhere |
| `run-negative.sh` | 7 deliberately broken RTL variants: tap word order on load and store, config latch skew, flags from the wrong channel, wrong pos value, dropped volume writes, mute ignored | **All caught** |

The golden model is HX-421's `engine/audio/audio_mixer.c`, copied unchanged into `ref/`.

## Measured

Standalone fit on the EP4CE15 (`synth/run-synth.ps1`, virtual pins, 96 MHz):

| | HX-421 mixer, 8 ch | **HX-422 mixer, 16 ch** |
|---|---:|---:|
| Logic elements | 3,170 (combined fit) / 4,197 (standalone) | **2,300** |
| Registers | ~2,900 | **1,223** |
| M9K | ~2 | **3** |
| 9-bit multipliers | 24 | **22** |
| Timing at 96 MHz | closed | **closed, +0.112 ns** (thin; watch it in the integrated build) |

Integrated with the 16 KB staging, the job walker and the voice cap: **7,083 LE (46%), 62% of
memory bits, 30 multipliers, +0.132 ns**. Getting there needed two fixes the benches could not
have found, both in [bringup.md](bringup.md): a scratch RAM that fell out of block RAM and stopped
the design fitting, and a voice count written as a serial adder chain.

Integrated at T8, core rev 0.12: **6,789 LE (44%), 35 of 56 M9K, 26 multipliers, +0.154 ns**. The
audio block is 4,548 of those LE, of which the mixer is 2,026 and the queues, filler and control
path are the rest. That is about 1,400 LE more than the estimate, mostly per-channel state the
synthesiser kept in registers with sixteen-way muxes rather than folding into block RAM. It leaves
the full-core projection intact but thinner than it was, and it is the first place to look if
T16's fit is tight.
| Worst cycles per output sample | ~185 of 2,177 | **648 of 2,177** (latency 12) |

Twice the channels, about 1,200 fewer LEs. Two details:

- **Shift registers:** with Quartus's automatic shift-register recognition on, `hx_produce`'s
  pipeline delay lines each take an M9K. That gives 2,003 LE but 6 M9K. With it off, as in
  `synth/hx_mixer_synth.qsf`, you get 2,300 LE and 3 M9K. M9K is the scarcer resource, so it's off.
  The integrated core needs the same setting, ideally scoped to `hx_produce`.
- **The timing fix:** the store-word counter was being reset inside the branch that depends on the
  step/phase addition chain. It's a 2-bit counter that wraps to 0 after every 4-word store, so the
  resets were removed.

## Channel plan (16 channels)

| Channels | Default use | Rate |
|---|---|---|
| 0–1 | stream A, stereo: music, or the FMV's audio in a cutscene | 44.1 kHz |
| 2–3 | stream B, stereo | 22.05 kHz |
| 4–15 | **12 one-shot voices**, mono | 22.05 kHz |

Roles are runtime data. Playing streams mono frees voices: up to 14 one-shots with both streams
mono. Only channels 0–1 have queues sized for 44.1 kHz.

## Queues

- **Sizing:** about 1.4 frames per channel. That's 2 KB per 44.1 kHz lane and 1 KB per 22 kHz
  channel, one or two M9K each: **18 M9K** for 16 channels.
- **Lag frames:** a release happens once per frame, but a game that lags skips a frame's release.
  If audio only refilled in releases, a lag frame would drain the queues.

  The original plan here was HX-421's: refill on the CPU's non-ROM cycles (`free_strobe`), which
  HX-421 proved on silicon. **T6 ruled that out.** On this core an engine access while the 65816
  executes from PSRAM kills the CPU, on every slot rule tried, `free_strobe` included
  ([bringup.md](bringup.md)). The difference is most likely that stock's ROM state machine imposes
  a settling delay after any address the SNES did not ask for, and the lean core's direct path has
  none — worth a scope one day, but not worth another blind attempt.

  So the refill windows are the ones where the 65816 is provably off PSRAM, and it says so itself
  through the **yield** bit at `$3C02`:
  - the release, set by the stub once it is parked in WRAM, beside the BUSY it already posts;
  - **the vblank handler**, which runs from the ISR block in fabric and DMAs from the staging
    window in fabric, so PSRAM is free for as long as it runs. This is the one that covers a lag
    frame: the handler runs on every vblank whether the game released or not.

  Both clear the bit before the next instruction that reads PSRAM. It is a promise software makes,
  not something the core can check — a PSRAM read taken while it is set gets an engine's access
  instead — so it is set in exactly two places and both are in the runtime, not in game code.

## Built at T8

- **The queues and the queue filler** (`hx_audio.v`). The filler visits the channels round-robin
  and fetches up to 32 samples for one before moving on; bursting is what makes a refill window
  affordable, since the per-visit overhead is then paid once per 32 samples rather than once per
  sample. It shares the PSRAM port with the copy engine through `hx_psram_arb`, one access at a
  time, and inherits the abort-and-retry the SD DMA needs.
- **A deferred voice start.** The mixer primes a channel by fetching its first taps at once, and
  at a start the queue is still empty, so a voice would open on silence and two counted underruns.
  A start therefore sets the filler going, and the mixer is told to play once that channel has four
  samples queued — about a microsecond later, always inside the same frame. That needed one
  addition to the mixer: flag bit 4 primes a single channel, where `start` primes every active one
  and would rewind the music to start a footstep.
- **Catch-up after a starve.** If the mixer outruns the filler, the filler skips forward to where
  the mixer is rather than trying to deliver samples whose moment has passed. Without it the
  queued count (unsigned) reads as enormous and the channel never recovers — found by simulation,
  not by ear.
- **The mixer's frame rate: 46.875 kHz**, the DAC's rate divided by four, with the DAC stage
  interpolating the four frames in between. Sixteen channels take about 500 cycles of the 2,048 in
  a frame; at the DAC's own 187.5 kHz there would have been 512, and it would not have fitted.
  Straight-line interpolation at 4× from a rate that high costs no multiplier (the quarter steps
  are shifts) and does the job stock needs a CIC for, because stock is upsampling from 44.1 kHz.

- **A voice cap**, PASSED on the cart 2026-09-29 (`$3C57`, 1–16, 0 or over 16 meaning all sixteen; `hx_mix_max_voices()`). The
  filler is one shared machine, so asking for more voices than the refill window carries does not
  spoil the extra voice — it spoils every voice at once, the whole mix breaking up together. The
  cap turns that into a start that simply does not happen: the voices that fit stay clean, and the
  refused starts are counted at `$3C5C` (`hx_mix_drops()`) so the number can be tuned against a
  real frame rather than guessed. A retrigger of a channel that is already sounding is not a new
  voice and is never refused, or looping and restarted sounds would die at the cap.

  The number falls straight out of the measured cost: 58 µs of window per 22,050 Hz voice, so the
  handler's own ~350 µs affords six and a 1 ms window affords fourteen. `hx_mix_autocap(us)` does
  that division and sets the cap, which lets a game take the number from `hx_yield_us` at runtime
  instead of hard-coding one per scene.

## T9: segment chains, rings and the underrun guard

Design, not yet built. The three pieces are one change, because they all live in the filler's
inner loop.

### A voice becomes a chain of up to four segments

A streamed voice plays a **head** from PSRAM the game loaded itself, then moves to a **ring** the
ARM keeps filling, and at a loop point it may move to a second head and ring. That is four
segments, which is where the number comes from. Each segment is a source address, a length, and a
flag saying whether it is linear (play once, then move on) or a ring (wrap, and never end).

Storage is `{ch, seg}` → 24-bit source + 24-bit length + flags: 64 entries, about one more M9K,
which is what was budgeted.

### The counter that has to split in two

Today `f_pos` means two things at once, and they only agree because a voice is a single span:

- **how many samples are queued**, which is what the mixer's drain position is compared against for
  hunger, for catch-up and for release;
- **how far into the source** the next fetch is, which is what forms the PSRAM address.

A chain separates them. At a segment boundary the source offset goes back to zero while the queue
position must carry straight on, because the mixer is still draining samples queued from the
previous segment and knows nothing about the seam. Keeping one counter would mean the drain
comparison reads a position that just jumped backwards — the queued count underflows, the channel
reads as over-full, and the filler stops. That is exactly the failure the reused-channel bug
produced in T8, arrived at from the other direction, so it is worth naming before it is built:

| Counter | Meaning | At a segment boundary | Compared against |
|---|---|---|---|
| `f_pos` | samples queued since the voice started | **keeps counting** | `f_drain`, for hunger, catch-up and release |
| `f_off` | sample offset inside the current segment | **resets to 0** (or wraps, for a ring) | `f_cur_len`, to decide the seam |

The PSRAM address becomes `f_cur_src + f_off*2`. Nothing that touches `f_drain` may use `f_off`,
and nothing that forms an address may use `f_pos`. Every existing use of `f_pos` has to be sorted
into one column or the other, and that sorting is the whole of the risk in this task.

"Finished" also changes: a voice ends when the **last** segment is exhausted and the drain has
caught up, not when any segment is. A ring segment is never exhausted, so a streamed voice ends
only when the game stops it.

### A ring's size is a power of two

The wrap is then a mask rather than a comparison, and that is not merely cheaper. It lets the
source offset keep counting **absolute** samples read from the ring, instead of being rewound to
zero every lap. The guard below compares against how many samples the ARM has written, which is
also a number that only goes up; rewinding the offset each lap threw away the one quantity the
comparison needs. The constraint costs the ARM nothing — it allocates the rings — and it removes
the per-lap rewrite of the segment base, which was a per-sample write to a register array.

### The underrun guard

The ARM publishes each ring's write position into an FPGA register over SPI. The filler never
fetches past it. Without the guard a stalled ARM does not go quiet — it plays whatever the ring
held last, which is the previous few seconds of the same track, and the failure sounds like a
stutter rather than a fault. With it the voice plays silence, which is both honest and diagnosable,
and the existing underrun counter says so.

The guard has to be a *distance* test, not a `<` test: both positions wrap, so the filler compares
`write_pos - f_off` as an unsigned difference against the ring size. A plain comparison breaks the
moment the writer wraps and the reader has not.

### Rates above the frame rate

The step's integer register exists and the control path always writes 0 to it. A voice pitched up
an octave needs the filler to fetch more than one sample per mixer frame, which the burst already
does; what is missing is only the control path honouring the integer part.

### What proves it

Simulation first, as T8 did, because the cart cannot show which of the two counters is wrong:

- two linear segments play back to back with no gap and no repeated sample at the seam, checked
  sample-exact against the expected ramp;
- a head into a ring, where the ring's contents change under the filler, so a test that read the
  head twice would fail;
- a ring that wraps while the guard is close behind it, including the case where the write position
  wraps and the read position has not;
- a stalled writer gives silence and counts underruns, rather than replaying the ring;
- negative controls for each: a seam that resets the queue position, a guard that compares instead
  of subtracting, a chain that stops at the first segment, a ring that plays past the guard.

## A lag frame starves audio unless `hx_audio_us` is set

Found on the cart, 6 Oct, as a periodic stutter in the T9 ROM.

The refill window's length **is the ISR's own duration**. It opens at `isr.asm:107` and closes at
`375`, and on a normal frame what fills that gap is the 544-byte OAM DMA on channel 7 plus the
auto-joypad wait. That is where a measured 355 us comes from -- it is a side effect of the
handler's other work, not a budget anyone chose.

On a **lag frame** -- one where the game was not parked in `hx_wait_vblank` when NMI fired -- the
branch at `isr.asm:172` jumps past both (lines 176-288). The window collapses to bare bookkeeping,
below the ~116 us a single 44.1 kHz voice needs, and the queue drains.

`hx_audio_us` is the floor, and it defaults to 0, meaning "take whatever the handler's own work
gives". **Any game that lags a frame starves its audio until this is set**, which is exactly what
the window exists to prevent -- `isr.asm:97` calls it "the window that keeps audio alive on a frame
the game lagged through and never released on", and the hold is what makes that true.

Set it to cover the voices in use: roughly 54 us per 22.05 kHz voice, double at 44.1 kHz. A value
below the natural window costs nothing on a normal frame and only bites when the frame was already
late.

### Why it took three cart runs to find

Both instruments were biased away from it, which is worth remembering next time:

- **WINMIN** sampled `hx_yield_us` from the main loop. On a lag frame the main loop is by
  definition *not* waiting, so it systematically missed exactly the frames that were short. It read
  355 us while the fault was happening.
- **YDUTY** averaged the window over 32 frames. A minority of collapsed frames barely moves an
  average, so it read a healthy 21 throughout.

`hx_lag_frames` already existed and counts precisely the frames at fault. Reading it first would
have found this immediately; it is now on the T9 readout as `LAGF`.

### What the window costs per voice, and when it runs out

A fill is 15.2 clocks at 96 MHz, so a voice costs its sample rate times that:

| voices | samples a frame | window needed |
|---|---|---|
| one at 22.05 kHz | 367 | 58 us |
| one at 44.1 kHz | 734 | 116 us |
| two at 44.1 kHz | 1,468 | 232 us |
| **three at 44.1 kHz** | **2,202** | **349 us** |

Against a natural window of ~310-355 us, two full-rate voices fit and **three do not** -- resident
music plus two streamed lanes starves regardless of which channels they use. Raising `hx_audio_us`
buys headroom at the cost of frame time, and lowering a rate to 22.05 kHz halves that voice's
share.

The T9 rework removes the question for streams rather than budgeting around it: a lane served from
block RAM needs no yield window at all, so the handler's window only ever has to carry resident
voices and one-shots.
