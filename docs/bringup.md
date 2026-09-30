# HX-422 bring-up

Two cores share the `/sd2snes/fpga_hx422.bi3` slot:

| Core | Build | What it is | Test ROM |
|---|---|---|---|
| **lean (rev 0.2)**, the default | `.\tools\build-fpga.ps1` | Minimal core: fixed 8 MB HiROM-style map, SNES writes above 512 KB. 928 LE. See [lean-core-architecture.md](lean-core-architecture.md). | `hx422_memtest.sfc` |
| ref (rev 0.1) | `.\tools\build-fpga.ps1 -Core ref` | Stock sd2snes_base plus a signature window. The known-good fallback. | `hx422_probe.sfc` |

The lean core maps the reset vector from PSRAM `0x00FFFC`, so it needs **HiROM-layout** ROMs. The
LoROM probe ROM works only on the ref core, and the memtest only on the lean core.

## Build

From PowerShell at the repo root (Quartus 25.1std, MSYS2 mingw64 with arm-none-eabi-gcc, cc65):

```powershell
git submodule update --init
.\tools\build-fpga.ps1 -Core mini     # boot core the firmware embeds (once)
.\tools\build-fpga.ps1                # lean core      -> build\sd\sd2snes\fpga_hx422.bi3
.\tools\build-fpga.ps1 -Core ref      # fallback core  -> build\cores\fpga_hx422_ref.bi3
$env:TMP=$env:TEMP='C:\mgtmp'; & C:\msys64\usr\bin\bash.exe firmware/build-firmware.sh
                                      # firmware      -> build\sd\sd2snes\firmware.stm (+ .img)
.\snes\build-memtest.ps1              # lean-core test -> build\sd\hx422\hx422_memtest.sfc
.\snes\build-probe.ps1                # ref-core test  -> build\sd\hx422\hx422_probe.sfc
```

`build\sd\` mirrors the SD card. The rebuilt `fpga_mini.bi3` is byte-identical to the one in the
HX-421 tree that's been running on the cart.

## Firmware

`firmware/sd2snes-hx422.patch` (three files) adds `FPGA_HX422` → `/sd2snes/fpga_hx422.bi3`, a
`has_hx422` flag (cleared in `smc_id` with the others), and two detection branches:
**map `$30` + `$E3`** (LoROM, for the probe) and **map `$31` + `$E3`** (HiROM, for the lean core).
Every other ROM loads exactly as on stock. The firmware builds out-of-tree, so the submodule is
never modified. Current build: **`20260918191617`**.

T1 added two more changes, both only for carts the firmware has flagged as HX-422:

- **The command window service.** `hx422_service()` runs at the top of the in-game loop, answers
  the command block at `$2B00`, and publishes the clock at `$2B40` once a second. It sits at the
  top of that loop rather than beside the stock command handling, which only runs every 25 ticks
  (250 ms) and is far too slow for a command block.
- **No in-game hook or cheat patching.** The lean core has neither engine, so neither could run,
  and skipping them keeps `$2B00-$2B9F` clear: WRAM cheats grow six bytes per patch from `$2AD8`
  and would otherwise reach it.

Flashing it replaces the HX-421 media firmware: HX-421 ROMs (`$E4`) load the stock base core until
you reflash an HX-421 build.

## Running the memtest (lean core)

1. **Back up** `/sd2snes/firmware.stm`, `/sd2snes/firmware.img` and any existing
   `/sd2snes/fpga_hx422.bi3`.
2. Copy `build\sd\sd2snes\firmware.stm`, `firmware.img` and `fpga_hx422.bi3` into `/sd2snes/`. HX-421
   found the FXPak Pro flashing `firmware.stm`; an earlier session saw it take `firmware.img`. They're
   the same file, so copy both.
3. Copy `build\sd\hx422\hx422_memtest.sfc` anywhere browsable.
4. **Cold-boot.** Check the menu's firmware version reads **`20260912151700`**.
5. Run `hx422_memtest.sfc` and wait about 90 seconds.

**Result, 2026-09-18: PASS on the cart.** `SIG 48 58 34 32 32 00 02 A5`, `LEAN CORE REV 0 2`, range
`080000`–`7DFFFF`, all tests pass, zero errors. So the firmware selects the lean core from the
`$31` + `$E3` header, the ROM runs from PSRAM, SNES reads and writes are correct across the whole
writable window, the low 512 KB rejects writes, and the HiROM mirror aliases. T0 is closed.

| Screen | Meaning |
|---|---|
| `SIG 48 58 34 32 32 00 02 A5`, `LEAN CORE REV 0 2`, all six lines `OK`, `MEMTEST PASS` | **Pass.** The firmware loaded the lean core, the ROM runs from PSRAM, and SNES reads/writes over 7.375 MB are correct. The low 512 KB rejects writes and the HiROM mirror aliases correctly. |
| Hangs on "Loading ..." | The core configured but the firmware's load handshake failed: the snescmd window or MCU access isn't working. Fall back to `fpga_hx422_ref.bi3` to confirm the rest of the setup. |
| `SIG` not `48 58 34 32 32 ...` and `NOT THE LEAN CORE STOPPED` | The firmware didn't select the lean core (check the version) or the `.bi3` is the ref core. |
| Black screen | ROM not running. With the lean core that most likely means a mapping or read-timing problem; report it. |
| `ZERO`/`PATT` lines `ERR` | Reads or writes are wrong. `AT bank:offset GOT xxxx WANT xxxx` is the first failure. Same failure in every bank points at data or strobe timing; failures that follow an address bit point at an address line. |
| `WRITE PROTECT ERR` | A write into the low 512 KB stuck. |
| `HIROM MIRROR ERR` | `$08-$3F:8000+` doesn't alias `$C8-$FF`. |

The progress line (`BANK`) walks `C8` to `FF` then `40` to `7D` in each of the four passes.
`ERRORS` saturates at 65535.

Emulator variants (`build\snes\hx422_memtest_emu_ok.sfc`, `_emu_fail.sfc`) exist to check the
program's own logic in bsnes-plus. **They haven't been checked yet:** on 2026-09-12 bsnes-plus loaded
them but its video surface couldn't be captured, even for ROMs that captured fine the day before.

## Running the T1 ping (lean core)

`.\snes\build-rom.ps1 -Project t1_ping` builds `build\sd\hx422\hx422_t1.sfc` (128 KB, map `$31`,
carttype `$E3`).
It's the first ROM built the way the game will be: PVSnesLib's compiler with our own start-up code,
header and vectors, and none of PVSnesLib's runtime linked ([api.md](api.md)).

1. Copy `build\sd\sd2snes\firmware.stm` and `firmware.img` into `/sd2snes/`. Needs build
   **20260918191617** or later, which adds the command-window service and the published clock, and
   skips the sd2snes in-game hook and cheat patching for HX-422 carts.
2. Copy `build\sd\hx422\hx422_t1.sfc` anywhere browsable. The core `.bi3` is unchanged from T0.
3. Cold-boot, check the menu's firmware version, then run the ROM.

| Screen | Meaning |
|---|---|
| `SIG 48 58 34 32 32 00 02 A5` and `LEAN CORE REV 0 2` | the signature reads back from fabric, as in T0 |
| `SENT` climbing, `OK` climbing, `FAIL 0000` | **Pass.** The ARM sees each sequence bump, replies, and acks. |
| `CLOCK` showing hh mm ss dd mm, ticking | the ARM publishes its RTC once a second |
| `CLOCK NOT SET` | the command path works but the cart's clock has never been set (see the menu) |
| `FAIL` climbing with status `01` | timed out: no ack. Wrong firmware build, or the block moved. |
| `FAIL` climbing with status `02` | the ARM answered but reported an error: it didn't recognise the op |
| `FAIL` climbing with status `00` | acked, but the reply was wrong: the payload didn't survive the round trip |
| `NOT THE HX422 CORE STOPPED` | the firmware didn't load the lean core |

**Result, 2026-09-19: PASS on the cart.** Signature as in T0, pings not failing, and the clock
reads correctly and ticks once a second. So the command window works in both directions: the ARM
sees each sequence bump, answers, and acks, and its published clock arrives intact.

That run also found a real bug, now fixed. The picture was dull and looked vertically interlaced
because `crt0.asm` set the data bank with `phk`/`plb`, which after the jump into FastROM space
gives `$C0`, not `$00`. Every absolute write in the PPU init landed in ROM space instead, so the
registers kept their power-on values: SETINI's interlace bit and the colour-math registers were
never cleared. The text still drew because the text layer uses long addressing throughout. Rebuild
with `.\snes\build-t1.ps1` and copy the ROM again to see it corrected.

## Running the T2 release (lean core)

`.\snes\build-rom.ps1 -Project t2_load` builds `build\sd\hx422\hx422_t2.sfc` and the file it
loads, `build\sd\hx422\t2data.bin` (32 KB, where byte *i* is `(i * 13 + 7) & 0xFF`).

1. Copy `build\sd\sd2snes\firmware.stm` and `firmware.img` into `/sd2snes/`. Needs build
   **20260919143141** or later, which adds the LOAD and empty-RELEASE commands, the sentinel
   handshake, and the progress byte.
2. Copy `build\sd\hx422\hx422_t2.sfc` and `t2data.bin` into the same folder on the card. Since
   T3 the ROM asks for plain `t2data.bin`, which the path sandbox resolves in the ROM's own folder.
   (The passing run below used the older build, which asked for `/hx422/t2data.bin`.)
3. Cold-boot, check the menu's firmware version, then run the ROM.

The ROM runs two releases, half a second apart: an **empty release** (the ARM answers BUSY with
DONE and touches nothing), then the **load**. After each, it prints `STATUS`, and `STAGE`, how
far the ARM got: `01` BUSY seen, `02` file open, `03` DMA starting, `04` DMA finished, `05` file
closed. After the load it also prints `BYTES`, the count the ARM reported, in hex.

While parked, the stub shows its state in the **backdrop colour**. It writes CGRAM from WRAM,
so this works even while PSRAM is gone:

| Backdrop | Meaning |
|---|---|
| dark blue | parked in WRAM, waiting for the ARM |
| black | the bus is back and the stub returned to ROM |
| **red, text frozen** | the watchdog fired (about 15 s) and ROM still doesn't read back: halted in WRAM |
| **magenta, text frozen** | the ARM posted DONE but ROM still doesn't read back: halted in WRAM |

| Screen | Meaning |
|---|---|
| empty release `STATUS 00 STAGE 01`; load `STATUS 00 STAGE 05 BYTES 8000`; `ERRS 0000`, `VERIFY OK`; the frame counter climbing | **Pass.** The 65816 parked in WRAM off PSRAM, the ARM seized the bus with the stock SD DMA, handed it back, the CPU resumed from ROM, and all 32 KB arrived byte-exact. |
| `STATUS 01 TIMEOUT` | the ARM never posted DONE. `STAGE` says where it stopped; `00` means it never saw the command. |
| `STATUS 1x` | the ARM couldn't open the file: `x` is the FatFs result, so `14` is "no file" — check `/hx422/t2data.bin` |
| `STATUS 20` | the file opened but fewer bytes arrived than were asked for |
| `ERRS` non-zero, with `AT`/`GOT`/`WANT` | the data landed but is wrong: the first bad offset, the byte read, and the byte expected |

**Result, 2026-09-19: PASS on the cart** (firmware 20260919143141). The backdrop flashed once
per release, `VERIFY OK`, and the frame counter climbs. So the 65816 parks in WRAM, the ARM
seizes PSRAM with the stock SD DMA and hands it back, the CPU resumes from ROM, and all 32 KB
arrive byte-exact. T2 is closed.

The first build (firmware 20260919113222) showed only a stray `E`, while the T1 program on the
same runtime ran fine. The passing build changed several things at once, so the cause isn't
pinned to one of them. The two likely ones:

- **The stub returned to ROM without checking the bus was back.** It now reads a four-byte
  marker from ROM before its `rtl`, and halts in WRAM if the marker never reads back.
- **`hx_load` read `$4200`, which is write-only,** and wrote the open-bus value back after the
  release. A stray NMI-enable bit would have run the NMI stub, which clobbered A mid-C-code. The
  runtime now keeps a shadow of `$4200` and the NMI stub preserves A.

The same build also fixed a latent bug: `hx_seq` restarted at 0 on every boot while the ARM
remembers the last sequence it ran, so a repeat could be ignored. `hx_init` now continues from
the block's sequence.

## Running the T3 file handles (lean core)

`.\snes\build-rom.ps1 -Project t3_files` builds `build\sd\hx422\hx422_t3.sfc` and two files:
`t3in.bin`, the known input (16 KB, byte *i* = `((i*7+3) & 0xFF) xor (i >> 8)`), and
`t3out_expected.bin`, what the test's output must match on a PC.

1. Copy `build\sd\sd2snes\firmware.stm` and `firmware.img` into `/sd2snes/`. Needs build
   **20260919144114** or later: OPEN/READ/WRITE/CLOSE and the path sandbox.
2. Copy `hx422_t3.sfc` and `t3in.bin` into the **same folder** on the card, such as `/hx422/`. The
   ROM names its files relative to its own folder.
3. Cold-boot, check the menu's firmware version, then run the ROM. It takes about half a minute:
   `PLEASE WAIT` shows until the result.
4. Afterwards, on a PC, compare the card's `t3out.bin` with `build\sd\hx422\t3out_expected.bin`
   (`fc /b t3out.bin t3out_expected.bin` should say no differences).

Each step prints its status (`ST`) and `OK`, or `NO` if the status isn't the one that step should
give. Some steps also show a value on the right, followed by an `X` if the value is wrong:

| Row | Step | Should give |
|---|---|---|
| `OPEN IN` | open `t3in.bin` for reading, slot 0 | `00`; value = size `4000` |
| `READ ALL` | read all 16 KB → PSRAM `$D0` | `00`; value = byte errors `0000` |
| `READ PART` | 1000 bytes from offset 100 → `$D2` | `00`; errors `0000` |
| `OPEN OUT` | create `t3out.bin`, slot 1, with slot 0 still open | `00` |
| `WRITE ALL` | write the modified 16 KB | `00`; value = bytes `4000` |
| `CLOSE OUT`, `CLOSE IN` | close both | `00` |
| `OPEN PATCH`, `WRITE PATCH`, `CLOSE PATCH` | reopen without truncating, write 16 bytes at `$2001` | `00` |
| `OPEN BACK` | reopen `t3out.bin` as `/t3out.bin` (`/` = the ROM's folder) | `00`; size `4000` |
| `READ BACK` | read it into `$D1` and check every byte | `00`; errors `0000` |
| `DOTDOT` | open `../t3in.bin` | `05`: the sandbox refuses it |
| `NO FILE` | open `nofile.bin` | `44`: FatFs "no file" |
| `CLOSED SLOT` | read from slot 1, which is closed | `04` |

**Result, 2026-09-19: PASS on the cart.** `T3 PASS`, and `fc` against `t3out_expected.bin`
reports no differences. The first run failed `OPEN IN` with `44` because `t3in.bin` hadn't been
copied: the sandbox resolved correctly, the file just wasn't there. So both slots work, READ lands
byte-exact through the SD DMA from aligned and unaligned offsets, and WRITE reads PSRAM over the
MCU link correctly on the lean core, which was that path's first use. The sandbox refuses `..`.

**Pass:** every row `OK`, no `X`, `T3 PASS`, the frame counter climbing, and `fc` reports no
differences. Other statuses are listed in [file-api.md](file-api.md). A red or magenta backdrop
means the release stub halted, as in T2.

## Running the T4 vblank handler (lean core rev 0.3)

T4 is the first task since T0 with new RTL: the lean core becomes **rev 0.3**, then **0.4** after the first cart run (1,109 LE, 2 M9K,
timing met at 96 MHz with +0.168 ns). `fpga/hx422_lean/hx_sys.v` adds:
- the 1 KB ISR block at `$3000-$33FF`;
- the armed vector intercept for `$00:FFE0-FFFF`, which never serves RESET and is disarmed by
  any RESET fetch;
- registers at `$3C00` (ARMED, armed-at-reset);
- the microsecond counter at `$3C08-$3C0F`.

Its testbench, with negative controls:
`$env:TMP=$env:TEMP='C:\mgtmp'; & C:\msys64\usr\bin\bash.exe fpga/hx422_lean/tb/run-tb.sh`.

`.\snes\build-rom.ps1 -Project t4_vblank` builds `build\sd\hx422\hx422_t4.sfc`.

1. Copy `build\sd\sd2snes\fpga_hx422.bi3` (the rev 0.3 core), `firmware.stm` and `firmware.img`
   into `/sd2snes/`. Needs firmware **20260919150935** or later. It adds the HOLD op, and publishes
   the clock the moment the RTC's second changes, so the tick test has a sharp edge to time against.
2. Copy `hx422_t4.sfc` anywhere browsable.
3. Cold-boot, check the firmware version, run the ROM, and leave it for about 70 seconds.
4. Then press the console's **RESET** once.

| Row | What it shows | Pass |
|---|---|---|
| `CORE REV` | the core's revision | `04` |
| `ARMED` / `AT RESET` | the intercept now, and whether it was armed when the CPU last reset | `01` / `00` after a load, **`01` after pressing RESET** |
| `FRAMES`, `LAG`, `TICKS` | the handler's counters and the microsecond count at the last vblank | climbing |
| `PAD1`, `PAD2`, `MOUSE` | live input; a mouse shows position and buttons | follow the controls |
| `HOLD 3 S` / `VBLANKS … WANT …` | vblanks the handler counted while the ARM held a 3-second release, and the number the tick counter says passed | `ST 00`, the two within 2, `OK` |
| `RTC 60 S` / `TICKS` / `ERR US` | microseconds between two RTC second edges 60 s apart, and the difference from 60,000,000 | error ≤ 20,000 µs, `OK` |
| `T4 PASS` | both automatic checks | |

After RESET the ROM should come straight back up from its own vectors, with `AT RESET 01`.
That shows the reset fetched RESET from ROM with the intercept armed, and the core disarmed it.
A black screen or a hang after RESET means the intercept got in the way.

**Result, 2026-09-19: PASS on the cart** (core rev 0.4, firmware 20260919150935). `T4 PASS` and
`AT RESET 01` after a RESET tap. So the vblank handler runs from the ISR block right through a
3-second release, counting every vblank the tick counter says passed; the counter tracks the RTC
to within 20 ms per minute; and a console reset boots from the ROM's own vectors with the
intercept disarmed. T4 is closed.

**First run, 2026-09-19 (rev 0.3):** the reset itself worked and booted from the ROM, but `AT RESET`
read `00`. The firmware holds the CPU in reset long enough for the core to see its clock as dead.
That path disarmed silently before the RESET fetch could record anything. Rev 0.4 records a disarm
by either path, and the testbench now has that exact sequence plus a mutant of the old logic. Two
other things came up in that run. The sd2snes option "reset to menu" (or a long or double press)
reloads the core instead, which also reads `00`: turn it off for this test. And the hold looked
longer than 3 seconds, which the `VBLANKS`/`WANT` line will measure.

T1–T3's ROMs are rebuilt on this runtime, so on a rev 0.3+ core they run with the handler armed
and NMI on. They make a quick regression check.

## Running the probe (ref core)

Copy `build\cores\fpga_hx422_ref.bi3` over `/sd2snes/fpga_hx422.bi3` and run
`hx422_probe.sfc`. A pass shows `READ 72 88 52 50 / 50 0 1 165`, `HX422 CORE LOADED`, `REV 0 1`,
with FRAMES climbing and ERRS at 0. The probe's emulator twins were checked in bsnes-plus on
2026-09-11.

## Known issue fixed after T4: the stale sequence hang

Symptom on the cart, 2026-09-19: with the sd2snes set to boot to its menu, running an HX-422 ROM
after coming back from the menu hung on a **dark blue screen**. That blue is the release stub's
"parked" colour, so the 65816 had handed the bus over and the ARM never answered (the stub's
watchdog would have freed it after about 15 s, with `ST 01`).

Returning to the menu reconfigures the FPGA, which zeroes the snescmd block, so the next game's
sequence byte restarted at 1 — a number the ARM had already run in the previous session, and it
ignored the request as a repeat. Firmware **20260919184619** takes the BUSY sentinel as the
doorbell for every release instead, which the stub writes fresh each time; only PING still uses the
sequence, and the ARM accepts the first PING after any game load. `hx_init` also clears the
block's sequence, op and sentinel, since the menu is not an HX-422 cart and the firmware writes its
hook and cheat bytes over that window while the menu runs.

A second bug came out of the same change and is worth remembering: moving the command check to an
early `return` also skipped the clock publishing at the end of `hx422_service`, so the published
second stopped changing. T1 still pinged and T3 still passed (neither reads the clock), but T4 sat
for ever in its tight wait for a second edge — after a *successful* release, which is why the
backdrop went blue then black before it froze. Firmware **20260919190132** keeps the command
handling inside an `if` so the clock always runs, and T4's edge waits now give up after 4 s and
report `CLOCK STOPPED` rather than hanging.

**Reading `AT RESET` correctly.** It shows `01` only after a console RESET, where the core keeps
running and sees the reset disarm the intercept. After a trip through the sd2snes menu it reads
`00`, because the menu reconfigures the FPGA and the game starts with a fresh, disarmed core.
Both boot from the ROM's own vectors. Verified on the cart 2026-09-19: `01` after a RESET tap,
`00` after a menu round trip, with no hang either way.

**T2 after T3's sandbox: `STATUS 45`.** With `t2data.bin` sitting right next to the ROM, the load
failed with FatFs "no such path" — but only for some launches. The sandbox derived the game's
folder from `file_lfn`, a scratch buffer whose contents depend on how the ROM was started. Firmware
**20260919191342** takes the folder from `current_filename`, which `load_rom` copies from the name
it actually opened, and the ARM now echoes the resolved path back into the block so the T2 screen
can show it on a `PATH` line.

**Regression pass, 2026-09-19 (firmware 20260919191342, core rev 0.4):** T1, T2, T3 and T4 all pass
on the same build, including the menu round trip that used to hang and `AT RESET 01` after a
console RESET. That is the state T5 starts from.

## Running the T5 copy engine (lean core rev 0.5)

T5 adds `fpga/hx422_lean/hx_engine.v`: the copy engine at `$3C10`, a 2 KB scratch at
`$3400-$3BFF`, and an 8 KB staging window at `$30:6000-7FFF`. Core **rev 0.5**: 1,504 LE, 12 M9K,
timing met at 96 MHz (+0.148 ns). Testbenches, with ten negative controls:
`& C:\msys64\usr\bin\bash.exe fpga/hx422_lean/tb/run-tb.sh`.

`.\snes\build-rom.ps1 -Project t5_copy` builds `build\sd\hx422\hx422_t5.sfc`.

1. Copy `build\sd\sd2snes\fpga_hx422.bi3` (rev 0.5) into `/sd2snes/`. The firmware is unchanged
   (20260919191342).
2. Copy `hx422_t5.sfc` anywhere browsable, cold-boot, and run it.

| Row | What it checks | Pass |
|---|---|---|
| `CORE REV` | the core's revision | `05` |
| `PSRAM TO SCRATCH` | 2 KB moved by the engine, checked byte by byte | `OK`, `0000` |
| `SCRATCH TO PSRAM` | the 65816 edits the scratch, the engine moves it back | `OK`, `0000` |
| `FILL PSRAM` | 512 bytes filled, and not one byte more | `OK`, `0000` |
| `PSRAM TO STAGING` | a tilemap row copied into the staging window | `OK`, `0000` |
| `UPLOAD IN RELEASE` | the release the upload happens inside returned cleanly | `OK` |
| `VRAM READBACK` | what actually landed in VRAM | `OK`, `0000` |
| `T5 PASS` | everything above | |

**The thing to watch:** about a second in, the backdrop goes blue for two seconds while the ARM
holds the bus. `STAGED DURING A RELEASE` must appear on row 20 **while it is still blue**. That is
the vblank handler uploading from fabric with PSRAM gone, which is what the frame schedule
depends on.

**T5's first cart runs: the engine's PSRAM writes.** The ROM stopped partway with the release
stub's blue backdrop still up, and no test-ROM change moved it. T4 passing on the same core showed
the core's basics were fine, which narrowed it to the engine. Simulating the engine against a
model of the actual PSRAM chips (`tb/hx_eng_psram_tb.v`, the grant logic pulled out into
`hx_eng_psram.v` so it could be tested at all) found two real faults, invisible to the engine's own
testbench because its memory port is ideal:

- **The write strobe covered the whole access,** dropping with the address and data together. A
  real part needs the address set up before the strobe and the data held after it, and a strobe
  that is already low while the address changes writes to whatever address went before — including
  the game's own code in PSRAM, which is why the crash came later and looked unrelated. The stock
  core avoids this by driving MCU write data one state longer than its strobe.
- **The chips' output enable was tied low,** so during an engine write the PSRAM drove the data bus
  against the FPGA. It is now gated off while the engine writes.

Core **rev 0.6** has both. Two lessons for the harness itself: a negative control that fails to
apply or to compile looks exactly like one that was caught, and an ideal memory model hides every
bus-timing fault. `run-tb.sh` now checks that each mutant changes its file and builds.

**Result, 2026-09-20: PASS on the cart** (core rev 0.6, firmware 20260919191342). `T5 PASS`, and
`STAGED DURING A RELEASE` appears on row 20 *while the bus is handed over*: the vblank handler
DMAs it from the staging window, which is fabric, with PSRAM gone. The engine copies
PSRAM → scratch → PSRAM and fills PSRAM, with the 65816 editing the scratch in between. T5 is
closed.

The VRAM read-back is informational rather than part of the verdict: the PPU's read port
prefetches, and getting the dummy-read dance wrong shifts every word by one (the first run showed
`1D` where `1E` was expected at column 1 — the column 0 tile read twice). The row on screen and
the staging-content check are what prove the gate.

**What the failing runs actually were.** Not the engine, and not the core: the test ROM's PSRAM
pointers lost their bank byte. `static u8 *p = (u8 *)0xD00000UL;` compiles to four zero bytes in
816-tcc — the low 16 bits only — so every "PSRAM" write went to work RAM at `$00:0000`, over the
tcc registers, `hx_oam` and **both WRAM stubs**. The test then read its own damage back and
reported OK, and the crash surfaced three phases later at the first `jsl` into a stub, which is
where the hunt went. Assign such pointers inside a function; earlier ROMs escaped only by doing
that already.

Four instruments reported "no change" while things were changing, which is why this took so long:

- **VRAM and CGRAM writes only take while blanked.** Every diagnostic line printed mid-frame was
  dropped or half written (`ENG` of `ENG STUB`), and a colour marker written outside vblank did
  nothing at all. Test ROMs now force blank around prints (`blanked_print`).
- **Two negative controls never applied** (an unescaped `[` in a sed pattern, a stray `\n`
  splitting an argument) and so passed vacuously; `run-tb.sh` now checks each mutant changes its
  file and builds.
- **An ideal memory model** in the engine's own testbench hid the write-strobe and bus-contention
  faults; only a model of the real chips found them.
- **The cart ran a stale ROM for several rounds.** Every ROM now prints a build stamp
  (`build_id.h`, generated by `build-rom.ps1`), so "I copied it" can be checked at a glance.

## Running the T6 arbiter (lean core rev 0.10)

T6 is what the plan asks for: the engine and the ARM's SD streaming running together without
corrupting either. The engine takes the PSRAM bus while the 65816 is parked off it, as at T5, and
now **yields to the SD DMA and retries whatever it interrupts** — safe because re-reading, or
re-writing the same word to the same address, changes nothing. The release stub can start a copy
itself once the CPU is parked (`hx_engine_setup` + `hx_rel_copy`), so a copy and a card read
genuinely overlap. Core **rev 0.10**: 1,578 LE, 12 M9K, timing met at 96 MHz.

**Cycle stealing does not work on this cart.** Running the engine while the 65816 executes from
PSRAM was tried three ways and each killed the CPU: rev 0.7 (cycle ends plus whole free cycles),
rev 0.8 (whole free cycles only) and rev 0.9 (cycle ends only — the window stock itself uses to
stream MSU-1 audio under a running game). Access counters added to the core at `$3C1C-$3C1F`
settled it: they had not moved when the CPU died, so a **single** engine access is enough. The
engine is release-gated instead, which is what the frame schedule does anyway, and those counters
stayed in as a bring-up aid. If cycle stealing is ever wanted, start from the counters and a
scope, not from another guess at which cycle to take.

`.\snesuild-rom.ps1 -Project t6_arbiter` builds `hx422_t6.sfc` and `t6data.bin` (64 KB).

1. Copy `build\sd\sd2snespga_hx422.bi3` (rev 0.10) into `/sd2snes/`. Firmware unchanged
   (20260919191342).
2. Copy `hx422_t6.sfc` and `t6data.bin` into the same folder on the card, cold-boot and run it.
   It takes about 40 seconds.

| Row | What it shows | Pass |
|---|---|---|
| `ACC/ABORT` | the core's engine access and abort counters, before and after the overlap | accesses +65,534; **aborts non-zero** |
| `FIRST SHARED COPY` | one 4 KB copy, the CPU parked | `OK 0000` |
| `ROUNDS` / `DATA ERRS` / `ROM ERRS` | 600 rounds of copy-and-verify, one per frame, with a ROM checksum through the CPU's own reads between them | `0258`, `0000`, `0000` |
| `COPY WHILE CARD READS` / `FILE ERRS` / `BIG COPY ERRS` | a 64 KB copy started once the DMA is actually running, against a 64 KB card read | `OK`, `0000`, `0000` |
| `T6 PASS` | all of it | |

The screen blanks for an instant whenever a line is printed, so the counter refresh every 16
rounds shows as a flicker. That is the price of text that appears at all (T5).

**Result, 2026-09-22: PASS on the cart.** `T6 PASS`, accesses `9000` → `8FFE` (+65,534: a read and
a write for every word of the copy) and aborts `0000` → `005B` — **91 interruptions by the SD
DMA**, retried, with both the copy and the streamed file byte-exact.

The first attempt passed with **zero** aborts: the stub started the copy the moment the CPU parked,
and 64 KB takes about 5 ms while the ARM needs longer than that just to open the file, so the two
never met. The stub now waits for the ARM's progress byte to reach stage 3 (seeked, DMA starting)
before setting the engine going. A pass that never exercises the contested path is worth saying out
loud rather than banking.


## Running the T7 tone (lean core rev 0.11)

T7 is the audio output stage: `fpga/hx422_lean/hx_dac.v` drives the board's DAC directly, with a
tone generator feeding it. The serial side follows stock's `dac.v`, which is what the DAC expects
— from the 96 MHz clock, MCLK = clk/8, LRCK = clk/512 (187.5 kHz), 16 bits per channel reloaded on
each LRCK edge, bit clock left unconnected as stock leaves it. Stock upsamples 44.1 kHz to that
rate through a CIC; a source running natively at 187.5 kHz needs none of that, which is how the
mixer will feed this stage at T8. Core **rev 0.11**: 1,852 LE, 12 M9K, 4 multipliers, timing met.

**The console mutes cartridge audio until the APU is awake.** That is HX-421's lesson and it costs
a day if you forget it: the SNES keeps its audio output muted, the cart's audio input included,
until the APU's DSP is brought up. `snes/hxrt/apu.asm` uploads a 20-byte SPC-700 program that
clears the DSP's mute and soft-reset bits, sets both main volumes to maximum and then idles.
Nothing else ever uses the APU. The handshake is HX-421's verified routine ported to wla-65816;
note that LDX and LDY have no long-addressing form, so it sets the data bank to `$00` instead.

Tone registers, `$3C20-$3C26`: control (enable, waveform), volume, a phase increment per channel
(frequency = inc × 187500 / 65536, so 154 ≈ 440 Hz) and channel enables.

`.\snes\build-rom.ps1 -Project t7_tone` builds `hx422_t7.sfc`.

1. Copy `build\sd\sd2snes\fpga_hx422.bi3` (rev 0.11) into `/sd2snes/`. Firmware unchanged.
2. Copy `hx422_t7.sfc` anywhere browsable, cold-boot and run it **with the TV's sound up**.

It is a listening test, so it is interactive:

| Button | |
|---|---|
| A | tone on / off |
| B | square / triangle |
| Left / Right | 220, 440, 880, 1760 Hz |
| Up / Down | volume |
| L / R | left channel only / right channel only |
| Start | both channels |

**Pass:** the line reads `APU AWAKE`, a tone is audible, A silences and restores it, the note
changes with Left/Right, and L / R each move the sound to one speaker — that last one proves the
stereo wiring, not just that something is making noise.

If the screen sticks on `WAKING THE APU`, the APU never answered the upload handshake and nothing
else has run yet.

**Result, 2026-09-22: PASS on the cart.** The tone is audible, the notes differ by ear across the
four steps, A silences and restores it, B changes the timbre, and L and R each move the sound to
one speaker — so the stereo wiring is right, not just "something is making noise". The APU
wake-up took on the first try, which it would not have without the `stz APUIO1` terminator fix.

That closes the audio output path. T8's mixer, whose RTL is already built and co-simulated from
the HX-421 work, feeds this stage at its native 187.5 kHz instead of the tone generator: the
`sample_req` pulse in `hx_dac.v` is the seam it hangs on.

## Running the T8 mixer (lean core rev 0.12)

T8 is the whole audio path: a sample on the card, played by the core while the 65816 runs the game
from PSRAM. The pieces are the mixer (`fpga/cores/mixer/`, built and co-simulated long before
this), the per-channel sample queues and the queue filler (`fpga/hx422_lean/hx_audio.v`), and a
two-client PSRAM arbiter so the filler and the copy engine can share one port.

**The mixer never touches PSRAM.** It cannot: T6 established that an engine access while the CPU
executes from PSRAM kills this core. So the mixer reads block RAM, and the filler moves PSRAM →
block RAM only inside a window where the 65816 has said it is not using the bus — the **yield** bit
at `$3C02`. There are two such windows, and the second is the important one:

- the **release**, set by the stub once it is parked in WRAM;
- the **vblank handler**, which runs from the ISR block and DMAs from the staging window, both in
  fabric. It runs on every vblank whether or not the game released that frame, so a lagging game
  still refills its queues.

Core **rev 0.12**: 6,789 LE (44%), 35 of 56 M9K, 26 multipliers, timing met at +0.154 ns.

`.\snes\build-rom.ps1 -Project t8_sfx` builds `hx422_t8.sfc` and writes `t8snd.bin`, a decaying
440 Hz square at 22,050 Hz, half a second of it.

1. Copy `build\sd\sd2snes\fpga_hx422.bi3` (rev 0.12) into `/sd2snes/`. Firmware unchanged.
2. Copy `hx422_t8.sfc` **and `t8snd.bin`** into the same folder on the card, and cold-boot the ROM
   with the sound up. The sample is opened by name, in the ROM's own folder (T3's sandbox), so it
   has to sit beside the ROM.

| Button | |
|---|---|
| A | play a one-shot (it cycles through voices 2-9) |
| B | four at once, panned across |
| Y | hold: one every six frames, the stress case |
| Left / Right | pan the next one-shot |
| Up / Down | volume |
| Start | stop everything, zero the count |

**Pass:** the square wave is audible on A, four presses overlap rather than cutting each other off,
B spreads four across the stereo field, and — the number that decides it — **UNDERRUNS stays
0000** while Y is held down for a minute or two. FILLS should climb steadily; PLAYING is the
per-channel bitmask, so it lights up and clears as voices finish.

An underrun count that climbs means the filler is not keeping the queues ahead of the mixer, which
would mean the vblank window is too small — the one thing this test exists to measure, since
everything else about the path is already proven in simulation.

### T8 PASSED on the cart, 2026-09-26

**14 sustained voices at 22,050 Hz, looping continuously, with zero underruns**, given a 1 ms
refill window (`hx_audio_us` = 0x3E8). That is the number T8 exists to produce: 14 × 368 fills a
frame is about 0.7 ms of PSRAM time, and a 1 ms window covers it.

Sustain mode is the measurement, and it proves more than the count. It keeps a fixed number of
voices alive by restarting each one the moment the core releases it — so it only works if voices
release at all, and it reuses the same channels hundreds of times, which is the path that was
playing stale ring contents.

Audio is **clean by ear** at fourteen voices, which the underrun counter cannot tell you: the
stale-ring bug delivered samples that were present and wrong, so it counted nothing.

**With no hold at all the limit is exactly six voices**, and that measurement pins the cost of a
fill. Six voices is 2,208 fills inside the handler's own ~350 µs, which is 33,600 clocks: **15.2
clocks per fill**, against 14.7 measured in simulation. So the budget can be worked out in advance
from now on:

> A voice costs its sample rate divided by 60, times about 15 clocks of window. At 22,050 Hz that
> is ~5,520 clocks, or **58 µs of window per voice**; a 44.1 kHz stream lane is ~115 µs. Sixteen
> channels as planned — two lanes at 44.1 plus fourteen at 22.05 — want about **1.05 ms**.

The test ROM is the pessimistic case for window size, because it uploads almost nothing: its
handler runs for ~350 µs, which is where the six comes from. A real game's DMA is what
pays for the rest — the CPU is parked for the whole of it and PSRAM is free, so the window scales
with the upload rather than competing with it. 6 KB is ~2.4 ms; the planned 11-12 KB is ~4.5 ms.
`hx_audio_us` buys window explicitly, in the game's own CPU time, for frames that upload little
and mix a lot.

**Five bugs on the way here, all found by instrument rather than inspection:**

| What | Why it hid |
|---|---|
| `hx_sys` disarmed on a *level*, so a held condition silently swallowed every write to ARMED and YIELD | No handler and no audio window, from one signal, with nothing on screen to say so |
| The PSRAM arbiter deadlocked when a client withdrew before its access started | The filler withdraws exactly that way whenever a refill window closes on it |
| A finished voice was never released | "Finished" was recorded on a fetch, and a starved channel is skipped past its end without one |
| A reused channel played stale ring contents | The catch-up ran before the mixer had entered the new span, so it skipped to the old position |
| A voice could only play once | The queued-sample count is unsigned, and a rewound fill position underflowed against a stale drain |

Four of those five are the same misunderstanding: **the mixer's position means nothing until the
channel has primed.** The release, the catch-up and the hunger test each had to learn to wait for
it, and they now share one condition.

## Staging to 16 KB (core rev 0.13)

`$30:6000-7FFF` and `$31:6000-7FFF`, 8 KB per bank, one flat 16 KB space to the engine. Two banks
because **a single DMA cannot cross a bank boundary**, so a bank is the natural unit for one armed
channel — and 11-12 KB frames are several transfers regardless.

- The engine may copy across the join; the bench proves it with 64 bytes straddling offset 8192,
  checking both halves through the SNES bus.
- A DMA may not, so `hx_stage_upload` **clamps** a transfer to its own bank and counts it in
  `hx_stage_over`. Wrapping silently to the start of the same bank would upload the wrong data and
  look like a corrupt tile — the sort of fault that gets blamed on the asset tool.
- The handler derives the bank from bit 13 of the offset, so a caller passes a flat offset and
  never names a bank.
- **Lay data out in VRAM order.** Then the number of `$2116` writes follows the number of
  discontiguous VRAM regions rather than the number of transfers, and a whole bank goes up as one
  transfer with one address write. That is what makes the armed-channel scheme worth its while.

Fit: **6,824 LE (44%), 43 of 56 M9K (77%), 30 multipliers, timing met at +0.116 ns.** The +8 M9K is
exactly what was budgeted. What is left over has to cover the collider (3), the metatile fetcher
(2), the sorter and the optional scaler; if it gets tight the lever is the audio queues, which are
18 M9K and sized at 1.4 frames.

### The verification sweep, and what it cost (2026-09-30)

After the T9 chain and underrun guard went in, a full sweep of the negative controls had stopped
fitting in any single run. The cause was not the number of controls but the cost of each one: a
mutant caught by the **first** check still simulated all 3,100 frames, because the bench recorded
failures and carried on to the end.

| change | effect |
|---|---|
| `+failfast` on mutant runs only | an early-caught control went ~5 min → **12.5 s** |
| chain/ring/guard tests moved ahead of the starve and queue-wrap sections | worst control 4m51 → **41 s** |
| `--mutants-only` | drops six minutes of directed benches per slice |
| `--slice N/M`, name filter | a sweep that fit in no run completes in bounded chunks |

The directed run deliberately does **not** fail fast, so a real breakage still reports every failure
at once rather than only its first symptom.

**Result: all 55 distinct controls exercised, all caught, none missed and none stale.** That was
checked by name across the slice logs rather than inferred from "every slice passed", which does not
by itself prove every control ran — the first attempt at that check silently missed five definitions
through a sloppy pattern.

**What was deliberately not done** is the obvious split, a fast bench for the controls and a slow one
run once. Most of the long sections carry controls of their own: the deep-queue gap catches the
queue-sizing and burst-length mutants, the starves catch the release ones. Running controls against a
fast half would have bought speed by deleting coverage. Measured honestly — extracting the expensive
scenarios into their own bench — it came to about 30% on a third of the controls, because those are
slow for a legitimate reason: proving an 800-sample gap means simulating 800 samples.

**Two bugs fell out of the work, both in things that looked fine.** The queue-wrap test asserted on
the *cumulative* underrun counter, so it passed because of where it sat in the file rather than what
it measured — the tests that deliberately starve a ring ran after it. It now measures a delta. And
the seam control needed re-aiming three times; each earlier target turned out to be a **dead
assignment in the RTL** — a source offset the next visit recomputes, then a segment-base register the
burst never reads again. The controls are mapping which writes actually do anything.

### Two things only the fitter could say (2026-09-28)

The job walker and the voice cap both passed their benches and both broke the build, in ways no
simulation can see. Recording them because the shape recurs.

**The walker stopped the core fitting at all.** 48,220 combinational nodes in a device with 15,408.
The cause was one line: the scratch RAM's engine port wrote at `eng_a` and read at a *muxed*
address, and since the SNES port already reads and writes, that asks for a third address line an
M9K has not got. Quartus answers by building all 2 KB of scratch out of logic. `stage` was fine
because it reads and writes the same address. The fix is to share one address on that port, which
costs nothing, because `eng_we` is never asserted while the walker is reading -- the invariant the
walker's own comment already relied on. This was committed and sat in the tree unnoticed, because
nothing had synthesised since the staging widening.

**The voice cap missed timing at -0.465 ns.** The count of playing voices was written the obvious
way, `for (i...) if (f_play[i]) count = count + 1`, which reads like a popcount and synthesises to
sixteen 5-bit adders in series: 10.8 ns, and every failing path in the report ran `f_play[*]` to
that adder chain. Four groups of four, summed pairwise and registered, is three levels.

Fit after both: **7,083 LE (46%), 62% of memory bits, 30 multipliers, timing met at +0.132 ns.**

The lesson is the same one T5 and T8 each taught in their own way: the benches prove behaviour, and
the fitter and the timing analyser are the only things that will tell you the RTL is buildable. The
build script refusing to pack a core on a fit or timing failure is what caught both of these.

