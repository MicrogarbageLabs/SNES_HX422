# HX-422 build plan

Status: **draft for discussion.** It's bottom-up on purpose: no task leans on something an
earlier task hasn't proven on the cart.

Every task closes the same way before the next one starts:

1. **Its own test passes:** a test ROM on the cart, or a co-sim plus negative controls for RTL
   that can be checked offline.
2. **If it touched RTL, the whole core gets refit.** LE, M9K and timing are compared against the
   budget, so drift shows up at the task that caused it, not at the end.
3. **Cleanup:** anything built as scaffolding is removed or promoted, and the docs and commit
   match what exists.

## Waterfall

```mermaid
flowchart TD
  T0["T0 · Lean core on the cart<br/>memtest PASS"]
  T1["T1 · Command window<br/>65816 ⇄ ARM ping"]
  T2["T2 · Bus release<br/>WRAM spin + sentinel"]
  T3["T3 · File handles<br/>open / read / write / close"]
  T4["T4 · Vector + ISR block<br/>NMI during a release"]
  T5["T5 · Copy engine + staging<br/>NMI DMA from BRAM"]
  T6["T6 · Engine arbiter<br/>safe alongside SD DMA"]
  T7["T7 · DAC output<br/>tone on the cart"]
  T8["T8 · Mixer + queue filler<br/>one-shots from PSRAM"]
  T9["T9 · Streams<br/>music from SD, lag-proof"]
  T10["T10 · FMV mode"]
  T11["T11 · Collider integration"]
  T12["T12 · Metatile fetcher"]
  T13["T13 · Full-core fit and timing"]
  T0 --> T1 --> T2 --> T3
  T2 --> T4 --> T5 --> T6
  T0 --> T7 --> T8
  T3 --> T8
  T6 --> T8 --> T9
  T9 --> T10
  T5 --> T10
  T6 --> T11
  T6 --> T12
  T10 --> T13
  T11 --> T13
  T12 --> T13
```

T0–T3 are almost entirely firmware plus test ROMs, with little or no RTL, so they're quick. They
also prove the command path and the release before any engine depends on them.

## Tasks

| # | Builds | Gate (what proves it) | Needs | Status |
|---|---|---|---|---|
| **T0** | Lean core rev 0.2, HX-422 firmware | `hx422_memtest.sfc` shows MEMTEST PASS on the cart | — | **Built, waiting for the cart** |
| **T1** | A command block in the `$2A00` window (stock snescmd path, no RTL). The firmware polls it in its in-game loop. | Test ROM sends PING with a payload; the ARM echoes it back changed; the ROM checks it | T0 | Not started |
| **T2** | The release protocol: the 65816 parks in a WRAM stub polling a sentinel (two explicit values); interrupts off for now | Test ROM releases the bus, the ARM loads a known file SD → PSRAM, the ROM checksums it after DONE | T1 | Not started |
| **T3** | File handles ([file-api.md](file-api.md)): 2 slots, OPEN / READ / WRITE / CLOSE, path sandbox | Test ROM reads a file, modifies it in PSRAM, writes it to a new file, re-reads and verifies; the file also checks correct on a PC | T2 | Not started |
| **T4** | RTL: the 1 KB vector + ISR block at `$3000-$33FF` and the armed vector intercept | NMI handler in the block counts frames through a release; reset still boots from the ROM's vectors | T2 | Not started |
| **T5** | RTL: the copy engine (PSRAM → BRAM, plus memcpy/memset) and the staging window | During a release, the ISR DMAs a staged image into VRAM and it displays | T4 | Not started |
| **T6** | RTL: engine PSRAM arbiter. Release-gated plus `free_strobe`, and cancel/re-issue when SD DMA takes the bus | Copy engine and SD streaming run together for minutes; checksums stay clean | T5 | Not started |
| **T7** | RTL: DAC output stage (stock `dac.v` back half, as HX-421's `dac_mix`) and a tone source | Tone audible on the cart, with the APU unmuted (HX-421's lesson) | T0 | Not started |
| **T8** | RTL: `hx_mixer_bram` plus queue filler plus a channel-config register window | A one-shot loaded with T3's READ plays on cue from a ROM loop | T3, T6, T7 | **Mixer RTL built and co-simulated** |
| **T9** | Stream slots: ARM stream command (HX-421's `hx421_stream.c`) plus filler on `free_strobe` | Music from SD plays under a ROM game loop; a test that forces lag frames gives no dropouts | T8 | Not started |
| **T10** | FMV mode: quarter sub-frames, ISR DMA, audio on stream A | A 240×208 at 15 fps clip plays on the cart with sound | T5, T9 | Emulator-proven layout (HX-421) |
| **T11** | Collider in the core, table pointer via the job list, contacts window | Test ROM with moving actors shows the right contacts | T6 | **RTL built and co-simulated** |
| **T12** | Metatile fetcher: RTL, golden model, co-sim, then integration | Tile queries around actors match a C model and on the cart | T6 | Not started |
| **T13** | Everything together | Whole-core fit, timing closed at 96 MHz, LE/M9K against the budget | T10–T12 | — |

## What's deliberately not decided yet

- **Exact register and window addresses beyond T1–T4.** Each task fixes its own, and later tasks
  inherit them.
- **The metatile fetcher's query shape** (point or box, results format). It's settled in T12
  against a real game's needs.
- **Integration order within the core** beyond the dependencies above.
