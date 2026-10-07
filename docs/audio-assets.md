# HX-422 audio assets: formats and loading

Status: **decided, partly built.** The core and the 65816 API exist; the bake tool and the ARM
stream slots do not.

## Who owns what

The ARM holds no memory state. It copies where it is told and nothing else, so the **65816 owns the
PSRAM layout** and manages it with bump arenas ([api.md](api.md), `hx_arena_*`). Asking a file's
length is `hx_open` then `hx_size`; placing it is `hx_read` to an address the game chose. For a
whole file there is a shortcut worth knowing about: `hx_arena_load` offers the file all the room
left in the arena and then trims the pointer to what arrived, which costs **one bus release instead
of three**, because trimming is free when allocation is a pointer bump.

## What the core actually reads

**Raw signed 16-bit mono, two bytes per sample, and nothing else.** A voice reads a contiguous run
of samples at `addr + n*2`. There is no stride, no interleave and no header.

That last point decides the whole format question: **a normal interleaved stereo WAV cannot be
played by two voices pointing into it.** Stereo has to be two separate runs.

## Formats

| Asset | On the card | Why |
|---|---|---|
| SFX, dialogue | raw mono, 22.05 kHz | see rates below |
| Resident music | raw mono: intro run, then body run | the core loops the body itself |
| Streamed music, one channel | raw mono | the ARM fills a ring from it |
| Streamed music, stereo | one file, **block**-interleaved: a block of left, a block of right | the ARM splits each chunk into two rings as it fills them |

WAV is a fine *source* format but not a cart format: the header would have to be skipped and
interleaved stereo would not work at all. So **bake on the PC** — a tool takes WAV in and emits raw
plus an index. That is also the right place to enforce the rules the hardware imposes rather than
leaving them to be discovered on the cart: resample, de-interleave, round ring sizes up to a power
of two, and record rate, length and loop points.

`tools/mkaudio.c` is that tool. It reads a PCM WAV (walking the chunks, rather than assuming data
starts at byte 44 — plenty of encoders put a LIST chunk in front and the naive version bakes
metadata as audio), resamples, and writes mono or block-interleaved stereo. It prints the `hx_music`
numbers including span and stride, so they never have to be worked out by hand.

It will also generate a file from nothing, which is how the T9 test signal is made:

    mkaudio -o t9music.raw -tone 440,660 -secs 30 -r 44100 -b 4096

A different frequency per lane is deliberate. On the cart a mis-split block then sounds wrong rather
than merely odd, and a lane aliased onto the other gives the same pitch in both ears instead of two
— both failures become audible rather than subtle.

The other two T9 signals, for the single-lane bisect and the resident intro-to-loop test:

    mkaudio -o t9mono.raw -tone 440 -secs 30 -r 44100
    mkaudio -o t9loop.raw -tone 441 -split 44100,630 -secs 3 -r 44100

`-split` writes one frequency for the first N samples and another after, so `hx_music_loop`'s
intro-to-body handover can be judged by ear: 441 Hz for a second, then 630 Hz looping every two.
With a single tone a skipped intro sounds exactly like a played one, which is the fault the test
exists to catch, so two frequencies are the whole point.

**441 and 630 are not arbitrary.** Both divide 44,100 — 100 and 70 samples a cycle — and both
halves are whole cycle counts, so the phase restarts at zero at every join and the *file* is
seam-clean. Without that, a click in the asset is indistinguishable from one the core introduced
and the test proves nothing either way. `mkaudio` warns when a length is not a whole number of
cycles, because that click would otherwise get blamed on hardware.

The body is 88,200 samples, deliberately not a power of two: a resident loop wraps by comparison
and may be any length, unlike a streamed ring, which wraps by mask.

These land in `build/sd/hx422/`, which is not in git — regenerate rather than hunt for them.

**Still to decide:** whether the index is one file loaded at boot, or a small header on each asset.
One index is a single read and lets the game look assets up by ID; per-asset headers are easier to
regenerate when one sound changes. Given how much the SD latency work cost, the single index looks
better.

## The stream lanes are budgeted at 44.1 kHz each

Whatever is actually played on them. Guaranteeing the worst case is the point: a game that can rely
on full-rate lanes can put anything on them without first working out whether the bandwidth is
there. The queue depth on channels 0 and 1 — 1024 samples against 512 elsewhere — was sized for
exactly this.

    2 lanes x 44,100 samples/s x 2 bytes = 176.4 KB/s

That is the figure the SD path has to sustain, and it is **lower** than the 265 KB/s quoted earlier
in bring-up, because that came from the older plan where stream A was stereo at 44.1 kHz *and*
stream B stereo at 22.05. With mono per channel the worst case is smaller.

**Four lanes as of 6 Oct, not two** ([t9-rework.md](t9-rework.md)). Two force an either/or: stereo
music takes both, so a scene can have stereo music *or* mono music plus triggered voice acting,
never both. Three was decided to lift that; four is what the fitter charged for anyway, because a
12-bit address allocates 4,096 words whether three lanes or four are declared:

| lane | typical use |
|---|---|
| 0 | music, left (or mono music) |
| 1 | music, right |
| 2 | triggered voice acting, from one concatenated file with a primed head per position |
| 3 | a second voice or effect stream |

The SD figure above is unchanged, because it is the *music* budget and voice acting is not
continuous — a line plays and stops. Two more lanes at full rate alongside stereo music would be
352.8 KB/s, which only matters for the seconds a line is actually streaming, and the ARM SRAM ring
absorbs it. Sustained four-lane streaming is not a case the card has to carry.

**MEASURED ON THE CART, 2026-10-02: the SRAM bounce path tops out at about 90 KB/s.** One lane at
44.1 kHz needs 88.2, so a single lane is marginal and audibly glitches; two need 176.4, so they are
starved by a factor of two. Burst — both rings filling flat out from empty — came in at 87 KB/s,
*below* sustain, which is what proves 90 is a ceiling rather than a workload.

So full-rate stereo streaming does not work on the bounce path as built, and the rework is not
optional. The path is an SD read (bit-banged) followed by an SPI write to PSRAM (polled, with a
ready-wait per byte), and those want different fixes: SDIO or the FPGA SD engine for the read, TX
DMA for the write. The ARM now publishes the split so the choice is made on the measurement.

**The split came back: 62% of the time is in the SPI write** (129 of 208 ticks), with two lanes
bursting at 150 KB/s against the 176.4 needed. So the answer is neither of the two fixes above —
the write is slow because every PSRAM byte costs an arbitration round trip, which TX DMA cannot
help. The fix is to leave PSRAM out of the audio path and stream into block RAM instead, where the
write has no handshake at all and the headroom is 5x the requirement before any new RTL.

Throughput turned out not to be the hard part, though. **Latency is**: with the drain sharing the
game loop, a stalled SD read stops it, and no affordable block RAM survives a worst-case stall. So
the drain moves off the loop onto a DMA burst from `SysTick`, and the buffer sizes against a 10 ms
hardware tick rather than against whatever card the user owns. Scoped in
**[t9-rework.md](t9-rework.md)**, which supersedes this section.

Resident playback is unaffected and verified clean at 44.1 kHz, including the looping body, so
anything small enough to live in PSRAM works today.

There is a cost worth stating plainly. A 44.1 kHz voice takes about 115 µs of refill window, so two
full-rate lanes take ~230 µs of the vblank handler's own ~350 µs. That leaves room for roughly two
22 kHz one-shots, no more. A game wanting many simultaneous effects on top of full-rate music has to
buy a wider window with `hx_audio_us`, and the voice cap is the honest way to hold it to what the
window can carry.

## Rates

The mixer resamples every channel independently — `step = rate / 46,875` in Q16 — so **any source
rate works** and nothing requires 44.1 kHz. What makes channels 0 and 1 the stream lanes is a
deeper queue: 1024 samples against 512 for the rest.

Convert SFX to **22.05 kHz** anyway, for two measured reasons rather than a format rule:

- the 512-sample queue on channels 2-15 is 23 ms of slack at 22.05 kHz but only 11.6 ms at 44.1, so
  one lag frame starves a 44.1 kHz effect;
- refill costs 58 us of window per 22.05 kHz voice and about 115 us at 44.1, and the voice cap is
  calibrated in 22 kHz voices — so a 44.1 kHz effect quietly costs two of them.

The useful corollary is that **rate is a per-voice budget dial in both directions**: an 11 kHz
ambience costs about 29 us, so twice as many of those fit.

## Music is mono per channel

A stereo WAV bakes into two mono runs; two separate WAVs behave identically, and the core cannot
tell the difference. Pan them where you like — hard apart for stereo, together for dual mono, or
treat them as two unrelated streams.

That last case is the point of the decision: it leaves channel 0 for music and channel 1 free for
**dialogue triggered at offsets into one concatenated file**, which is just a one-shot with a base
and a length. A retrigger rewinds the chain, so there is nothing to clean up between lines. All of
channels 0-3 sit inside the underrun guard either way.

## Repeating: two mechanisms, because they are two problems

| | wrap | length | guard | for |
|---|---|---|---|---|
| **ring** | mask | power of two | yes | ARM-filled streams |
| **loop** | compare | any | no | resident bodies |

A ring wraps by mask, which is what keeps the source offset counting *absolute* samples — the
number the underrun guard compares against. That forces a power-of-two length, which is free for a
ring the ARM allocates and absurd for a musical loop body. A resident body has nobody filling it,
needs no guard, and so wraps by comparison at whatever length the composer wrote.

### Intro into loop, solved twice

- **Streamed:** there is no seam. The ARM writes the intro into the ring, reaches its end, seeks to
  the loop point and carries on writing into the same ring. The core only ever sees a ring. Heads
  are not the mechanism here — a head exists to cover the ARM's file-open latency at the *start*.

  Which means the head has to be **sized by that latency**, and it does not shrink when the
  streaming ring moves into block RAM — none of the cold start is the ring's fault. Measured on the
  cart at 11.8 ms, which at 44.1 kHz mono is 521 samples, **1,041 bytes**; or 301 samples, **601
  bytes**, with the file handle held open across a concatenated voice file, which is the realistic
  case and worth doing since the open alone is 42% of the cold start. Heads stay in PSRAM — a
  concatenated voice file with N pre-primed positions needs that N times over, and 32 positions is
  about 20 KB of 16 MB. Full figures in [t9-rework.md](t9-rework.md).
- **Resident:** the core does it. Segment 0 is the intro with MORE, segment 1 is the body with
  LOOP, and `hx_music_loop()` sets both up. Checked sample-exact across both joins, intro into body
  and body back to its own start, on a 37-sample body chosen because it is not a power of two.

Forcing one mechanism to serve both would have meant padding every musical loop to a power of two.

## What is built

| Piece | Does | State |
|---|---|---|
| `hx_voice_play` | one-shot from a resident run: SFX, dialogue at an offset | works |
| `hx_music_loop` | resident intro + any-length looping body | works, seam checked sample-exact |
| `hx_stream_setup` / `hx_stream_guard` | head + ARM-filled ring, 65816 side | works |
| `hx_arena_*` | bump arenas, one-release whole-file load | compiles; **not yet exercised** |
| `$3C60-63` | the filler's position per channel, for the arbiter | works |
| `hx422_stream.c` | the ARM's SD-to-ring arbiter | built, **24 host checks pass** |

**Not built, so streaming does not work end to end yet:**

- the stream command block, by which the 65816 posts a `hx_music` request
  (path, offsets, ring addresses, loop point, span and stride) without needing
  a bus release;
- the arbiter's three platform seams: `offload` onto the SD DMA or the SRAM
  bounce path, `publish_guard` writing `$3C5A` over SPI, and `read_samples`
  reading `$3C60`;
- the firmware patch itself, which needs the arbiter plus one
  `hx422_stream_service()` per pass of the in-game loop.

Resident music, resident loops and one-shots do work today, and so does the
underrun guard once something is filling a ring.

## The index

One file, loaded at boot, rather than a header on each asset. It carries each
asset's offset, length, rate and loop point, so the game can size an arena
allocation and set up a voice without touching the card first, and nothing on
the cart has to parse anything. The alternative -- a header per asset -- costs
a read before every load, and the SD latency work earlier in bring-up is the
argument against that.
