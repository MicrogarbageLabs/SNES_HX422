# The engine budget, and why the 65816 stays on FastROM

**Decision, 5 Oct 2026: the SNES keeps executing from PSRAM at FastROM speed, and PSRAM engines
stay release-gated.** Moving game logic into WRAM so the engines could run concurrently was
considered and measured against; it is not warranted, with roughly a 4x margin. This document holds
the arithmetic and the measurement so the decision can be re-checked rather than re-argued.

## The premise: cycle stealing is not available

Every PSRAM engine has to be release-gated — it runs only while the 65816 is parked and has
promised not to touch PSRAM (`yield`, `$3C02` bit 0). That is not a design preference. From
[bringup.md](bringup.md):

> **Cycle stealing does not work on this cart.** Running the engine while the 65816 executes from
> PSRAM was tried three ways and each killed the CPU: rev 0.7 (cycle ends plus whole free cycles),
> rev 0.8 (whole free cycles only) and rev 0.9 (cycle ends only — the window stock itself uses to
> stream MSU-1 audio under a running game). Access counters [...] had not moved when the CPU died,
> so a **single** engine access is enough.

A single access. So it is not a bandwidth problem that a cleverer slot could solve, and
`free_slot` — which the MCU rides successfully — is exactly rev 0.9. If anyone proposes it again,
that is the answer, and the counters at `$3C1C-$3C1F` are still in the core to re-prove it.

The consequence is that engine time and CPU time are **serialized**, and each engine added spends
frame time the game does not get.

## The threshold

WRAM is an 8-master-cycle region and FastROM is 6, so the 65816 runs at 2.68 MHz out of WRAM
against 3.58 MHz out of PSRAM — **74.9%** of the cycles. But in WRAM the engines no longer contend
with instruction fetch, so they run *concurrently* and cost the game nothing.

Per NTSC frame of 16,639 us, where `E` is the total engine window:

| execution model | CPU delivered, in FastROM-equivalent us |
|---|---|
| FastROM, engines release-gated | `16,639 - E` |
| WRAM, engines concurrent | `16,639 x 0.749` = **12,463** |

FastROM wins while `16,639 - E > 12,463`, that is:

> **E < 4,176 us** (25.1% of a frame)

The WRAM penalty is flat and permanent; the yield cost grows with every engine. So the question is
only whether the engines, added up, stay under a quarter of the frame.

## Measured: the collider (T11)

`fpga/cores/collider/tb/run-budget.sh`. Ordinary scenes, not the correctness suite's deliberately
awkward ones — every actor carries the same 16x16 blob mask so actor count is the only variable.
Two densities, because cost follows how many pairs survive the broad phase rather than the actor
count: SPREAD puts them over a 256x224 screen, DENSE packs the same actors into 96x80.

PSRAM access pinned at 7 clocks (`hx_eng_psram.v`, `CYCLE_LEN = 4'd7`); a release-gated engine has
the memory to itself, so that is the honest figure.

| actors | density | contacts | reads | cycles | us | % frame |
|---|---|---|---|---|---|---|
| 8 | SPREAD | 0 | 64 | 1,034 | 10 | 0.0% |
| 8 | DENSE | 1 | 75 | 1,287 | 13 | 0.0% |
| 16 | SPREAD | 1 | 132 | 2,459 | 25 | 0.1% |
| 16 | DENSE | 7 | 183 | 3,688 | 38 | 0.2% |
| 24 | SPREAD | 2 | 203 | 4,172 | 43 | 0.2% |
| 24 | DENSE | 18 | 421 | 8,894 | 92 | 0.5% |
| 32 | SPREAD | 6 | 324 | 7,167 | 74 | 0.4% |
| 32 | DENSE | 37 | 539 | 12,771 | 133 | 0.7% |
| 48 | SPREAD | 14 | 477 | 12,514 | 130 | 0.7% |
| 48 | DENSE | 64 | 822 | 19,466 | 202 | 1.2% |
| 64 | SPREAD | 28 | 725 | 20,796 | 216 | 1.3% |
| **64** | **DENSE** | 64 | 974 | 22,644 | **235** | **1.4%** |

All 12 bit-exact against `collide_ref.c`, so this is the cost of an engine computing right answers.
Contention sensitivity on the worst scene: 175 us at 1 clock an access, 235 at 7, 306 at 14, 377 at
21 — so even if the uncontended assumption is wrong by 3x, the collider is 2.2% of a frame.

**Caveat:** the 48- and 64-DENSE rows read `contacts=64`, the contact-list clamp, so those scenes
overflowed and the engine stopped early; both figures are slightly understated. SPREAD-64 at 216 us
with 28 contacts and no overflow brackets them closely, so the conclusion is unaffected.

## The budget as it stands

Worth separating by mode, because the claimants differ and only the worst mode matters.

**Gameplay** (post-T9, when the two stream lanes are served from BRAM and need no yield window):

| claimant | samples or bytes per frame | us |
|---|---|---|
| audio: 12 SFX at 22.05 kHz | 4,402 samples x 15.2 clocks | **697** |
| collider, worst measured | 974 reads | **235** |
| metatile fetcher (T12), estimated | tile queries + a strip column | ~50 |
| | **total** | **~982 us (5.9%)** |

**FMV** (a cutscene, so no collider and few voices):

| claimant | | us |
|---|---|---|
| copy engine staging, ~11 KB/NMI | 5,632 reads x 7 clocks | ~411 |
| audio: 2 SFX at 22.05 kHz | 734 samples x 15.2 clocks | ~116 |
| | **total** | **~527 us (3.2%)** |

So the worst mode is gameplay at about **1 ms against a 4,176 us threshold — a 4.25x margin.**

## Two findings worth acting on

**Audio dominates, not the engines.** At 14 voices the fill window is 929 us against the collider's
235 — four times larger. Every estimate in this discussion had those the other way round until the
collider was measured.

**And the fill is mostly overhead.** 15.2 clocks a sample against a 7-clock PSRAM floor means about
8 clocks of filler FSM per sample. Closing that would recover up to ~400 us of frame time, which is
more than the entire collider costs. That is the cheapest frame time available anywhere in the
design, and it is in the one block already built and verified.

## When to revisit

The decision is sound while `E < 4,176 us`. Re-check if any of these change:

- **T12 lands** and the metatile fetcher costs materially more than the ~50 us estimated here. That
  estimate is reasoning from its spec, not measurement; `run-budget.sh` is the pattern to copy.
- **T15's scaler is wanted.** It is marked optional and it is the one planned engine that could
  plausibly cost milliseconds — it scales a chunky source image out of PSRAM. Measure it before
  committing to it, not after.
- **Voice count or sample rates rise.** Audio is the largest claimant, so it moves the total most.
- **A mode appears that runs FMV staging and gameplay together.** The two budgets above are
  disjoint today, and that is load-bearing.

If the pivot ever does become right, it gets more expensive the longer it waits: T0-T11's test ROMs
all assume PSRAM execution, and the 816-tcc build environment would need a WRAM kernel, a loader
and overlay management. HX-421 proved the mechanism (`vectors+stub in FPGA BRAM, engine copied to
WRAM and run there`), so it remains available — just not, on this evidence, worth a quarter of the
CPU now.

## Re-running the measurement

    $env:TMP=$env:TEMP='C:\mgtmp'
    & C:\msys64\usr\bin\bash.exe fpga/cores/collider/tb/run-budget.sh

`LAT=<clocks>` overrides the pinned access length. The sweep shares `hx_collider_tb.v` with the
co-sim through two plusargs that both default to the old behaviour: `+lat=N` pins the access latency
(absent, it stays random 1..12, which is what the correctness suite wants for the handshake) and
`+pfx=` selects the vector set. `run-cosim.sh` is unaffected.
