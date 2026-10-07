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
  T1["T1 · Command window<br/>65816 ⇄ ARM ping, clock"]
  T2["T2 · Bus release<br/>WRAM spin + sentinel"]
  T3["T3 · File handles<br/>open / read / write / close"]
  T4["T4 · Vector + ISR block<br/>vblank handler, tick counter"]
  T5["T5 · Copy engine + staging<br/>NMI DMA from BRAM"]
  T6["T6 · Engine arbiter<br/>safe alongside SD DMA"]
  T7["T7 · DAC output<br/>tone on the cart"]
  T8["T8 · Mixer + queue filler<br/>one-shots from PSRAM"]
  T9["T9 · Streams<br/>music from SD, lag-proof"]
  T10["T10 · FMV mode"]
  T11["T11 · Collider integration"]
  T12["T12 · Metatile fetcher"]
  T13["T13 · Math unit<br/>trig, multiply, divide"]
  T14["T14 · Actor sorter<br/>depth order + flicker"]
  T15["T15 · Image scaler (optional)<br/>scale + rotate to tiles"]
  T16["T16 · Full-core fit and timing"]
  T17["T17 · Spectrum bands<br/>beat-driven mechanic"]
  T0 --> T1 --> T2 --> T3
  T2 --> T4 --> T5 --> T6
  T0 --> T7 --> T8
  T3 --> T8
  T6 --> T8 --> T9
  T9 --> T10
  T9 --> T17
  T5 --> T10
  T6 --> T11
  T6 --> T12
  T6 --> T14
  T6 --> T15
  T0 --> T13
  T10 --> T16
  T11 --> T16
  T12 --> T16
  T13 --> T16
  T14 --> T16
  T15 --> T16
  T17 --> T16
```

- **T0–T3** are almost entirely firmware plus test ROMs, with little or no RTL, so they're quick.
  They also prove the command path and the release before any engine depends on them.
- **T13, the math unit,** needs only the core on the cart, so it can go wherever there's a gap.
- **T17, the spectrum bands,** only needs the final mix, so it could be built any time after T7.
  It is scheduled after T9 because the mechanic it exists for is driven by streamed music, and
  testing it against a real track is worth more than testing it against a tone.
- **T15, the image scaler, is optional.** It's built last, and only if the refit after T14 leaves
  room.

## Tasks

| # | Builds | Gate (what proves it) | Needs | Status |
|---|---|---|---|---|
| **T0** | Lean core rev 0.2, HX-422 firmware | `hx422_memtest.sfc` shows MEMTEST PASS on the cart | — | **PASSED on the cart, 2026-09-18** |
| **T1** | A command block at `$2B00` in the snescmd window (no RTL); the firmware polls it at the top of its in-game loop and publishes the RTC time at `$2B40` once a second. It also skips its own in-game hook and cheat patching for HX-422 carts, which is what keeps that window free. Plus the game-side skeleton on PVSnesLib's compiler: our own crt0, `hdr.asm` and link rules ([api.md](api.md)). | Test ROM sends PING with a payload; the ARM echoes it back changed; the ROM checks it and shows the published clock ticking | T0 | **PASSED on the cart, 2026-09-19** |
| **T2** | The release protocol: the 65816 parks in a WRAM stub polling a sentinel (two explicit values), interrupts off for now. The stub posts BUSY only once it is running from WRAM, so the ARM can never take the bus while the CPU is still fetching from ROM; the ARM posts DONE last, after the bus is back. Plus the ARM's LOAD command, which uses the same bus-seizing SD DMA as `load_rom`. | Test ROM releases the bus, the ARM loads a known file SD → PSRAM, and the ROM verifies every byte after DONE | T1 | **PASSED on the cart, 2026-09-19** |
| **T3** | File handles ([file-api.md](file-api.md)): 2 slots, OPEN / READ / WRITE / CLOSE, path sandbox | Test ROM reads a file, modifies it in PSRAM, writes it to a new file, re-reads and verifies; the file also checks correct on a PC | T2 | **PASSED on the cart, 2026-09-19** |
| **T4** | RTL: the 1 KB vector + ISR block at `$3000-$33FF`, the armed vector intercept, and a 64-bit microsecond tick counter. Plus the game's vblank handler, which runs from the block: the staged uploads, OAM, the pads, the mouse, and the frame and lag counters. | The handler counts frames through a release; reset still boots from the ROM's vectors; the tick counter advances 1,000,000 per RTC second, checked over a minute | T2 | **PASSED on the cart, 2026-09-19** |
| **T5** | RTL: the copy engine (PSRAM → BRAM, plus memcpy/memset), the staging window at `$30:6000-7FFF`, and a 2 KB BRAM scratch at `$3400–$3BFF` that the 65816 and every engine can use | During a release, the ISR DMAs a staged image into VRAM and it displays; data copied PSRAM → scratch → PSRAM, with the 65816 reading and writing the scratch in between, keeps its checksum | T4 | **PASSED on the cart, 2026-09-20** |
| **T6** | RTL: engine PSRAM arbiter. Release-gated, with cancel and re-issue when SD DMA takes the bus. (Cycle stealing — the engine running while the 65816 executes from PSRAM — was tried three ways and kills the CPU on this cart; see [bringup.md](bringup.md).) | Copy engine and SD streaming run together for minutes; checksums stay clean | T5 | **PASSED on the cart, 2026-09-22** |
| **T7** | RTL: DAC output stage (stock `dac.v` back half, as HX-421's `dac_mix`) and a tone source | Tone audible on the cart, with the APU unmuted (HX-421's lesson) | T0 | **PASSED on the cart, 2026-09-22** |
| **T8** | RTL: `hx_mixer_bram` plus queue filler plus a channel-config register window | A one-shot loaded with T3's READ plays on cue from a ROM loop | T3, T6, T7 | **PASSED on the cart, 2026-09-26** (14 sustained voices, 0 underruns, 1 ms window; 6 on the handler's own ~350 µs) |
| **T9** | Stream slots: ARM stream command (HX-421's `hx421_stream.c`) plus filler on `free_strobe`. First cut bounced SD through PSRAM and measured 150 KB/s against 176.4 needed; being reworked to stream into block RAM, with the drain moved off the game loop onto a DMA burst from `SysTick` so a stalled SD read cannot starve it ([t9-rework.md](t9-rework.md)). Steps 1-2 built: the `fs_*` merge, and the four stream lanes with their SPI commands (8 M9K, +4.985 ns) | Music from SD plays under a ROM game loop; a test that forces lag frames gives no dropouts | T8 | Resident playback verified on the cart; streaming in rework |
| **T10** | FMV mode: quarter sub-frames, ISR DMA, audio on stream A, plus the WRAM overlay hook and the release-safe API subset (`hx_w_*`) | A 240×208 at 15 fps clip plays on the cart with sound; with an overlay, a mouse crosshair moves, bullet-hole sprites spawn and a panned gunshot fires while the clip plays | T5, T9 | Emulator-proven layout (HX-421) |
| **T11** | Collider in the core, table pointer via the job list, contacts window | Test ROM with moving actors shows the right contacts | T6 | **RTL built and co-simulated.** Frame budget measured 5 Oct: **235 us worst case** (64 actors packed into 96x80), 1.4% of a frame — see [engine-budget.md](engine-budget.md) |
| **T12** | Metatile fetcher: RTL, golden model, co-sim, then integration. Runs in the post-NMI engine phase ([engine-budget.md](engine-budget.md)), sequentially with the collider and filler, so the two-client arbiter needs no widening | Tile queries around actors match a C model and on the cart | T6 | Not started. [engine-budget.md](engine-budget.md) carries a ~50 us estimate for it that wants replacing with a measurement once the RTL exists — `run-budget.sh` is the pattern |
| **T13** | RTL: the math unit ([math-unit.md](math-unit.md)). CORDIC sin/cos/rotate/atan2/magnitude, a 16×16 multiply and a 32÷16 divide, in FPGA registers the 65816 can use at any time | Co-sim bit-exact to the C model across full sweeps; on the cart, a test ROM's results table matches the model's | T0 | Not started |
| **T14** | RTL: the actor sorter ([sorter.md](sorter.md)). Depth-sorted OAM from the actor table, flickering only on overloaded scanlines, by leaving actors out rather than reordering | Co-sim bit-exact to the C model; on the cart, a top-down scene with 48 actors keeps front/back right and flickers only on overloaded lines | T6 | Not started |
| **T15** | RTL: the image scaler ([scaler.md](scaler.md)), **optional**. Scales and rotates a chunky source image from PSRAM into 4bpp or 8bpp tiles, nearest-neighbour, clipped to a destination box | Co-sim bit-exact to the C model; on the cart, a sprite spins and zooms smoothly and its tiles match the model's | T6 | Not started; built last, if the budget allows |
| **T17** | RTL: the spectrum bands ([spectrum.md](spectrum.md)). A Goertzel bank on the final mix, post-volume and post-pan, summed to mono: per-band energy the game reads once a frame. For the RPG character whose mechanic charges on the beats of the background music | Co-sim bit-exact to the C model, including an overdriven input; on the cart, a tone sweep walks the bars across in order and a kick-heavy track moves the low band on the beat | T9 | Not started |
| **T16** | Everything together | Whole-core fit, timing closed at 96 MHz, LE/M9K against the budget | T10–T15, T17 | — |

## Budget

With the math unit, the actor sorter, the tick counter and the optional image scaler, the projected
full core is roughly **9,700–12,100 LE (63–79% of the EP4CE15)** and **43 of 56 M9K**, including the
2 KB BRAM scratch.
- **Without the scaler,** it's 9,100–11,100 LE (59–72%).
- **The top of the range** is where fitting at 96 MHz gets hard. That's why the scaler waits for
  measured numbers.
- **The 16-channel mixer stays:** it's built at 2,300 LE and closes timing at 96 MHz.
- **T17 is nearly free:** one time-shared multiplier and no M9K, because a Goertzel bank needs no
  sample buffer. It is the one engine that does not compete for the resource under pressure.
- **Estimates run low:** my collider estimate came in at about twice too low, so treat the new
  engines' figures as floors. Each task's refit replaces its estimate with a measured number.

## What's deliberately not decided yet

- **Exact register and window addresses beyond T1–T4.** Each task fixes its own, and later tasks
  inherit them.
- **The metatile fetcher's query shape** (point or box, results format). It's settled in T12
  against a real game's needs.
- **The sorter's piece format and draw groups.** They're settled in T14 against a real top-down
  scene.
- **Integration order within the core** beyond the dependencies above.
