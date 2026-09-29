# HX-422 spectrum bands

Status: **planned (T17).** Nothing built.

## What it is for

A character in the RPG changes the background music and charges on certain beats of it. That makes
the music an input device, so the game needs to know, every frame, how much energy the track
currently has in a few frequency bands — enough to find a kick, a snare, or a bass note, and to
drive a meter the player can read.

The tap is the **final mix, post-volume and post-pan**, summed to mono. That is deliberate: the
bands then describe what the player actually hears. If the music ducks under a cutscene, or a
stinger pans hard left, the bands follow, and the mechanic stays honest rather than reacting to a
track the player is no longer really hearing.

## Why not an FFT

An FFT computes every bin. This needs about eight, at frequencies a composer picks, and it needs
them cheaply enough to run for ever in the background.

The **Goertzel** algorithm is one resonator per band:

```
s[n] = x[n] + c * s[n-1] - s[n-2]            c = 2 * cos(2*pi*f / fs)
```

and after N samples the energy in that band is

```
mag2 = s1*s1 + s2*s2 - c * s1 * s2
```

Per sample per band that is **one multiply and two adds**. Per band it needs two state words and a
coefficient. There is no sample buffer, no window function, no twiddle table and no bit-reversal —
which matters here because block RAM, not logic, is the resource under pressure.

Two further advantages fall out of it, both of which suit the use better than an FFT would:

- **The centre frequencies are chosen, not imposed.** An FFT gives evenly spaced bins; music does
  not care about even spacing. Goertzel lets each band sit exactly where the composer wants it,
  and the spacing can be logarithmic without wasting a single multiply.
- **The bands are soft.** Each is just a coefficient the game writes, so a track can bring its own
  band layout. The character's mechanic changes the music, so it may well want to change the bands
  with it.

## Cost

The mixer produces one output frame every **2,048 clocks** (46,875 Hz at 96 MHz). Eight bands need
eight multiply-accumulates in that window, sixteen bands need sixteen. So **one multiplier,
time-shared**, covers every band with the window barely touched — not one multiplier per band,
which is the shape an FFT butterfly would have pushed towards.

| | Estimate |
|---|---|
| Multipliers | **1** (82 of 112 are free) |
| M9K | **0** — 16 bands is 16 coefficients + 32 state words, small enough for registers |
| Logic | a few hundred LE: an accumulator, a band counter, and the readout window |

The estimate is a floor, as every estimate in this repo has turned out to be. The refit after the
task replaces it with a measured number.

## Shape

- **Input:** the summed mono mix, taken where `mix_l`/`mix_r` feed `hx_dac`, after volume, pan and
  the headroom shift.
- **Bands:** N of them (8 to start, 16 if it is free), each with a writable coefficient. A host
  tool computes `c` from a frequency; the game just writes it.
- **Measurement length:** programmable, defaulting to **one measurement per frame**. At 46,875 Hz
  that is 781 samples, which also sets the resolution at about 60 Hz per band. Frame alignment is
  the point: the game reads the bands in its vblank handler, so a measurement should land once per
  frame rather than drift against it.
- **Readout:** per-band `mag2`, plus a generation counter so the handler can tell a fresh
  measurement from the one it already read. Squared magnitude, not magnitude — the game compares
  against thresholds, and a square root in the core would buy nothing.
- **Onset detection stays in software.** "This band just jumped above its running average" is a
  few bytes per band per frame on the 65816, and keeping it there means the game can tune the
  feel — attack, decay, hysteresis — without a core rebuild.

## Things that will bite

- **The resonator has gain.** `s[n]` grows by roughly the band's Q, so the input needs scaling and
  the state needs saturation, or a loud bass note wraps and reads as silence. This is the one
  numerical trap in an otherwise simple filter, and the co-sim against the C model has to include
  a deliberately overdriven case.
- **Band levels move with the mixer headroom.** Tapping post-headroom is what makes the bands
  honest, but it also means changing `$3C42` rescales every band. The game should read the bands
  relative to their own running average, which the onset detection wants anyway.
- **Alignment is not beat detection.** One measurement per frame gives 60 measurements a second;
  a 120 bpm track is two beats a second. Plenty — but the measurement window is 16.7 ms, so an
  onset is located to within a frame, not to the sample. If the mechanic needs tighter timing than
  a frame, the answer is a shorter window and several measurements per frame, not a bigger one.

## Gate

1. **Co-sim bit-exact to a C model** across a sweep of tones, including a tone between two bands,
   a silent input, and an overdriven one that exercises the saturation.
2. **On the cart:** a test ROM plays a known track and shows the bands as bars. A tone sweep walks
   the bars across in the right order; a kick-heavy track moves the low band on the beat.
3. Negative controls for the usual suspects: coefficient from the wrong band, state not cleared
   between measurements, magnitude formula missing its cross term, generation counter that never
   advances (which would let a test pass against a core measuring nothing at all).
