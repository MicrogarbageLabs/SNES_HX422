# HX-422 bring-up

Two cores share the `/sd2snes/fpga_hx422.bi3` slot:

| Core | Build | What it is | Test ROM |
|---|---|---|---|
| **lean (rev 0.2)**, the default | `.\tools\build-fpga.ps1` | Minimal core: fixed 8 MB HiROM-style map, SNES writes above 512 KB. 928 LE. See [lean-core-architecture.md](lean-core-architecture.md). | `hx422_memtest.sfc` |
| ref (rev 0.1) | `.\tools\build-fpga.ps1 -Core ref` | Stock sd2snes_base plus a signature window. The known-good fallback. | `hx422_probe.sfc` |

The lean core maps the reset vector from PSRAM `0x00FFFC`, so it needs **HiROM-layout** ROMs. The
LoROM probe ROM works only on the ref core, and the memtest only on the lean core.

## Running everything: the test menu

`hx422_menu.sfc` runs every test ROM from one list, for a validation pass. Put it in the same folder
as the other ROMs and load it from the FXPak's menu.

| Button | What it does |
|---|---|
| Up / Down, Left / Right | choose a test; a page at a time |
| A or Start | run it |
| B / Y | mark it passed / failed, and move to the next |
| X | clear its mark |
| L+R+Select | clear every mark |

The bottom of the screen says what to look for. In a test, press the console's **RESET** to come back
to the list; the cursor and the marks are kept. T4 tests that button, so its first RESET restarts it
and the second comes back. Hold RESET for the FXPak's own menu, as usual.

- **How it works:** `hx_chain` loads the chosen ROM over PSRAM 0 and jumps through its RESET vector.
  A session at `$7F:FFC0` (WRAM survives RESET) tells `hx_init` it was started from the menu. With no
  session, nothing changes: a ROM loaded directly behaves as it always did.
- **The APU:** a jump doesn't reset it, and `hx_apu_init` needs the SPC at its boot ROM. The menu never
  starts it, and the way back is a real RESET, so each test finds it as after power-on.
- **A backdrop stuck on a colour** means the load itself failed: red, no answer from the ARM; magenta,
  the ARM reported an error. There's no ROM left to return to, so hold RESET.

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
so this works even while PSRAM is gone. Since 2026-10-22 the first two (dark blue, black) are
**off unless the ROM sets `hx_rel_show = 1`** after `hx_init`: in a game they flashed on every
release with the screen up (an FMV start flashed blue twice), and each cost up to two frames'
wait for a vblank. The two halt colours always show.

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
can show it on a `PATH` line. (Since firmware 2026-10-19 the echo has its own field, `$2B4A`, not the
name's; see [file-api.md](file-api.md).)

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

`.\snes\build-rom.ps1 -Project t6_arbiter` builds `hx422_t6.sfc` and `t6data.bin` (64 KB).

1. Copy `build\sd\sd2snes\fpga_hx422.bi3` (rev 0.10) into `/sd2snes/`. Firmware unchanged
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

## Running G0, the second bus (lean core rev 0.20, `lean-audio` branch)

> **Core rev 0.27 removed the SNES window** (see `lean-audio-architecture.md`, "No SNES window").
> `hx422_g0.sfc` reads through it, so it now stops with `NEEDS CORE 0 20-0 26 WINDOW` on 0.27 and
> later. Rerun it only on a 0.20-0.26 core.

The lean-audio design (`lean-audio-architecture.md`) puts the music rings on the cart's second
memory bus: a 512 KB, 8-bit, 45 ns SRAM on `RAM_ADDR/RAM_DATA/RAM_WE/RAM_OE`, which stock's base
core never drives and the GSU core uses for save RAM. G0 proves it is there, holds data, and
measures its speed.

**Build:** `.\tools\build-fpga.ps1` (rev 0.20: 1,915 LE, 0 multipliers, +0.146 ns) and
`.\snes\build-rom.ps1 -Project g0_sram2`. Copy `build\sd\sd2snes\fpga_hx422.bi3` to
`/sd2snes/` and `build\sd\hx422\hx422_g0.sfc` anywhere. **Keep the card's current
`fpga_hx422.bi3`:** it is `main`'s T9 core, and this one replaces it. No firmware change is
needed. Any HX-422 firmware loads the core for a `$31/$E3` ROM, and G0 talks to no ARM.

**The hardware:** `fpga/hx422_lean/hx_sram2.v`.
- **The 8 KB window** at `$3F:6000-7FFF` (and `$BF`) shows page `$3C73` (0-63) of the SRAM.
  It is wired straight to the pins, as the GSU core wires its save RAM.
- **The self-test** at `$3C70-$3C7F` walks all 512 KB: write, then verify, or verify only. It
  runs one of four patterns, each optionally inverted, at an access length of 3-15 clocks. It
  reports:
  - the first failing address, with the expected byte and the byte read;
  - a saturating error count;
  - a run counter, so a test can show the instrument moved.
- **Bench:** `tb/hx_sram2_tb.v` uses an SRAM model that enforces access time and write
  timing, and returns definite wrong bytes rather than X. Its 10 negative controls are in
  `run-tb.sh`.

**What the screen shows** (backdrop blue while running, green PASS, red FAIL):

| Row | Meaning |
|---|---|
| WINDOW PAGE 0 / 63 | every byte of one page through the window; the number is the error count |
| PAGES SPARSE | 15 offsets in all 64 pages, all written before any is read: a stuck page bit aliases |
| SELFTEST TO WINDOW | the self-test writes its address hash, and the CPU reads it back. `8000` plus a count means the run itself failed |
| WINDOW TO SELFTEST | the CPU spoils one byte (page 37, `$1234` = SRAM `$4B234`), and a verify-only run must report exactly it. The number is a bit mask: 1 clean run failed, 2 not detected, 4 count not 1, 8 wrong address, 16 wrong byte |
| L7 ... L3 | the sweep: OK, or the worse error count of plain and inverted for HASH / LFSR / CHKR (`$55/$AA`) / WALK (walking one) |
| FASTEST CLEAN LEN | the shortest length with every pattern clean (and all longer ones clean too) |
| AT LEN | where the next-shorter length first broke: address, expected, got |
| RUNS COUNTED | the core's run counter delta against the runs the ROM made; they must match |

**G0 PASS** needs every window row OK, all of L7 clean (stock's GSU timing), and the run
counter to match.

**Reading the sweep:**
- **The number to bring back is FASTEST CLEAN.** The mixer budget assumed 5 clocks an access;
  the bench's datasheet model says 6.
- A length that fails only some patterns is marginal, not broken. Treat the next length up as
  the floor.
- Failures that start on the CHKR or WALK rows first point at the data lines. Failures on
  HASH alone at a long length point at an address line.

**G0 PASSED ON THE CART 2026-10-08** (core rev 0.20, `hx422_g0.sfc`, FXPak Pro):
- every window row clean, L7 clean, run counter matched;
- **FASTEST CLEAN LEN = 4**, with L3 failing.

That's faster than the bench's datasheet model, which put the floor at 6. At 4 clocks the read
is sampled 41.7 ns after the address and WE is low for only 20.8 ns, so this chip has margin
over its 45 ns rating.

**Operating point: 5 clocks per access, one clock above the measured floor.** Measured once,
at room temperature, on one cart, so the margin is kept. That gives 10 clocks per 16-bit
sample, exactly what the mixer budget assumed. The length stays a register: if another cart or
a hot room disagrees, the fix is a write, not a rebuild.


## Running G1, SD to the second bus (lean core rev 0.21 + firmware `20261008145343`)

> `hx422_g1.sfc` checks through the SNES window, so like G0 it refuses to run on core 0.27 and
> later (`NEEDS CORE 0 21-0 26 WINDOW`). G3's ring check now covers the same ground with the
> checksum engine.

G1 proves the path every audio byte will take. The ARM reads a file with the stock SD offload,
aimed at a new target, 3, which lands on the second bus and never touches PSRAM. So there is no
release: the 65816 keeps running from PSRAM throughout.

**What changed:**
- **Firmware:** op 9 `LOAD2`. It uses the same block as `LOAD` (+4 file offset, +8 second-bus
  address, +11 length, +32 path), but goes by the sequence byte like `PING`, with no BUSY/DONE.
  Exact length: the first and last sectors may be partial, using T3's `READ` loop. Status `$06`
  means the span runs past the bus's 512 KB. Stock's `fpga_sddma()` already passes `tgt & 3`, so
  the SD driver is untouched.
- **Core:**
  - `mcu_cmd` advances the MCU address for target 3, as it does for 0.
  - `main.v` hands target 3 to `hx_sram2`, which gives it the pins with stock's PSRAM write timing.
  - New instruments at `$3C80`: bytes written (`+0..2`, write `+0` to clear), blocks (`+3`), and
    the last address written (`+4..6`).
  - While a block runs, the SD DMA owns the bus. That's a G1-level seize, replaced by the
    arbiter when the mixer arrives.
  - Fit: 2,022 LE, 0 multipliers, +0.143 ns.
- **Bench:** `tb/hx_sram2_tb.v` drives a block with `sd_dma.v`'s own nibble timing into the
  timing-enforcing SRAM model: byte-exact, guards intact, no violations. 3 new negative controls.

**Build:**

    .\tools\build-fpga.ps1
    $env:TMP=$env:TEMP='C:\mgtmp'; & C:\msys64\usr\bin\bash.exe firmware/build-firmware.sh
    .\snes\build-rom.ps1 -Project g1_sdload

The firmware build needs `git submodule update --init` once in this worktree, and
`build\firmware\verilog\sd2snes_mini\fpga_mini.bi3`. The main checkout's copy is the same file.

**Card:**
- `firmware.stm` and `fpga_hx422.bi3` go in `/sd2snes/`. This **is** a reflash: it replaces
  `main`'s T9 firmware.
- `hx422_g1.sfc` and `g1data.bin` (512 KB) go together in one folder: paths resolve beside the
  ROM.

**What the screen shows** (backdrop blue while running, green PASS, red FAIL):

| Row | Meaning |
|---|---|
| PING | the command window answers |
| WHOLE FILE | `LOAD2` of all 512 KB to second-bus 0: the status byte |
| SD BYTES | the core's own count must be exactly 524,288, with the last address `$7FFFF`. Shown in units of 256 (`0800`) |
| TIME US / KB S | how long the 512 KB took, and the rate. **Bring this number back**: two 44.1 kHz stereo streams need 353 KB/s |
| PSRAM DURING | 64-byte slices of a PSRAM pattern check the CPU ran *while* the card was read (hex, must be non-zero), and the misses (must be 0). The first cart run counted whole 16 KB passes, and the load finished before one did, so it failed on a correct load |
| VERIFY DENSE / SPARSE | pages 0 and 63 byte by byte, and 15 offsets in all 64 pages, against the file |
| UNALIGNED | 3,001 bytes from file offset 1000 (mid-sector) to `$23456`, crossing into window page `$12`. The number counts wrong bytes; `8000` status, `4000` count, `2000` last address |
| GUARDS | 64 bytes of `$EE` either side must survive |
| RANGE | a load past the end of the bus is refused with `$06` and writes nothing |
| MISSING FILE | `$44`, FatFs "no file" |
| PSRAM AFTER | the whole 16 KB pattern intact afterwards |

**G1 PASSED ON THE CART 2026-10-08** (core rev 0.21, firmware `20261008145343`, `hx422_g1.sfc`
build 1008 1514):
- every row clean;
- 512 KB landed byte-exact on the second bus while the CPU checked PSRAM from code running in
  PSRAM, with no misses;
- the unaligned page-crossing load hit exactly its 3,001 bytes, with the guards intact;
- the range and missing-file errors were reported correctly.

The first run failed only PSRAM DURING. That was an instrument too coarse for a load this fast
(whole 16 KB check passes); counting 64-byte slices fixed it.

## Running G2, the serial mixer (lean core rev 0.22, firmware `20261008145343`)

G2 is the mixer and the DAC stage, playing from the second bus. The firmware is unchanged from G1;
only the core and the ROM are new.

**What changed in the core:**
- **`hx_mix.v`**, 16 voices and **one** 18x18 multiplier:
  - interpolation is four multiply-accumulates against a 256-phase Catmull-Rom weight table (one
    block RAM, symmetric, read twice);
  - gains and master volume go through the same multiplier, and the master ramps, which is
    the fade-in;
  - voice state lives in one dual-port RAM that the 65816 can read back, for positions and lip
    sync;
  - bit-exact to `ref/mix_ref.c`, the specification.
- **`hx_dac.v`**, main's T7 stage minus the test tone, its registers and all four of its
  multipliers: shifts and registers only.
- **`hx_sram2.v`**, now one access machine for three clients:
  - SD DMA, through a 4-entry FIFO, because the stock SD engine can't wait;
  - the mixer;
  - the G0 self-test.

  WE now comes from a register. The bench caught a zero-width write strobe in the
  combinational version.
- **Fit:**

  | | LE | M9K | 18x18 |
  |---|---:|---:|---:|
  | whole core | 3,703 | 15 | 1 |
  | `hx_mix` | 1,210 | 3 | 1 |
  | `hx_dac` | 270 | 0 | 0 |
  | `hx_sram2` | 564 | 0 | 0 |

  Timing +0.123 ns. `main`'s T8 audio block was 4,548 LE with 26 multipliers, and its DAC stage
  had 4 more.

**Registers, `$3C90-$3C9F`:**

| | |
|---|---|
| `+0` | voice word address `{voice, word}` |
| `+1..4` | data (writing `+4` stores the word and steps the address) |
| `+5/+6` | keyon (R: active mask) |
| `+7/+8` | keyoff |
| `+9` | enable |
| `+A/+B` | master target (256 = unity) |
| `+C` | overruns |
| `+D/+E` | last pass in clocks |
| `+F` | pass counter |

The voice word layout is in `hx_mix.v` and `ref/mix_ref.c`.

**Bench:**
- `tb/hx_mix_tb.v` runs the mixer through the real bus controller and the timing-enforcing SRAM
  model, against `mix_ref.c`, on two scenes.
  - Scene 2 covers 16 voices: 8/16-bit, stereo pairs, steps 0.5x to 3.875x, loops, ends,
    keyoff, retrigger, keyon+keyoff in one frame, a bend, a pan change, the master ramp, and
    full-scale alternating samples.
  - Bit-exact. Its longest pass is 992 of 2,048 clocks, at the model's pessimistic 6-clock
    access.
- `tb/hx_dac_tb.v` decodes the I2S line the way the DAC does.
- 42 + 3 negative controls, all caught. One first exposed a scene gap: no loop ever wrapped at
  a non-zero loop start. The scene now does.

**Build:**

    .\tools\build-fpga.ps1
    .\snes\build-rom.ps1 -Project g2_mix

**Card:**
- Copy `fpga_hx422.bi3` to `/sd2snes/`.
- Copy `hx422_g2.sfc` and `g2sfx.bin` (143 KB) to one folder.
- **Rerun G0 and G1 on this core as well**: the self-test and the SD path both moved onto the
  shared access machine.

**The sound board:**

| Button | Sound | Proves |
|---|---|---|
| A | pluck, 16-bit 22.05 kHz, 440 Hz | 16-bit fetch, resampling up |
| B | blip, 8-bit 11.025 kHz, 880 Hz square | 8-bit samples |
| X | noise burst, 8-bit 8 kHz | low rates |
| Y | stereo pair on/off: 330 Hz **left only**, 440 Hz **right only** | the stereo frame stride, and the wiring |
| L / R (hold) | a looping 440 Hz tone bending down / up | loops, and a step write is a bend |
| SELECT | ten plucks at ten pitches | load: watch PASS CLK and OVERRUNS |
| START | master 256 <-> 64 | the ramp: a fade, not a step |

**Readouts:**

| Row | Meaning |
|---|---|
| PASS CLK | clocks the last pass took (of 2,048) |
| PEAK CLK | the longest seen |
| OVERRUNS | passes that ran out of time; must stay `00` |
| ACTIVE | the active-voice mask |
| PASSES | the pass counter; must keep moving |
| SD FIFO | bit 7 must be 0 |
| V0 POS | voice 0's next frame index, which is what lip sync will read |

**G2 PASS needs:**
- every sound correct by ear, with Y's two notes one in each speaker and START a smooth fade;
- OVERRUNS `00` and PEAK CLK under `0800` after SELECT;
- PASSES moving;
- the SD FIFO showing no overflow.

**G2 on the cart 2026-10-08 (core rev 0.22, ROM build 1008 1553):**
- every sound plays;
- OVERRUNS `00`;
- **PEAK CLK `03E1` = 993 clocks** with ten plucks and the rest, against the bench's 992 for its
  busy scene.

The bend was hard to hear. The first ROM moved the step by 200 a frame, about 5 semitones a
second from 440 Hz. Build 1008 1608 bends by 1/64 a frame, about an octave a second either way,
and adds a BEND row:
- the step the ROM wrote (`XX XXXX`);
- the step the mixer's RAM holds, read back (`XX XX XX`).

If the two agree and move while L or R is held but the pitch doesn't, the fault is in the
mixer. If they don't move, it's the ROM.

## Running G3, one stream end to end (lean core rev 0.27, firmware `20261009104502`)

**G3 PASSED 2026-10-09** (core rev 0.27, firmware `20261009104502`, `hx422_g3.sfc` build
`1009 1111`): the song plays through the seam, and the R ring check compares all 64 KB of the ring
with a fresh copy of the file and finds **BAD 0000, MAP 0000 0000**.

G3 plays a plain WAV from the card: a resident head, then a ring the ARM keeps topped up, with
the intro→loop seam crossed by the ARM. The mixer reads the head, then the ring, guarded by the
lane's write index.

**How it got there** (the sections below describe the first build, rev 0.23; these changed it):
- **Refills moved off SD DMA** (core rev 0.24). The first build refilled with SD target 3. Its
  partial-sector path corrupted the ring at unaligned offsets, and the goal is plain WAV files
  with nothing aligned. Now each refill is an `f_read` into the ARM's 4 KB buffer and one SPI
  burst: `$CC`, a 3-byte second-bus address, then the bytes, into the same write FIFO as SD DMA.
  LOAD2 has the same buffered mode (`+20` bit 0 = 1).
- **Op 13 WAVINFO** returns a WAV's data chunk (`+4` offset, `+24` size) and format (`+8` rate,
  `+20` frame bytes, `+21` channels, `+22` bits). SOPEN's `+4` and `+24` are now **frames** into
  the data chunk, and `+20` = 0 takes the frame size from the WAV.
- **A new ROM starts clean.** The firmware's `hx422_game_start()` (from `memory.c` `init()`)
  closes lanes and files and forgets the command sequence, and `hx_init` keys all voices off.
  Without that, the last ROM's stream kept refilling under the next one.
- **No SNES window** (core rev 0.27). The ring check reads the second bus through the checksum
  engine (`snes/hxrt/b2sum.h`): it sums each 2 KB chunk of the ring and of the reference copy, and
  compares bytes only where the sums differ.
- **The "stale bytes at slot 0" were the check's own bug.** For several runs R reported ~1,088
  bad bytes starting at ring slot 0 after every wrap. The chunks start at W − 16,384, so one of
  them always straddles the ring's end, and the check read straight on past `$1FFFF` instead of
  wrapping to the ring's start. The giveaway was ring bytes `50 57 5E 65`, which appear nowhere in
  the song: they are G3B's test pattern, which G3B had written at `$20000`, just past the ring.
  The ring was right all along. Fixed in build `1009 1111`.
- **An 816-tcc trap found on the way:** `CONSTANT_U32 + u16_variable` (e.g. `CHECK_BASE + b`) is
  truncated to 16 bits, with the warning "large integer implicitly truncated". The R check's byte
  rows read address 0 because of it. Put the constant in a `u32` variable first, and treat that
  warning as an error.

**G3B** (`hx422_g3b.sfc`, `snes/g3b_burst`) tests the burst path alone, with no FatFs and no
stream. Firmware op 14 SBURST sends a known pattern (byte `i` = seed + 7i + (i >> 8)) to any
address, and the ROM checks every byte with the checksum engine. Rows: T0 sums against the ROM's
own, T1 one 4 KB burst at the ring's start, T2 956 bytes to the ring's end then 4 KB at its
start, T3 a 4-byte burst, T4 sixteen 4 KB bursts back to back, T5 a burst while a mixer voice
plays. Every row must read BAD `0000`. **Passed** on core 0.27.

**What changed:**

- **Mixer (`hx_mix.v`), stream voices** (W0 bit 27, lane bit 28):
  - Frame `i` comes from the head (W0 base, W1 length) until the head has been left. That's a
    stored bit, because the 20-bit index wraps after ~24 s at 44.1 kHz.
  - After that it comes from `ring_base + ((i & mask) << sh)` (W5).
  - The guard is a distance, `(wr - i) mod 2^20`. When the ring is empty the voice shifts in
    silence and **holds its place**, counting an underrun.
  - Two lanes: `$3CA0` (lane 0) and `$3CA8` (lane 1).
    - Write index `+0..2`: low bytes latched; writing `+2` publishes it.
    - Read index `+3..5`.
    - Underruns `+6`.
- **SPI (`mcu_cmd.v`):**
  - `$C4|lane` + 3 bytes publishes a write index.
  - `$C8|lane` reads the read index back, latched on the command byte so it can't tear.
- **Firmware, three ops that go by the sequence byte, with no release:**
  - **10 SOPEN** (`+19` lane, path, `+4` file offset where the ring starts, `+8` ring base,
    `+11` ring bytes, a power of two, `+20` frame bytes, `+24` loop offset or `$FFFFFFFF`).
    It returns with the ring full.
  - **11 SCLOSE.**
  - **12 SPAUSE** (bring-up: hold a lane's refills for `+11` ms).
  - **The stream service:** each pass of the in-game loop it refills a lane once 16 KB is free,
    splits each read at the ring's end and the file's, seeks to the loop at end of file, and
    publishes the new write index.
  - **Read-index trust:** the ARM keeps its own unwrapped read position. It only accepts a
    forward move no larger than it has written, and ignores the lane's stale value from before
    the open until the mixer reports a new one.
  - **Status mirror:** at `$2B70` (lane 0) and `$2B80` (lane 1): refills, write and read
    index, flags (1 open, 2 at end of file, 4 paused), and the last FatFs error.
- **Fit:** 4,331 LE, 1 multiplier, setup slack +1.843 ns. The mixer is 1,704 LE with streams.
  - **Tried `OPTIMIZATION_MODE BALANCED`:** 4,182 LE, but setup slack fell to +0.178 ns, so
    the stock `AGGRESSIVE PERFORMANCE` stays.
  - **Why the growth:** most of the mixer's increase over G2 is the fitter retiming and
    duplicating `mx_addr`, `mixl`, `mixr` and the taps to buy that 1.8 ns.

**Bench:**
- Scene 3 co-simulates the mixer against `mix_ref.c`, which also plays the ARM:
  - lane 0 is a stereo pair at 3× with a 300-frame head and a 512-frame ring;
  - lane 1 is a mono prepared stream;
  - the ARM copies file frames into each ring as it frees, wraps at the loop point, and
    publishes lane 0 through the 65816's registers and lane 1 through the MCU port;
  - lane 0's card stalls for 180 frames.
- Bit-exact: every frame, the final underrun counts, both read indices, and voice 0's
  past-head bit.
- `tb/hx_mcu_tb.v` drives the SPI commands at `mcu_cmd`'s byte interface and moves the read
  index mid-read to prove it doesn't tear.
- 8 stream + 2 SPI negative controls; all 55 caught.

**Build:**

    .\tools\build-fpga.ps1
    $env:TMP=$env:TEMP='C:\mgtmp'; & C:\msys64\usr\bin\bash.exe firmware/build-firmware.sh
    .\snes\build-rom.ps1 -Project g3_stream

**Card:**
- `firmware.stm` and `fpga_hx422.bi3` go in `/sd2snes/`. **This is a reflash.**
- `hx422_g3.sfc` and `g3song.wav` (1,058,444 bytes: a 44-byte header, then 6 s of 44.1 kHz
  16-bit stereo) go in one folder. **Use the `g3song.wav` from this build:** the ring check
  compares against the card's copy, but row 6's numbers are only meaningful against this one.

**What you should hear:**
- **The intro:** a rising arpeggio for 2 s.
- **The loop:** 4 s, melody in the **right** speaker and bass in the **left**, repeating with
  no gap and no click at the seam.

| Button | Does | Expect |
|---|---|---|
| A | restart from the head | the intro starts at once: the head covers the open and seek |
| Y | prepared start | a moment's pause while the ring fills, then the intro from its first note |
| X | the card stalls 300 ms | **no audible change**; MIX UND unchanged. The ring (371 ms) covers it |
| B | the card stalls 1 s | ~0.6 s of silence after ~0.37 s; MIX UND climbs; then the music **resumes where it stopped**, not skipped ahead |
| START | stop | silence; ARM FLAGS `00` |
| SELECT | SD traffic test: the head loops as an ordinary sound while the ROM fires a 16 KB card read every 6 frames | clean audio: card activity doesn't disturb the bus or the mixer |
| R | ring check (within ~20 s of a restart; the frame index wraps at 2^20) | row 9 **BAD `0000`**, AT `0FFFFF`; row 19 MAP `0000 0000`, AGAIN `0000`. Press A to play again |
| L | hold the readouts | the screen freezes |

**R's rows** (only meaningful if BAD isn't `0000`):
- **9:** bytes checked (`0100` = 64 KB), bad bytes, the first bad stream frame.
- **14:** the ring's and the file's 4 bytes at that frame.
- **19:** one bit per 2 KB chunk with a bad byte; AGAIN re-checks chunk 0 (a different count means
  the reads aren't stable).
- **6-8:** the last burst the ARM sent to ring slot 0 (`$2B80`): its first 4 bytes and file
  offset, what the ring and the file hold there now, its stream frame F, the lane's write index W,
  the refill it was in N, and the lane's refill count now C. N > C means the record is from an
  earlier run.

**Readouts:** MIX WR/RD/UND and BUFFERED (WR-RD frames, near `4000` when full) are the mixer's
side; ARM REFILLS/WR/RD/FLAGS are the ARM's. In steady play:
- **REFILLS** counts up;
- **MIX WR = ARM WR**;
- **ARM RD** tracks MIX RD within a refill;
- **LAST OP** is `00`;
- **OVR** stays `00`.

## Running G4, everything at once (lean core rev 0.30, firmware `20261010103122`)

**G4 PASSED 2026-10-10** (core rev 0.30, firmware `20261010103122`, `hx422_g4.sfc`): music
(lane 0, head + ring), the voice line (lane 1), the SFX storm over twelve voices, the APU tone,
and 256 KB asset loads into PSRAM repeated every 2 s, all together:
- **No underruns:** music, voice and SFX all at `00`.
- **LOAD:** OK counts every load, BAD `0000`.
- **BANK:** BAD `0000`, so the stream refills never wrote outside their rings.
- **OVR:** `00` through the storm.
- **MOUTH:** in step with the syllables, from the stream position alone.

One fix on the way: the first G4 run showed the voice's UND at FF after each line. At the end of
a line with no loop, the ARM stopped writing and the mixer counted every fetch from the empty ring
until the key-off; the counter saturates and never clears. Firmware `20261010103122` drains a
finished line into silence instead (see the architecture doc, "End of a line").

## Running F1, the staging copier (lean core rev 0.31)

**Retired at rev 0.37 (2026-10-22):** the copier is gone from the core and the F1 ROM from the
build; both FMV modes read the stream port ([fmv-2layer.md](fmv-2layer.md)). Kept as history.

**Status: PASSED on the cart 2026-10-12** (ROM build 1012 1712, core rev 0.31). F1 is the FMV player's data path: the
copier (`fpga/hx422_lean/hx_stage.v`) reads one fixed 8,704-byte block from PSRAM into a DMA
window, `$30:6000-7FFF` + `$31:6000-61FF`. The 65816 writes the next part's source address
(`$3C10-$3C12`; the high byte starts it) after its DMA has used the window. The copier never
writes PSRAM and the window is read-only from the SNES. It takes the PSRAM bus for each access
(as the T5 engine did), so the 65816 must be off PSRAM while it runs: the player runs from WRAM.

Core rev 0.31: 5,127 LE (copier ~300, of which ~190 is the window's read mux), 15 of 56 M9K (the
window is 9), setup slack +1.23 ns. Bench: `hx_stage` directed test plus 14 negative controls.

**Build:**

```powershell
.\tools\build-fpga.ps1                        # -> build\sd\sd2snes\fpga_hx422.bi3 (rev 0.31)
.\snes\build-rom.ps1 -Project f1_stage        # -> hx422_f1.sfc + f1data.bin (256 KB)
```

Copy `fpga_hx422.bi3` to `/sd2snes/` and `hx422_f1.sfc` + `f1data.bin` to `/hx422/`.

**What it shows** (phase colours: red seed, green single copies, yellow the long loop, magenta
VRAM, orange with the card, cyan verdict, black done):

| Row | Means | Pass |
|---|---|---|
| `COPY US` | one copy, in microseconds (hex), parked in WRAM | about `01F4` (500 us) or less |
| `COPY A / B / A AGAIN ERRS` | every window byte after each copy; A sits at `$40:FE00` (the ring's banks) and crosses a 64 KB step | `0000`, OK |
| `ROUNDS`, `DATA ROM ERRS`, `STUCK` | 600 copies alternating A/B, every 8th byte checked twice, with a ROM checksum between (the error count is 16-bit and can wrap) | `0258`, `0000 0000`, `0000` |
| `VBL BAD`, `FREE BAD` (rows 20, 21) | bad A rounds, bad B rounds, rounds whose two checks disagreed; first 300 copies wait for vblank, the rest don't | `0000 0000 0000` |
| row 14 (no label) | only on a failure: round, offset, got, want, two re-reads, source (0 = A), the other source's byte there | blank |
| `VRAM ERRS` | the window DMA'd into VRAM (8,192 B from bank `$30`, 512 B from `$31`) and read back | `0000`; on a mismatch row 13 shows word, got, want |
| `LOAD` | a 256 KB `f1data.bin` read into PSRAM while the release stub copies over and over | `0000` |
| `COPIES RETRIES` | how many copies ran during the read, and how many PSRAM reads the SD DMA interrupted | copies well above 1, retries non-zero |
| `WINDOW ERRS`, `FILE ERRS` | the window after all that, and the file spot-checked | `0000`, `0000` |

`F1 PASS` at the bottom means every row passed.

**Cart results (2026-10-12):** `COPY US 01D7` (471 us for 8,704 B), every error row `0000`, and
`COPIES RETRIES 0021 E1`: 33 copies ran during the 256 KB read and the SD DMA interrupted 225
PSRAM reads, all retried cleanly. The first runs failed only on the test ROM: a `?:` choosing
between two 24-bit sources compiled to 16 bits (816-tcc), so phase 3 copied from bank `$00`; and
the VRAM readback discarded half a word, so it read one word late.

## Running F2, the FMV player (lean core rev 0.33, firmware 20261013134518+)

**Status: PASSES on the cart** (2026-10-13, ring on the second bus, rev 0.33: all 600 frames, SKIPPED 0,
UND 0, sound in sync, no flicker). A real movie encoded with `tools\encode-fmv.ps1` plays too
(Big Buck Bunny, 2026-10-13). Tagged `fmv-player`. `hx_fmv_play("fmv.hxv")`
(snes/hxaudio/hx_fmv.c) reads the clip's header and maps into PSRAM ($40:0000), sets the PPU up, cues the
soundtrack on the music lane, and hands over to the frame loop in `snes/hxrt/fmv.asm`, which runs from WRAM
($7F:0000) for the whole clip as one long release. The ARM's op 16 (FMV) keeps a 13-record ring (0.65 s) on
the **second bus** at $28000 filled by SD DMA (target 3), and tops the music lane up between records. The
ring covers the voice ring and the SFX bank: the player stops the voice line and every effect and empties
the bank, and the game reloads its sounds after the clip. Each SNES frame the loop:

1. polls the H+V timer at line 212 (I is set, NMI off), force-blanks, tells the ARM how many records it has
   consumed, and if a part is armed and its copy has finished, fires one DMA: tiles, map high bytes, and
   for part 2 the palette, then the flip (BG1SC, BG12NBA);
2. starts the copy of the next part ($3C15 = 1: the copier reads the second bus), once its record is in
   (until rev 0.37: the 200 mode now reads the ring through the stream port, as 192hq does)
   the ring;
3. unblanks in line 12's hblank, whenever the DMA ended, since the lines above the picture are black-tile
   rows that would show the frame's colour 0;
4. arms the next window. Part 2 waits until the music voice has played the frame's due time (frame 0
   waits for a full ring, then keys the music on with the flip). A record that falls two frames behind
   the sound is skipped, two at a time so the buffers keep alternating;
5. reads START, which ends the clip.

The side columns (x 0-7, 248-255) are forced black by the colour window: a black tile is colour 0, which
shows the backdrop, the frame's own CGRAM 0.

**What the cart taught (2026-10-13).**
- **The top-quarter flicker was TIMEUP, not noise.** The loop polls `$4211` tightly, and the flag stays
  raised a few cycles after it fires: the poll's first read could clear it just before it was raised again.
  The loop then came back at line ~13 to a set flag and opened a second window inside the picture; its DMA
  ended near line 66 and the picture came on at ~70 (ENDV `0042`, UB MAX `0046`). Now a window only opens at
  lines 212-261 (anything else counts in STALE and is skipped), and `$4211` is read again as the window opens.
- **SD DMA into PSRAM does show on the video:** `ex_music` with Y held (256 KB SD DMAs into PSRAM) flickers,
  with X held (the same into the second bus) it doesn't, and ordinary 65816 execution from PSRAM is clean.
  So the ring lives on the second bus and the copier reads it there (rev 0.32), with two windows (rev 0.33).
  The in-FMV experiments that seemed to blame the copier and the SD reads were confounded by the TIMEUP bug;
  the SD pin-drive and read-delay changes they prompted are gone.
- A console reset during a clip now leaves the FMV op at once, so a long press reaches the menu.
- Two 816-tcc traps also bit:
`loop != HX_NO_LOOP && ...` compiled inverted (every no-loop music load failed with `06`), and
`u32 = 0x400000UL + u16` dropped the bank (the static maps came from bank $00). Both are now two statements.

**Test clip:** `tools/hx422_fmvsync.c` makes a 30 s FMV2 clip (frame counter, a moving bar through all
three thirds, a palette per tile row, and a white flash with a 1 kHz beep every second), packed with
`hx422_fmvpack`. 30 s also crosses the mixer's 20-bit index wrap (23.8 s).

```powershell
gcc -std=c11 -O2 tools/hx422_fmvsync.c -o build/hx422_fmvsync.exe -lm
gcc -std=c11 -O2 tools/hx422_fmvpack.c -o build/hx422_fmvpack.exe
build\hx422_fmvsync.exe build\fmvsync.fmv 600
build\hx422_fmvpack.exe build\fmvsync.fmv build\sd\hx422\fmv.hxv
.\snes\build-rom.ps1 -Project ex_fmv           # -> hx422_exfmv.sfc
```

Copy `firmware.stm` + `firmware.img` + `fpga_hx422.bi3` to `/sd2snes/` (op 16 writing the second
bus, core rev 0.33), and
`hx422_exfmv.sfc` + `fmv.hxv` to `/hx422/`.

**A real movie, in one command:** `.\tools\encode-fmv.ps1 movie.mp4` writes `build\sd\hx422\fmv.hxv`
(`-Seconds 30` for the first 30 s, `-Out x.hxv` for another name, `-Keep` to keep the FMV2 intermediate).
It runs the HX-421 encoder unchanged (`..\SNES_HX_421`, branch `fmv-height-option`, at `-Fps 20 -Height 200`)
and then `hx422_fmvpack`, building both tools when they're missing or stale. ffmpeg comes from PATH,
`tools\ffmpeg.exe`, or MSYS2 (`C:\msys64\mingw64\bin`). The HX-421 encoder's own closing "play:/pack:"
lines are about HX-421 and can be ignored.

**What to watch:** the counter runs 0000-0599 with no jumps or repeats, the bar moves smoothly and never
shows a step between thirds, its colour changes every 8 lines, and each flash lands on the beep.

**What it shows after:**

| Row | Means | Pass |
|---|---|---|
| `ST` | why it couldn't play: `44` no `fmv.hxv`, `10` not a 240x200 v2 clip, `02` old firmware, `13` core before 0.32, `06` the ring past the second bus | `00` |
| `FRAMES`, `SHOWN` | frames in the clip, frames flipped | equal (`0258`) |
| `SKIPPED` | frames dropped to catch up with the sound | `0000` |
| `STALLS` | windows with no part ready; the ring's first fill counts here | small, and not growing with clip length |
| `WAITS` | flip windows held for the sound (60.1 Hz vs 20.00 fps: about 1 in 600) | a few |
| `UND` | music underruns | `00` |
| `QUIT` | 1 if START ended it | `00` |
| `ENDV` | the latest line a window's DMA ended on (`0000`: always in vblank) | up to `000C` |
| `LATE` | windows whose DMA ran past line 12 (the top lines black) | `0000` |
| `CBUSY` | unblanks with the next copy still running (harmless on the second bus) | any |
| `UB LATE`, `UB MAX` | unblanks after line 12 (the top lines black that frame), and the latest line | `0000` (a START quit adds one) |
| `STALE` | windows skipped because the timer flag was stale, and the latest line | `0000 0000` |

## Running A1, the actor sort (lean core rev 0.34+)

**Status: PASSED on the cart (2026-10-19, John: "seems to work").**

```
.\snes\build-rom.ps1 -Project a1_sort
```

Copy `build\sd\hx422\hx422_a1.sfc` and `a1frames.bin` (one box-only frame descriptor, 8 bytes) to
`/hx422/` on the card, with the rev 0.34+ core as `/sd2snes/fpga_hx422.bi3`.

Eight 16×16 actors, one palette each, with a white line along each box's bottom: its feet, the y
it sorts by. The D-pad moves the selected one (thick white border; A held moves faster), L and R
pick another, B held lifts it (z = 12), and Y sets the others walking.

What to check:

- an actor whose feet are lower on the screen is always in front;
- two with their feet on the same line keep slot order (the lower slot in front) and never swap;
- lifting an actor moves it up but never changes the order;
- DRAWN reads 08, FRAME counts up, LAG stays still while nothing else runs.

Failure screens: `NEEDS CORE REV 0.34+` (the wrong core), `A1FRAMES.BIN LOAD FAILED` with the
status (the file is missing), `ENGINE NEVER READY` with the engine's status byte.

## Running A2, the flicker and the sort modes (lean core rev 0.47+)

**Status: runs on the cart and flickers (2026-10-19); the meters not yet read off. Rev 0.47 adds
the sort modes (A) and a locked actor (L): not yet run.**

```
.\snes\build-rom.ps1 -Project a2_flicker
```

Copy `build\sd\hx422\hx422_a2.sfc` to `/hx422/`, with A1's `a1frames.bin` (the same box frame) and
`build\sd\sd2snes\fpga_hx422.bi3` (rev 0.47).

Up to 64 numbered 16×16 actors walk inside a narrow band (feet from line 104), so many share
scanlines; more than 17 of them on a line (34 slivers) can't all show. Three white HUD boxes with
grey insides sit on the band: screen-fixed, draw group 3, pinned.

| Button | Does |
|---|---|
| Up / Down | one actor more / fewer (8 to 64) |
| Right / Left | eight more / fewer |
| X | band height 0 (every foot on one line), 8, 24, 48 |
| Y | pairs: actors 2j and 2j+1 walk side by side in flicker group j+1 |
| Select | pin the HUD boxes, or not |
| B | freeze, or walk again |
| Start | clear the meters (any setting change clears them too) |
| A | the sort mode: DEPTH, SHUFFLE, DIRECT (`MODE`, row 9) |
| L | lock actor 00 (`LOCK`): it keeps OAM entry 0, so it's in front of every actor it overlaps |

The meters read the OAM the vblank just put up (an actor's tile number says its slot) and count over
60 frames. What to check, best frozen (B):

- only actors on overloaded lines blink; the rest show 60 of 60;
- MIN SHOWN is close to 60·K/N for N candidates sharing K places, and NEVER stays 00: fair rotation;
- HUD MISS stays 0000 while PIN is on; with PIN off the boxes take their turn like the others;
- with PAIRS on, SPLIT stays 0000: both halves of a pair blink together;
- STAT stays 00 (bit 1 would be PINNED OVERLOAD); DRAWN + LEFT = actors + 3.
- **SHUFFLE:** who's in front changes every frame where actors overlap; the overloaded lines still
  blink, but not in a rotation: MIN SHOWN wanders a little from window to window, NEVER stays 00
  (almost always), HUD MISS stays 0000.
- **DIRECT:** nothing blinks and LEFT stays 00; actor 00 is in front of 01 and so on (slot order).
  On an overloaded line the PPU itself drops sprites (or slivers of them), the same ones every
  frame: band height 0 with 64 actors shows which (worth noting: it says what the PPU keeps).
- **LOCK on:** in DEPTH and SHUFFLE, 00 is drawn over every actor it walks across, and `MISS`
  stays 0000. Actor 00 isn't pinned, so it can still blink on a crowded line.

Failure screens are A1's.

**A first load that failed: probably uncleared RAM.** A2 first got status `45` (FatFs "no such path")
with the firmware's echoed path showing the ROM's folder twice. Moving the load earlier made it go
away, but A3 then showed the real fault: crt0 cleared only one of the several `.bss` sections the C
objects emit, so globals started with whatever WRAM held (`$55` after power-on), the command code's
pending, sequence and status among them. crt0 now clears all of `$7E:2000-$FFFF`. A2 still retries
once and prints the block (rows 10-11) if a first load fails.

## Running M71, the mode 7 unit's floor (lean core rev 0.48+)

**Status: built (2026-10-24), not yet run.**

```
.\snes\build-rom.ps1 -Project m71_floor
```

Copy `build\sd\hx422\hx422_m71.sfc` to `/hx422/` with `build\sd\sd2snes\fpga_hx422.bi3` (rev
0.48). No other files.

A mode 7 field of green squares (32 texels each) with a white cross through the map's middle and a
red landmark at texels 512-527. The mode 7 unit builds every line's matrix; four HDMA channels feed
M7A-M7D straight from the unit's window at `$34:6000`, and a fifth turns the floor off above the
unit's FLOOR LINE, so the sky is the backdrop colour. Each frame: LATCH, the frame's M7X/M7Y/
M7HOFS/M7VOFS from the image's tail, then the next camera and TABLE + PROJECT.

| Button | Does |
|---|---|
| Left / Right | turn |
| Up / Down | forward / back (2 texels a frame) |
| L / R | look up / down |
| X / B | rise / sink |
| A | POINT_AT: face the landmark (the unit sets yaw and pitch) |
| Select | back to the start |

What to check:

- the floor looks right: squares stay square as you turn, shrink toward the horizon, and the
  horizon line (where the floor ends and the sky starts) stays put while you turn at a fixed pitch;
- the yellow ring (PROJECT of the landmark's centre) sits on the red square however you move. A
  ring a line or two off the square vertically says the PPU's line counter on screen line 0 isn't
  1 (`M7_YB` in the model);
- holding A, the red square stays under the yellow cross at the centre;
- nothing tears and the floor doesn't jitter frame to frame while standing still.

## Running A3, the collider (lean core rev 0.39+ since step 2)

**Status: passed on the cart (2026-10-19, rev 0.34): everything collides but the mask-0 ring.**
**Step 2 rework passed on the cart (2026-10-23, rev 0.39): COPY 03 FR, SUMS OK; Y clears every contact and brings them back; Start flips SET A / SET B with the same collisions on both.**

```
.\snes\build-rom.ps1 -Project a3_collide
```

Copy `build\sd\hx422\hx422_a3.sfc` and `a3frames.bin` (700 bytes: seven shapes, each as a pixel frame
and a 2×2-cell frame) to the same folder, with the rev 0.39+ core (`build\sd\sd2snes\fpga_hx422.bi3`).

A green player (draw group 2, so always drawn above the shapes) among seven shapes. Every sprite is drawn from the mask bits the engine collides
with: the ROM loads `a3frames.bin` onto the second bus for the engine and into PSRAM for the
drawing. Top row: a ring (with a hole), a diagonal bar, a box-only square. Bottom row: a plus with
a dot on its arm, a dot, and a grey ring with mask 0. An actor that touched something turns red; a
white cross marks each of the first four contacts.

| Button | Does |
|---|---|
| D-pad | move the player one pixel (A held: four) |
| L / R | the player's shape: orb, dot, ring, bar, box, plus |
| Select | 2×2 cells (`HX_AE_OPT_COARSE`) |
| X | hide the player: not drawn, still collides |
| B held | player mask 0: collides with nothing |
| Start | the actors switch to the other copy of the masks (set A / set B) |
| Y | collision off / on (`hx_collide`, options bit 2) |

**Step 2 (docs/sram-collision-sfx.md):** the masks sit in the data region twice, both placed by
the ROM with `hx_data_alloc`. Set A comes straight from the card (`hx_data_load`, LOAD2); set B is
copied from the PSRAM copy by the mover (`hx_data_copy`), 256 bytes a frame. The loop is
`hx_frame_begin` / logic / `hx_frame_end`. Row 12-13:

| Shows | Pass |
|---|---|
| `SET A` / `SET B` | which copy the actors use; Start flips it once the copy is done |
| `COPY 03 FR` | set B took three frames (700 bytes at 256 a frame) |
| `COLLIDE ON` / `OFF` | Y. Off: nothing turns red, no crosses, CONTACTS 00, RES still counts up |
| `SUMS OK` and four sums | both copies summed on the FPGA: set A's two sums equal set B's |
| `MOVER STUCK` | only on a failure |

Everything in the tables below must look the same on set B as on set A.

What the golden model says for the orb (X and Y as the HUD shows them, contacts as `A B X Y`):

| Player at | Pixels | Cells |
|---|---|---|
| start, `0018 0078` | none | none |
| in the ring's hole, `0048 0070` | none | none |
| against the ring's inside, `004D 0070` | `00 01 004E 0061` | `00 01 004C 0060` |
| on the ring's rim, `0048 0060` | `00 01 0043 0059` | `00 01 0042 0058` |
| in the bar's box, off the bar, `0090 0068` | none | none |
| on the bar, `0088 0070` | `00 02 0083 0062` | `00 02 0082 0062` |
| on the box, `00C8 0078` | `00 03 00C4 0069` | `00 03 00C4 0068` |
| on the grey ring, `00C8 00B0` | none | none |
| on the dot, `0088 00B0` | `00 05 0086 00A5` | `00 05 0086 00A4` |

Also check: the dot on the plus's arm never turns the plus red, and no contact ever lists `04 07`
(enemies don't collide with enemies); B held clears every contact; X hides the player but its
contacts stay; with cells on, every contact X and Y is even; the cross sits on the topmost row of
the overlap, at its leftmost pixel; RES counts up; STAT stays 00. Contacts show one frame late (the
results are last frame's).

## Running M1, the hardware multiplier (lean core rev 0.35+)

**Status: passed on the cart (2026-10-20): EDGES 0090 / 0000, RANDOM climbing with FAIL 0000.**

```
.\tools\build-fpga.ps1
.\snes\build-rom.ps1 -Project m1_mul
```

Copy `build\sd\sd2snes\fpga_hx422.bi3` (rev 0.35) and `build\sd\hx422\hx422_m1.sfc`. No data
files. The ROM checks the multiplier ([math-unit.md](math-unit.md)) against a shift-and-add multiply
done on the 65816:

| Line | Pass |
|---|---|
| `EDGES OK / FAIL` | `0090 / 0000`: 12 edge operands against each other, all six views |
| `RANDOM OK / FAIL` | OK counts up by 64 a frame, FAIL stays `0000` |
| `256 MULS, US IN HEX` | microseconds for 256 multiplies: `HW` the registers, `C` the compiler's 32-bit multiply, `SHIFT ADD` the checker's own |
| `LAST BAD` | only on a failure: which view (1 unsigned, 2 signed, 3/4 unsigned >> 8 / >> 16, 5/6 signed), A, B, then what the hardware gave and what it should |

## Running MV1, the mover (lean core rev 0.38+)

**Status: passed on the cart (2026-10-23): ALL OK, RETRIES 00; 13.15-13.71 MB/s, MIX16K 13.17.**

```
.\tools\build-fpga.ps1
.\snes\build-rom.ps1 -Project mv1_mover
```

Copy `build\sd\sd2snes\fpga_hx422.bi3` (rev 0.38) and `build\sd\hx422\hx422_mv1.sfc`. No data
files. The ROM writes a pattern into PSRAM `$41:0000` (32 KB), moves blocks of it into the SRAM's
data region (`$39000`) with `hx_move` at access length 5, and checks each with the checksum
engine against the same sum done on the 65816 ([sram-collision-sfx.md](sram-collision-sfx.md)):

| Row | What |
|---|---|
| `512`, `4K`, `16K` | plain moves; `16K` starts 100 bytes into the pattern |
| `ODDDST` | 4 KB to an odd SRAM address |
| `ODDLEN` | 101 bytes asked, 100 moved |
| `MIX 4K`, `MIX16K` | the same with all 16 mixer voices keyed on (gain 0), 16-bit stereo: the mixer's heaviest load |

Each row: `CLOCKS` (96 MHz) the move took, `MB/S`, `KB300` the bytes it would move in 300 us;
under it `OK`/`BAD`, the bytes moved, the SRAM's sum and the wanted one. Pass: every row `OK` and
`ALL OK`; `RETRIES` counts SD DMA cut-ins (00 here, as nothing loads).

A first build failed every row: `SRC + off` (a 24-bit constant plus a `u16`) lost its bank in
816-tcc, so the mover copied PSRAM `$000000` (the ROM). The callers now pass the whole address.

## Running SF1, sound handles, loops, pitch, envelopes and the bank kept over an FMV (lean core rev 0.46+)

**History:** PS1 (revs 0.40-0.42) played these sounds from PSRAM through a feeder; on the cart rev
0.42 passed (storm UNDER 00, OVR 00, FEED US max 807 us, PLAY US `54` / `0117`; commit `f722149`).
John then dropped play-from-PSRAM (2026-10-24): an FMV is the only thing that wipes the cart SRAM,
and a PSRAM copy of the bank, put back after the clip, does the same job for none of the
feeder's cost. The handles stayed. Rev 0.44 adds loops to them: a loop end, a repeat count and
stop by handle. **Passed on the cart 2026-10-24:** the Y ramp's counted loop (two drops,
then on to the end); L a steady tone, a silent IMA loop seam, stopped at once by `HX_SFX_STOP`;
START BANK SUM BAD after the wipe, OK after the restore; storm OVR 00, PLAY US `0116` (278 us,
as rev 0.42) with the music running; LAG 0001 over many presses (commit `2218e4f`). Rev 0.45
adds the pitch override (UP / DOWN / RIGHT). **Passed on the cart 2026-10-24:** UP and DOWN
raise and lower the arpeggio a step per press (commit `11da83a`). Rev 0.46 adds envelopes
(LEFT). Rev 0.46 passed on the cart (John: "burst8 slowly decays so I think everything works").

```
.\tools\build-fpga.ps1
.\snes\build-rom.ps1 -Project sf1_handles
```

Copy `build\sd\sd2snes\fpga_hx422.bi3` (rev 0.46), `build\sd\hx422\hx422_sf1.sfc` and, from the same
folder, `sf1sw16.wav`, `sf1ramp8.wav`, `g2bone.wav`, `g2bpcm8.wav`, `g2bloop.wav` and `g3song.wav`.
The five sounds are loaded with `hx_sfx_load_kept` (each file into PSRAM, its audio copied into the bank,
both remembered) and put in handles 0-4 (`hx_sfx_set`, `hx_sfx_set_loop`); a play is one store,
`HX_SFX_PLAY(h)`, and so is a stop, `HX_SFX_STOP(h)`; a pitch first is two more,
`HX_SFX_PITCH(r)`.

| Button | Plays |
|---|---|
| A | the sweep: 16-bit 44.1 kHz, 1.5 s, 200 Hz to 4 kHz |
| B | the arpeggio: `g2bone.wav`, IMA ADPCM 22 kHz (the record's block align) |
| Y | the ramp (8-bit 22 kHz, 2 s, rising) with a counted loop: 0.5-1.0 s two more times, then on to the end. It climbs, drops back twice, then climbs all the way and stops by itself |
| X | the blip: `g2bpcm8.wav`, 8-bit 11 kHz |
| L | loop on / off: `g2bloop.wav` (IMA) looping from frame 3,333 until stopped; the next press is `HX_SFX_STOP(4)`. The seam must be silent, and it must stop at once |
| Up / Down | the arpeggio again, a step (the ratio up or down by 1/16, about a semitone) higher / lower each press; `PITCH` shows the ratio (`4000` = as recorded, `2000` an octave down, `8000` one up). The tune must keep its shape, only higher or lower and faster or slower |
| Right | the arpeggio at `PITCH 4000` again: as B |
| Left | the next envelope (handles 5-9, on the same sounds; `ENV` names it; the one before is stopped first, so a time release fades it): **ADSR** the loop tone, 100 ms in, 200 ms down to half, held, and the next press fades it over 0.5 s. **ZAP** the loop tone, 5 ms in, gone in 0.3 s, swept from an octave up to an octave down in 150 ms. **BURST3** the arpeggio three times, fading out and falling an octave across all three. **BURST8** the same record with eight: the same fade and fall, stretched over all eight. **CHARGE** the loop tone four times, rising two octaves across all four, fading in over the first quarter and out over the last tenth |
| R | music on / off (`g3song.wav`, the stream lane) |
| Select | a storm: 12 plays at once (4 sweeps, 4 arpeggios, 4 ramps, panned across) |
| Start | "an FMV": the sounds stop, the whole bank is overwritten and `hx_data_reset` runs, as the players do; the next press restores it (`hx_bank_restore`) |

| Line | Pass |
|---|---|
| `FRAME US` now / max | `hx_frame_begin`: with nothing queued, no release (tens of us) |
| `OVR` | mixer overruns: must stay `00` |
| `PLAY US` | the last button's plays: about `54` for one, `0117` for the storm, as rev 0.42 |
| `DROPPED` | plays with no voice free: `00`, unless a second storm comes while the first plays |
| `ACTIVE` | voices playing: each sound's bit clears by itself at its end |
| `BANK SUM` | `LOADED OK` at the start; `WIPED BAD` after Start; `RESTORED OK` after the second press |
| `RESTORE US` | how long `hx_bank_restore` took: about 14 ms for this bank (~190 KB at ~13 MB/s) |
| `MOVER STUCK` | must never appear |

By ear: no clicks, repeats or gaps, music or not, storm or not; the Y ramp's two drops and its
end; the L loop seamless, and silent at the second press; after a restore
everything sounds as it did before the wipe (and garbage, or nothing, while it is wiped is fine:
the buttons do nothing then).

## Running FX1, the echo and the reverb (lean core rev 0.49+)

One echo and one reverb on the whole mix (`hx_fx.h`), each sound sending to them 0-15. The model
(`ref/mix_ref.c`, EFFECTS) was heard first as `build/fx_demo_model.wav` (`mix_ref wav 9`: 3 s
dry, 3 s echo, 3 s reverb), and the core is bit-exact to it (scene 8).

```
.\tools\build-fpga.ps1
.\snes\build-rom.ps1 -Project fx1_effects
```

Copy `build\sd\sd2snes\fpga_hx422.bi3` (rev 0.49), `build\sd\hx422\hx422_fx1.sfc` and, from the
same folder, `g2bone.wav`, `g2bpcm8.wav` and `g3song.wav`.

| Button | Does |
|---|---|
| A | the arpeggio, dry |
| B | the arpeggio, all into the echo (its handle's sends, `hx_sfx_set_send`) |
| Y | the arpeggio, all into the reverb |
| X | the blip into both, through `HX_SFX_SEND` on a dry handle (that play only) |
| L | the next echo: **OFF**, **SLAP** (80 ms, a few repeats), **PING** (250 ms, each repeat crossing sides and darker), **LONG** (600 ms, dark, many repeats), **FREEZE** (LONG's line stops taking sound: what is in it goes round and round) |
| R | the next reverb: **OFF**, **ROOM**, **HALL**, **HUGE** |
| Select | music on / off (`g3song.wav`) |
| Start | the music's sends: dry, or into the reverb (`hx_voice_send` on voices 0-1) |

| Line | Pass |
|---|---|
| `PASS` / `MAX` | the mixer's pass in clocks of 2,048 (`$3C9D`): the effects add about 650 when both are on |
| `OVR` | mixer overruns: must stay `00`, music and everything at once included |

By ear: A dry; B with repeats in the echo chosen by L (none at OFF); Y in the room chosen by R;
each new echo or reverb starts silent and fills in (the line is read as silence until written
once; at no point should old SRAM contents be heard as a burst of noise); FREEZE keeps
repeating what was in the line with nothing new going in; no clicks, music or not.

## Running VC1, steering playing sounds (lean core rev 0.50+)

A game moving a sound, or bending an engine's pitch, changes a playing voice's volume, pan and
pitch every frame. In C that took 0.3-0.4 ms a voice (32-bit multiplies in 816-tcc); asm on the
FPGA's multiplier brought it to ~80 us a call (cart: `hx_voice_mix` FN US `66`, NULL `1A`), and
macros and a batch call to 2.4 / 0.93 ms for twelve voices, still mostly 816-tcc moving values
about. So rev 0.50 does it in the FPGA: `HX_STEER(voice, handle, vol, pan, ratio)` is five stores
to `$3CE8`, and the play machine works out the gains and the step (the ratio on the sound's own
recorded pitch) and writes W3/W4. A steer of a voice no longer playing that handle is ignored
(`HX_STEER_OK()`), so a game can't move another sound by mistake. `hx_voice_mix` /
`hx_voice_pitch` / `hx_voice_bend` (asm) stay for voices the 65816 starts itself.
Co-sim: scene 11 (every frame, the ends, a steer racing a play, the ignored cases), bit-exact,
with 10 mutants caught.

```
.\tools\build-fpga.ps1
.\snes\build-rom.ps1 -Project vc1_live
```

Copy `build\sd\sd2snes\fpga_hx422.bi3` (rev 0.50), `build\sd\hx422\hx422_vc1.sfc`, `g2bloop.wav`
and `g2bone.wav`.

| Button | Does |
|---|---|
| A | the loop on / off (handle 0; its voice is `hx_sfx_voice()` after the play) |
| Left / Right, held | pan |
| Up / Down, held | volume |
| L / R | a semitone down / up (`HX_SEMITONE`) |
| X | ORBIT: the pan sweeps and a vibrato bends, every frame |
| B | STORM: twelve more voices (the arpeggio), each steered every frame: a spread chord |
| Y | the storm's way, in turn: STEER (`HX_STEER` per voice, a C loop over arrays), LIST (one `hx_steer_list`), FUNCS (`hx_voice_mix` + `hx_voice_bend`) |
| Select | back to the start |

What to check: the loop follows the pad at once; semitone steps are in tune; ORBIT circles and
wobbles smoothly; the storm's chord holds the same either way, without clicks. LAG stays `0000`,
OVR `00`, OK `00` while the loop plays. Times (hex microseconds, each with the timing's own cost,
NULL US): STEER US, one `HX_STEER`, estimated about 20 us plus NULL; FN US, one `hx_voice_mix`
(`0066` on the cart with rev 0.49); ALL US, the storm's twelve, by Y. On the cart (rev 0.50): STEER
US `0030` with NULL `1A`, so one `HX_STEER` is about 22 us; the STEER storm `04ED` (1.26 ms, ~105 us
a voice: 816-tcc indexing three arrays, not the steer). LIST, one `hx_steer_list` over the twelve,
is estimated at 0.2 ms. Earlier, with macros on the multiplier, `0961`; one asm batch call, `03BC`.

## Running WIN1, the PSRAM window (lean core rev 0.51+)

Are the five windows separate memory, can card loads and DMA reach them, and does everything else stay
put? Run `python snes\win1\mk_assets.py`, then build from `devkit` with `.\build.ps1 ..\snes\win1`, and
copy `out\sd` to the card. Each line prints OK, or ERR and a count:

| Line | What it does |
|---|---|
| REGISTER | Reads back, and refuses 0 and 3. |
| BANK SWEEP | Six words in every bank of every window, all written first, so aliasing shows. |
| FULL BANK | Every word of `$E5` in every window: the data lines and both chips. |
| CARD LOADS | 64 KB off the card into each hidden window, through the 24-bit load address. |
| DMA | 4 KB from a window to WRAM. |
| ELSE UNTOUCHED | The ROM, cart RAM, `$41` and `$DF` around all of that. |
| 2 MB LOAD | A whole window off the card, then MICROSECONDS in hex. |

Afterwards hold reset for the menu, check it works, and start a game: the firmware keeps its own data
in that memory. On the cart, 2026-11-02: ALL OK, `00045054` (282,708 us, 7.4 MB/s), menu and game fine.

The first run said `BANK SWEEP ERR 03BC`, and that was the compiler: `(u16 *)((u32) x << 16)` lost the
bank, so all 960 words went to bank 0, where the last four landed in low RAM and matched. Any cast of a
computed `u32` to a pointer did that; fixed in the 816-tcc fork, case `ptr_from_u32`.

## Running WIN2, the window in the runtime (lean core rev 0.51+)

Does the runtime live with a window selected, and can a real map play from one? Copy
`devkit\templates\maps\gfx` to `snes\win2\gfx`, build from `devkit` with `.\build.ps1 ..\snes\win2`, and
copy `out\sd` to the card. The town goes into windows A and B, with B's copy tinted.

| Line | What it does |
|---|---|
| WINDOW AT START | Reads 1. Reset from inside the map to test startup putting it back. |
| PRINTED IN WINDOW B | Appearing at all is the test: shadow text is below the window now. |
| POINTERS | `hx_psram_ptr` and `hx_psram_addr` both ways in all five windows. |
| FAST STACK | Fills it, checks it ends at `$1FF800` and refuses more. |
| LOAD US | An area off the card: the map, characters and bodies. |
| ENTER US | `hx_map_enter`, the same map from memory. |

Start plays the map from window A, and X switches to B with no card access. A changes a tile, which has
to survive going to B and back, and bodies must still collide after each switch.

On the cart, 2026-11-02: all four OK, LOAD US `00043312` (275,218 us), ENTER US `00002B75` (11,125 us),
and the map, the switching, the tile and the reset all fine. ENTER US first read `0002BA1B`, 178,715 us:
about 130 ms was clearing all 64 KB of body regions on each entry and about 25 ms a C loop blanking
character rows. The regions now clear what bodies marked, and the rows go by DMA.

## Running WIN3, rooms and camera bounds

Copy `devkit\templates\maps\gfx` to `snes\win3\gfx`, add the four `room` lines from the top of
`snes\win3\main.c` to its `map.txt`, build from `devkit` with `.\build.ps1 ..\snes\win3`, and copy
`out\sd` to the card. The rooms are rectangles of the one town, overlapping, around the hero's start.

| Line | What it does |
|---|---|
| HOW MANY | `hx_map_rooms` reads 4. |
| ROOM TABLE | Each room's camera limits, and a room past the end refused. |
| CAMERA | `HX_MAP_CAMERA` at both corners, the last held place, a small room, and a small room at the map's corner. |
| GOTO US | `hx_map_goto`, what a room change costs. |

Start plays the map and Y steps through the rooms. On the cart, 2026-11-02: ALL OK, GOTO US `00001A83`
(6,787 us), and switching rooms works.

## Running WIN4, areas and the cache (lean core rev 0.51+)

Run `python snes\win4\mk_gfx.py`, build from `devkit` with `.\build.ps1 ..\snes\win4`, and copy `out\sd`
to the card. It makes six tiny areas to fill the cache, and `city.hxa`, the town twice.

| Line | What it does |
|---|---|
| FIVE WINDOWS | Five areas, each in its own window, each still the right file. |
| LRU | A sixth replaces the least recently used, not a pinned one. |
| ALL PINNED | With all five pinned, a load is refused and the area stays selected. |
| MISSING FILE | A failed load keeps the selected area. |
| CITY DIRECTORY | Zones, music names and the file table. |
| SWITCH US, LOAD US, ENTER US | A cached area, `city.hxa` off the card, a zone. |

Start plays the first zone with the hero's frames from the `.hxa`, and X changes zone. On the cart,
2026-11-02: ALL OK, SWITCH US `000002F5` (757 us), LOAD US `0002E3BE` (189,374 us, 1.35 MB), ENTER US
`00005A80` (23,168 us), and the map, zones and collisions fine.

ENTER US is 12 ms over WIN2's, likely the first entry copying the video queue's code to cart RAM. The
first run failed FIVE WINDOWS `0500` and LRU `0400`, and that was the compiler: a shift by more than 4
used Y as its count while Y held the loop's counter, so the LRU search always answered slot 0. Fixed in
the 816-tcc fork, case `yloop_index`.

## Running WIN5, asset packs and tight packing (lean core rev 0.51+)

Run `python snes\win5\mk_gfx.py`, build from `devkit` with `.\build.ps1 ..\snes\win5`, and copy `out\sd`
to the card. `city.hxa` has three zones: `streets`, the whole town, and `north`, a 64×48 piece of it with
two rooms, share the `town` pack. `harbor`, the `zone` template's map, has a pack of its own, in
`layout shared` with a BG3 layer.

| Line | What it does |
|---|---|
| SHARED PACK | The first two zones have one set of tiles, tables and palette, and the third doesn't. |
| TIGHT TILEMAPS | At least one tilemap isn't on a bank. |
| MUSIC NAMES | A zone's four tracks, the ones left off, and names shared between zones. |
| A ZONE'S ROOMS | A zone's size and rooms read from inside the file. |
| LOAD US, FIRST ENTER US, NEXT ENTER US | `city.hxa` off the card, and the same zone entered twice. |

Start plays the first zone. Scroll far in all four directions to test the strips, A changes a tile, and
X steps through the zones, which also tests colour math going back from `harbor`.

The zones' art looks alike, so the test recolours two of them in CGRAM: `streets` is as drawn, `north`
swaps red and blue, and `harbor` swaps red and green.

On the cart, 2026-11-02: ALL OK, LOAD US `00014FCC` (85,964 us, 573 KB), FIRST ENTER US `00005A89`
(23,177 us), NEXT ENTER US `00002CE2` (11,490 us). So WIN4's extra 12 ms is a cost of the first entry
only.

That run's first map was blank on the left with random characters on the right, and every line still
said OK. `hx_map_setup` called a layer absent if the third byte of its offset was 0, which was only
safe while tilemaps started on banks past the first. A tilemap in the file's first 64 KB wasn't drawn
at all, so the screen showed what VRAM held. It now tests the whole offset. After that fix all three
zones played correctly, and `maps`, `zone`, `crowd`, `win2`, `win3` and `win4` still worked.

## Running WIN6, exits and hooks (lean core rev 0.51+)

Run `python snes\win6\mk_gfx.py`, build from `devkit` with `.\build.ps1 ..\snes\win6`, and copy `out\sd`
to the card. `city.hxa` has `streets`, `north` with two rooms, and `harbor`, and eleven hooks, one to
`far.hxa`, a second area, and one to a file that isn't there.

| Line | What it does |
|---|---|
| HOOK TABLE | The hooks as `area.txt` wrote them: targets, arrivals, facings, fades. |
| EXIT LOOKUP | Walking onto, along and off exits, and that arriving on one doesn't fire it. |
| SHARED HOOK | Two exits firing one hook. |
| EVERY TARGET | A room, a zone, another pack, a kept area and an area off the card. |
| MISSING AREA | A hook to a missing area fails and leaves everything where it was. |
| ROOM US, ZONE US, PACK US, AREA KEPT US, AREA CARD US | Each kind of move, with the redraw. |

Start plays `streets`. Its colours are as drawn, `north` swaps red and blue, `harbor` red and green,
and `far` blue and green. From the start: right fades to `north`, left cuts to `harbor`, down fades to
`far`, and up fires a hook the test refuses unless Y is held, then goes to `north`'s second room. In
`north`, right goes to room 1, right again back to room 0, and left back to `streets`. Both sides of
`harbor` and `far` go back to `streets`. B runs through walls.

On the cart, 2026-11-03: ALL OK, ROOM US `000021FF` (8,703 us), ZONE US `000048C0` (18,624 us), PACK US `00008D04`
(36,100 us), AREA KEPT US `00009241` (37,441 us), AREA CARD US `0001355F` (79,199 us, `far.hxa` is 240 KB). Each is
the hook and redrawing the map, in forced blank, with no fade. Another pack costs about 17.5 ms more
than a zone on the same one, which is its tiles going to VRAM: about 40 KB at DMA's 2.68 MB/s is 15 ms.
A kept area is the same as another pack plus the window switch, and `far` has its own pack. Every exit went where it should, with no re-firing on arrival, and
`win4`, `win5`, `maps` and `zone` still worked.

## Running MT1, metatiles (lean core rev 0.51+)

No new ROM: every map ROM now draws from the metatile map. `hx-map` and `hx-area` write `HXM2`, and the
runtime builds each new row and column for all three layers from the map and the metatile records,
then DMAs it from WRAM. Collision, attributes and exits read the cell's metatile.

Before the cart, a script rebuilt every cell of the `maps` town, the `zone` map and
`win6`'s three zones from their metatiles and matched the old `.hxm` and `.hxa` exactly: both layers,
BG3, collision types and exit hooks. The town went from 631 KB to 369 KB, and `win6`'s `city.hxa` from
586 KB to 394 KB.

On the cart, the strips are the test: scroll far each way and diagonally in `maps`, `zone` (BG3 water
and the dialogue box), `crowd`, `win2`-`win5`, and `win6`. A changes the cell in front to the
corner's metatile, so it draws ground and can be walked through. Collision and the curves' slide
should feel the same as before. In `win5` and `win6`, SHARED PACK and TIGHT TILEMAPS now check the
metatile records: shared by a pack's zones and on a bank, with the maps off one.

**PASSED on the cart 2026-11-03:** every map ROM scrolls, collides, changes cells and takes exits as
before, and `win5` and `win6` report ALL OK. The first build booted every map ROM mangled: the strip
buffers were named with `.DEFINE` aliases of a label, and WLA dropped the bank from each long store
through them, so the strips went to `$00:0800` over the runtime's variables. Real labels fixed it.

## Running DL1, the dialogue box (lean core rev 0.51+)

No new ROM: the `zone` template's box is the new one ([dialogue.md](dialogue.md)). Before the cart,
a model of `hx_box.c` and `map.asm`'s glyph, ring and scroll code, run over the template's real
`main.hxf`, `dialogue.hxt` and `keeper.face`, rendered every entry correctly: wrapping, centring, the
face on both sides, and the text mid-scroll. That checks the layout and the arithmetic, not the
65816 code.

On the cart, in `zone`:

1. X slides the box up with the keeper's first paragraph typing beside his face, on the left.
2. At the pause, A goes on: the next paragraph scrolls in under the last, a pixel a frame, with
   no flicker or stale rows at the bottom of the box. Holding A types 4 glyphs a frame and scrolls
   2 pixels.
3. After the second pause, the box clears for a new page.
4. At the end, A or X slides it away. X again: the face on the right, and the text on the left.
   X a third time: the sign, centred, with no face.
5. Opening, closing and sliding the box leave the map, the water and the characters as before,
   and the face slides up and down with the box, never showing below it or at the top of the
   screen.
6. With the box closed, A still changes the cell he's on.

Everything else that uses the map should be as before: `maps`, `crowd` and `win2`-`win6`. A zone
can no longer put BG2 tiles in BG2's own rows 6 and 7, so check `win5` and `win6` still say ALL OK.

**PASSED on the cart 2026-11-03,** with the face sliding with the box: every step above, and the
other map ROMs as before, `win5` and `win6` ALL OK.

## Running DL2, one-frame clears and two seats (lean core rev 0.51+)

A cleared character is no longer sent: its map entry shows plain fill until a glyph lands on it,
and then the character and that run of the map go up together. Faces have two seats, left and
right, and `side=both` shows both. The model of DL1, updated, renders the template's five entries
correctly, and shows the old text gone on the first frame of the next entry while VRAM still holds
it.

In `zone`:

1. X: the keeper, left, as before. A at each pause; after the second, the page clears in one frame,
   not in bands.
2. A at the end of his entry: the box stays up, his text and face go in one frame, and Ned's face
   comes in on the right with his text on the left.
3. A again: the keeper back on the left, with no reload of either face. A again: both faces, the
   text between them, 136 pixels wide.
4. A at the end closes it. X then shows the sign, with no face; X again starts the keeper again.
5. While typing and scrolling, no character shows before its glyph, and no old text flashes back.

## Running AE52, the trimmed actor engine (lean core rev 0.52)

The default core now builds the actor engine without the collider and without the shuffle and
direct sorts (docs/actor-engine.md, "Build options"); `build-fpga -Collide -SortModes` puts them
back. Fit: **12,503 of 15,408 LE (81%)**, down from 14,429 (94%) at rev 0.51, so 1,926 LE free up;
memory bits 42%; setup slack +0.630 ns, hold +0.141 ns.

A settings sweep on the same RTL (2026-11-04), to see what else Quartus gives back:

| Settings | LE | Setup slack |
|---|---|---|
| aggressive performance, register duplication (shipped) | 12,503 | +0.630 |
| balanced | 12,302 | -0.137, fails |
| aggressive area | 12,115 | +0.171 |
| aggressive area, the RTL a little smaller | 12,084 | -0.421, fails |
| aggressive area, no safe state machines | 11,841 | +0.097 |

Area mode gives back about 400-650 LE, but whether it closes timing is placement luck: 31 LE less
RTL moved the slack by 0.6 ns. The shipped setting keeps its margin; when a design needs the room,
switch to area mode and sweep fitter seeds for a placement that passes. The lean engine matches the golden model, run with collision
off and the depth sort, on all 52 co-sim scenes given their original options, and its 6 negative
controls are caught; the full engine still passes all 52 and its mutants.

On the cart, with `build\sd\sd2snes\fpga_hx422.bi3` from this build:

1. Any test ROM that prints the signature shows rev `0 52`.
2. `zone`, `crowd` and `win2`-`win6` draw their characters as before: depth order, flicker on a
   crowded line, the dialogue faces in front.
3. The `actors` template's ship and balls sort and draw, CONTACTS stays 0, and the screen says
   NO COLLIDER IN THIS CORE. A3 says it needs a `-Collide` core; A2 says it's depth only.

## Running MC54, the control engine and the shipping trim (lean core rev 0.54)

Rev 0.53 moved the mixer's play machine and envelope engine into a microcoded control engine
(docs/mix-control.md). Rev 0.54 makes the bring-up tools a build option, `build-fpga -BringUp`,
off by default: the second bus's self-test, SD instruments and checksum, the SNES clock test, the
FMV stream port's low-water mark and pop count, and the mixer's pass length and pass count
(`$3C9D-$3C9F`). `$3C73` bit 0 reads 1 when they're built; `b2_present()` in `hxrt/b2sum.h` asks.
The SPI byte counter is 4 bits that stop at 15 (every use compares with 9 or less). The overrun
count and the stream underrun counts stay: the public API reports them.

| Core | LE | Setup slack |
|---|---|---|
| 0.52 | 12,503 | +0.630 |
| 0.53, the control engine | 11,807 | +0.135 |
| 0.54, the bring-up tools out | 10,770 (70%) | +0.132 |

**Passed on the cart 2026-11-04** (John: "all work all ok"), with `build\sd\sd2snes\fpga_hx422.bi3`
from this build: the audio ROMs (plays, envelopes, steering, stop by handle, loops and repeats on
the engine), SD loads and streams over the 4-bit SPI count. `sf1_handles`, `a3_collide` and
`g4_full` show N/A for their checksum checks on this core. `g0_sram2`, `g1_sdload`, `g2_mix`,
`g3_stream`, `g3b_burst`, `fs1_stream` and `fs2_engine` need a `-BringUp` core.

The mixer bench's waits now time out (a broken engine that never goes idle fails instead of
hanging), and scene 12 (every voice with envelopes) runs in `run-tb.sh`.

## Running MC55, the actor engine's flags in RAM (lean core rev 0.55)

Cuts that cost no speed. The actor engine's kept, locked and pinned-group flags, 128 + 128 + 64
registers, move into block RAM (`u_kf`, `u_kl` read a slot ahead, `u_gp` cleared during the copy),
and the lean build's results header is a 16-byte RAM. The draw takes the same clocks as before on
all eight cost scenes. The mixer's control engine takes two clocks for a special-register read
(LDS), which put timing back above zero.

| Core | LE | Setup slack |
|---|---|---|
| 0.54 | 10,770 | +0.132 |
| the actor flags in RAM | 9,664 | |
| and the header | 9,559 | -0.009 |
| 0.55, LDS two clocks | 9,459 (61%) | +0.082 |

**Passed on the cart 2026-11-05** (John: "All seem to work. Audio works. FMV works."), with
`build\sd\sd2snes\fpga_hx422.bi3` from this build.

The benches: all 12 mixer scenes bit-exact, all 215 mixer negative controls caught, the actor
co-sim's 52 scenes on the full and lean engines, all 88 actor negative controls. Three mixer
controls had been missed because no scene showed them, so scenes changed: scene 6's h3 record
sets the stereo, stream and lane bits a play must drop; scene 12's voice 15 holds h1, whose
release by time shows (h0's release by the effect moved its gain less than a step); scene 7 adds
a 16-frame sound at frame 2800 whose stage step reaches 2^32 exactly. The mutant checks compare
files without CRs: `mctl.asm` was CRLF, sed dropped the CRs, and every pattern looked applied.

## Running MC56, the top level's duplicates and the mixer's test read-backs (lean core rev 0.56)

No feature changes for games. The SNES address was filtered twice, stages 5 & 4 of the input chain
and the registered `ADDR_q` four clocks on; the two are the same value on every clock, so
`SNES_ADDR` is `ADDR_q` and the chain is four stages. The SNES read mux was a 12-deep priority
chain over windows that never overlap; it is an AND-OR of them, keeping the one overlap's order (a
built-in mode 7 unit's `$3CC0-$3CDF` over the window register at `$3CD0`). With `-BringUp` off,
three 65816 paths only test ROMs used are left out: publishing a lane's write index from the SNES
(`$3CA0-$3CA2`, `$3CA8-$3CAA`; games have the ARM publish over SPI), reading the write indices
back, and reading voice words back (`$3C91-$3C94`; writing them stays). `g4_full`'s music-buffer
fill and `g2b_formats`' loop-position lines show N/A on such a core.

| Core | LE | Setup slack |
|---|---|---|
| 0.55 | 9,459 | +0.082 |
| 0.56 | 9,379 (61%) | +0.119 |

(A scratch fit of the same logic gave 9,288: at this size the fitter's packing moves about 100 LE
from build to build, so a cut is judged by fits, not synthesis estimates.)

**Passed on the cart 2026-11-05** (John: "things seem to work"), with
`build\sd\sd2snes\fpga_hx422.bi3` from this build, `hx422_g4.sfc` and `hx422_g2b.sfc`: audio (handles, music streams, voice lines), FMV with sound, the actors, and the
ROMs that read registers. `g2_mix`, `g3_stream` and `g3b_burst` need a `-BringUp` core.

## Running MC57, the mover's instruments, the mixer's datapath, handles in RAM (lean core rev 0.57)

- **The mover's instruments.** With `-BringUp` off, its retries, bytes and clocks of the last move
  (`$3C19-$3C1F`) read 0 and their counters aren't built; the runtime only starts moves and polls
  busy. `mv1_mover`, the only reader, now says it needs a `-BringUp` core and stops: it also checks
  its moves with the second bus's checksum, a bring-up tool since 0.54, so on a shipping core it had
  been reporting BAD rows. The mover went from 347 LE to 223.
- **The mixer's interpolation.** The four history samples rotate a place each multiply, so the
  sample is always `p0`: the multiplier's operand mux loses three of its ten sources, and four
  rotations put the history back before it is stored. The two output saturators (left, right) are
  one, fed by the side being multiplied.
- **Each voice's handle in block RAM** (two 16-byte copies, 2 M9K): 128 registers and two 16-way
  read muxes gone. A steer's check reads its copy the clock after the write (its push and `$3CEF`'s
  answer land 10 ns later); the control engine's LDS of `S_VH` takes three clocks, decoded a stage
  early to keep it off the timing path. `$3C6E-$3C6F`, reading a voice's handle back, is a bring-up
  tool.
- **The tick counter is 48 bits** (8.9 years; `$3C0E-$3C0F` read 0).

The benches: all 10 mixer scenes bit-exact (worst pass still 1,531 of 2,048 clocks), the mover's
and `hx_sys`'s directed tests. The mixer's negative controls were retargeted for the changed lines,
with new ones for the rotation, the shared saturator, the handle RAMs and the three-clock LDS.

| Core | LE | Setup slack |
|---|---|---|
| 0.56 | 9,379 | +0.119 |
| 0.57 | 8,848 (57%) | +0.108 |

**Passed on the cart 2026-11-05** (John: "all works on the cart"), with
`build\sd\sd2snes\fpga_hx422.bi3` from this build and `hx422_mv1.sfc`: sound effects (loading them
uses the mover; plays, stop by handle, steering), music, voice lines, FMV with sound, the stopwatch
(`hx_ticks`), and `mv1_mover`'s message. The mixer's negative controls: 223 of 223 caught.

## Running MC58, ADPCM loop state in RAM, the MCU's and stream port's read-backs (lean core rev 0.58)

- **An ADPCM voice's loop start in its voice RAM.** When a looping ADPCM voice passes its loop
  start, its decoder state (predictor and step index into word 12, position and block into word 15)
  is written into its own voice RAM words, not four registers per voice. The loop jump reads them
  back in two extra clocks (`S_RS1`, `S_RS2`), only on the pass that jumps; word 15 is no longer
  loaded on every pass, so the others save a clock. The worst pass fell from 1,531 clocks to 1,515.
- **The control engine's product in one register.** The multiplier's result is registered once,
  not twice: a multiply or shift finishes a clock sooner.
- **The MCU's unused read-backs.** `$F2-$F4` (MSU address, track, volume), `$F9` (config) and
  `$FF` (echo) are gone, with a second, unreachable `$F0`. The firmware sends them only in its MSU
  loop or from USB tools, never to this core; they now return the last byte. `mcu_cmd` went from
  404 LE to 341.
- **The stream port's read-backs.** With `-BringUp` off, `$3C40-$3C4D` (the ring's settings, the
  seek, the started count) and the level (`$3C4F-$3C51`) read 0. Only `fs1_stream` reads them, and it
  already needed a `-BringUp` core. The status (`$3C4E`, read by `hx_fmv2.c` while a seek lands) and
  the underrun count (`$3C54-$3C55`, `ex_fmv`) stay. The port went from 369 LE to 295.
- **The dead-SNES timer** counts the DAC's free-running frame tick (46.875 kHz), 47 of them for
  1.0 ms give or take a tick, in a 6-bit counter, not 96,000 clocks in 18 bits.
- **Fitter seed 2** (`main.qsf`). With seed 1 this build missed by 0.127 ns, on the control
  engine's ALU into its register file, the path that has set the slack since 0.53 and that none of
  these changes touch. Seeds 2 and 3 closed at +0.134 and +0.110 ns, and the cart build (seed 2,
  with the revision byte changed) at +0.097 ns: any change moves the placement. If a later change
  pushes this path negative on every seed, register the ALU's write.

The benches: all 10 mixer scenes bit-exact (worst pass 1,515 of 2,048 clocks, scene 10's effects
541), `hx_mcu` and `hx_fstream` (its bench reads the port's instruments, so it runs with BRINGUP
on, as `run-tb.sh` has it). New negative controls: the loop start's position not remembered, and a
product taken a clock early; the two loop-snapshot controls were retargeted. All caught.

| Core | LE | Setup slack |
|---|---|---|
| 0.57 | 8,848 | +0.108 |
| 0.58, the loop state, the product, the MCU (seed 1) | 8,708 | +0.114 |
| 0.58, + the stream port and the timer (seed 2, a trial fit) | 8,487 | +0.134 |
| 0.58, the cart build (`build-fpga`, seed 2) | 8,591 (56%) | +0.097 |

**Passed on the cart 2026-11-06** (John: "it works"), with `build\sd\sd2snes\fpga_hx422.bi3`
from this build.

## Running MC59, the sound records on the second bus (lean core rev 0.59)

The first block-RAM cut. The sound records, 256 handles of 8 words, were 8 M9K in the mixer; they
are now 8 KB of the second bus at `$7E000-$7FFFF`, `{handle, word, byte}`, and the core uses 38 of
56 M9K (46 before).

- **Where.** Above the FMV rings (they end by `$7C600`) and the data region, which now ends at
  `$7E000` (`HX_BANK_END`, `HX_DATA_END`): the bank is 324 KB, not 332. Nothing else writes there
  except a test that loads the whole bus (`g1_sdload`). The records aren't cleared at power-up: an
  unset handle holds whatever the SRAM held (it was a zero record in block RAM). The runtime only
  plays handles it set.
- **Writes.** The 65816 still writes `$3C68-$3C6D`. Bytes 0-2 are staged; byte 3 moves the word
  into a 4-byte buffer, which drains ahead of the mixer's next accesses (it takes the port at the
  mixer's next ack). The 65816's next word's byte 3 is four writes later, at least 108 clocks; the
  bench fails if a word ever arrives while the last still drains.
- **Reads.** The control engine's LDH waits for its word's four bytes, fetched only while the mixer
  leaves the port idle, so a play never lengthens a pass. A play's 8 words are about 160 clocks of
  bus; 16 plays at once, about 27 us, up to ~0.1 ms with SD DMA running. A write waiting goes first,
  so a record written and then played is read as written.
- **The port.** The records share the mixer's second-bus port (`ho` owns it for one byte); the
  arbiter (`hx_sram2`) is unchanged.

The benches: all 10 mixer scenes bit-exact (the reference now mirrors each record byte into its
SRAM at `$7E000`); the bench writes the handle page at the 65816's fastest, a write per 279 ns. New:
`+hstress` writes record words all through every pass. Scenes 12 and 8 stay bit-exact under it, with
the worst pass 1,710 of 2,048 clocks (1,515 without). New negative controls: the bytes' order, the
word address, byte 3 not written, a read from byte 1, the mixer seeing the records' acks, the
effects' write data replaced, an LDH that doesn't wait: all caught. The write's priority over the
mixer can't be reached by the bench (noted in `run-tb.sh`).

| Core | LE | M9K | Setup slack |
|---|---|---|---|
| 0.58 | 8,591 | 46 | +0.097 |
| 0.59, trial fit (seed 2) | 8,699 | 38 | +0.131 |
| 0.59, the cart build (`build-fpga`, seed 2) | 8,776 (57%) | 38 | +0.109 |

**Passed on the cart 2026-11-06** (John: "things seem to work"), with `build\sd\sd2snespga_hx422.bi3`
from this build and every menu ROM rebuilt with the bank ending at `$7E000`.

## Running MC60, no shift registers in block RAM (lean core rev 0.60)

Quartus had put the DAC's MCLK delay, 48 bits, into an M9K of its own (`altshift_taps`).
`AUTO_SHIFT_REGISTER_RECOGNITION` is now off for the whole design (`main.qsf`), so delay chains
stay in registers: 37 of 56 M9K. No RTL changed.

Tried and dropped: the mixer's state decoding, which Quartus makes a 128 x 15 ROM (`WideOr14`,
1 M9K), can't be kept in logic. `AUTO_ROM_RECOGNITION` off for the mixer also turned the weights,
`2^(i/256)` and both microcode ROMs into logic (+2,566 LE, timing failed), `romstyle = "M9K"` on
those tables didn't override it, and `romstyle = "logic"` on the state register crashed Quartus
25.1 (internal error, VRFX).

| Core | LE | M9K | Setup slack |
|---|---|---|---|
| 0.59, the cart build | 8,776 | 38 | +0.109 |
| 0.60, trial fit (seed 2) | 8,615 | 37 | +0.119 |
| 0.60, the cart build (`build-fpga`, seed 2) | 8,773 (57%) | 37 | +0.034 |

Committed before its cart test (John, 2026-11-06: "build 0.60 and commit"). The slack is the
smallest yet; the control engine's ALU into its register file is still the path.

## Running SW1, a core swap mid-game (firmware op 20, core 0.60, a -BringUp core)

The question behind it: can a game change cores at a zone change (a 2D core with the actor
engine, a 3D core with a renderer), and how long does it take? Firmware op 20 (`HX_OP_CORE`)
reloads the FPGA from a core file inside a release: an empty name reloads the game's own core,
`/sd2snes/fpga_hx422.bi3`; any other resolves in the game's folder. A missing file is refused
(`$05`) before `fpga_pgm`, which would return without reconfiguring. The reply's +6..7 is the time
`fpga_pgm` took, in the STM32's 10 ms ticks. The ARM forgets the old core's sequence number after
it, as it does when the menu reconfigures.

The runtime's `hx_core_swap(name, &ms)` turns NMI and HDMA off first (the vblank handler and the
vectors are in the FPGA, and an NMI while it configures would fetch vectors from a bus nothing
drives), waits in WRAM like any release, then runs `hx_init` again: the signature, the release
stub, the ISR, NMI. The engines (the mixer, the actors, the windows, the SRAM's access length) are
the game's to set up again. SRAM and PSRAM aren't the FPGA's; SW1 checks that they keep their
contents.

Build: the core with `-BringUp` (SW1 checks the SRAM with the second bus's checksum engine), the
firmware, `hx422_sw1.sfc`; `g1data.bin` beside it (from the G1 build). The shipping 0.60 core is
kept at `build\corespga_hx422_060.bi3`: copy it back over `fpga_hx422.bi3` afterwards.

Rows: LOAD SRAM 512K, SUM BEFORE, SWAP 1-3 (the status, the ms each took), TICKS AFTER (the tick
counter just after the third: it restarts at 0 when the FPGA configures, so a small value proves a
reload), SUM AFTER (the same 512 KB sums), PSRAM AFTER (16 KB at `$D0:0000`), PING AFTER (the
command window on the new core), MISSING CORE (`$05`) and PING AFTER THAT. Pass: every row OK,
ALL OK.

**Passed on the cart 2026-11-06** (John: "ALL OK"), core 0.60 `-BringUp`: each swap took **about
500 ms** (the ARM's `fpga_pgm`), the tick counter read 13.5 ms just after the third (a real
reload), all eight 64 KB checksums of the second bus matched (SRAM keeps its contents through a
reconfigure: no stray writes while the pins float), and PSRAM kept its pattern. The first run
summed all 512 KB at once and read 0: `g1data.bin`'s whole-bus sums are 0 mod 65,536, so it now
sums 64 KB chunks.

What that means for a 2D core and a 3D core: about half a second at a zone change, with the
second bus's data (meshes, records, delay lines) still there. The mixer stops for the swap and
starts empty, so a game fades the music out and back in around it.

## Running W2, the card loading into PSRAM under a program in work RAM (the game's core, 0.38+)

The question behind it (John, 2026-11-13): streaming from the card into PSRAM with the screen on
once made the backdrop flash, blue as he remembers it; can it be tried again with the program in
work RAM and the screen active? Two things were known. The blue was most likely the release stub's
own "parked" colour (above, "Running T2": dark blue while the 65816 waits in WRAM for the ARM),
which flashed on every load with the screen up until it was made opt-in on 2026-10-22
(`hx_rel_show`). And the cart has shown the parked load (T2, every game since) and a program in
work RAM running frames while a core *reads* PSRAM (W1, docs/3d-core.md); never frames running from
work RAM while the card's DMA *writes* PSRAM.

W2 is that, with no change to the core, the firmware or `hx_load`: its routine takes the stub's
place in work RAM (`snes/w2_load/extra.asm`). It keeps the stub's handshake (BUSY, wait for DONE,
ROM reads back, return), and between BUSY and DONE it runs frames as W1's loop did: it waits for
the vblank's handler (the core's block RAM), waits out the pads' auto-read, reads the pad, writes
the PPU (the backdrop, black again: nothing to see) and counts the frame. Then 64 loads of 960 KB
from `w2data.bin` into PSRAM at `$D0:0000`, each from another place in the file (4 KB further, 16
places in turn, so each load must really write), each checked in part by the 65816 once it is back
in ROM (every 16th page of 256 bytes), the last one whole. Nothing is printed while it runs: the
screen should stay exactly as it is, and anything that flashes is the answer.

Build: `.\snes\build-rom.ps1 -Project w2_load` makes `hx422_w2.sfc` and `w2data.bin` (1,044,480
bytes: byte *p* is `(p + 3 * (p >> 8) + 5 * (p >> 16) + $5B) & $FF`). Copy both into the same
folder on the card and run the ROM. START ends it after the load under way.

Rows, once it is done: LOADS (the loads made, `0040`, and those the ARM failed, `0000`), FRAMES
(the frames run from work RAM inside the loads), TIME (the core's clock over the loads in tenths
of a second, then the frames' own: OK if they agree, so no frame was lost), PARTS (the bytes wrong
in the checks after each load: `0000`), WHOLE (the bytes wrong in the last load, all 960 KB:
`0000`). The same numbers go to the card as `w2res.bin`. Pass: the screen stays still throughout,
the text comes back, every row OK, ALL OK. A red backdrop, frozen: the bus never came back after a
load.

In the emulator (2026-11-13): 64 loads, none failed, 2,560 frames run from work RAM inside them
(40 a load), 42.3 s by the core's clock against the frames' 42.5, PARTS 0, WHOLE 0, ALL OK, and no
warning of a PSRAM read during a release (the emulator reads garbage there, as the cart would). A
planted fault (one byte of `w2data.bin` changed, at `$10005`) is caught: PARTS `0040` (once a
load), WHOLE `0001`, FAIL. It has no electrical truth to tell: the cart's run is the test.

**Passed on the cart 2026-11-13** (John: "ALL ok on w1 and w2 are good"; he ran W1 again too): the
card's DMA can write PSRAM while a program runs frames from work RAM with the screen on.

What it does not show: a core of ours writing PSRAM (no core has a PSRAM write port; the mover
only reads it), and a load while the 3D core reads the world (the card's DMA seizes the bus, so
the core's reader waits for it).
