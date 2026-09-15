# HX-422 mixer

Status: **built and co-simulated, standalone fit.** Not yet integrated into the lean core, and not
on hardware. Lives in `fpga/cores/mixer/`.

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
  If audio only refilled in releases, a lag frame would drain the queues. So the queue filler also
  refills outside releases:
  - It reads PSRAM only on the CPU's non-ROM cycles (`free_strobe`).
  - HX-421's mixer did exactly that on silicon in its 6b tests, without corrupting SNES reads.
  - Audio load is about 11 KB per frame, well under 1% of PSRAM bandwidth.
  - The alternative is queues for 2+ frames, which roughly doubles their block RAM.

## Not yet built

- the queue filler, which needs two features for the API ([api.md](api.md)):
  - **A chain of up to four entries per voice,** played back to back with no software help. Each
    entry is one of:
    - a PSRAM span, played once, or repeated if it's the last entry;
    - the slot's ring for N samples (0 = forever). The ring's read position carries across
      entries.

    That covers a primed head then its ring, and a seamless intro-to-loop handoff: intro head →
    ring → loop head → ring. It lives in about one more M9K (estimate).
  - **An underrun guard:** a per-ring write position, written by the ARM, which the filler never
    reads past.
- the DAC/I2S output stage (the back half of stock `dac.v`, as HX-421's `dac_mix.v`)
- the control path from the 65816
- integration into the lean core
