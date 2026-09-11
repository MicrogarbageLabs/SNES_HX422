# HX-422 bring-up: the core-probe test

The first HX-422 core (rev 0.1) is **stock sd2snes_base plus one signature window**. Nothing else
changes, so it's a safe baseline for adding features one at a time. It lives in its own slot,
`/sd2snes/fpga_hx422.bi3`, and no stock core file is touched.

## Build

From PowerShell at the repo root (Quartus 25.1std, MSYS2 mingw64 with arm-none-eabi-gcc, cc65):

```powershell
git submodule update --init
.\tools\build-fpga.ps1 -Core mini     # boot core the firmware embeds (once)
.\tools\build-fpga.ps1                # HX-422 core   -> build\sd\sd2snes\fpga_hx422.bi3
$env:TMP=$env:TEMP='C:\mgtmp'; & C:\msys64\usr\bin\bash.exe firmware/build-firmware.sh
                                      # firmware     -> build\sd\sd2snes\firmware.stm (+ .img)
.\snes\build-probe.ps1                # probe ROM    -> build\sd\hx422\hx422_probe.sfc
```

`build\sd\` mirrors the SD card layout. Reproducibility check: the rebuilt `fpga_mini.bi3` is
byte-identical to the one in the HX-421 tree that's been running on the cart.

## What the firmware changes

`firmware/sd2snes-hx422.patch` touches three files. It adds `FPGA_HX422` →
`/sd2snes/fpga_hx422.bi3`, a `has_hx422` flag (cleared in `smc_id` along with the other flags),
and one detection branch: **map `$30` + carttype `$E3` → the HX-422 core.** Every other ROM loads
exactly as on stock. The firmware is built out-of-tree (`git archive` of the pinned submodule into
`build/firmware/`), so `third_party/sd2snes` is never modified.

Flashing it **replaces the HX-421 media firmware**. HX-421 ROMs (carttype `$E4`) will then load the
stock base core until you reflash an HX-421 build.

## On the cart

1. **Back up** `/sd2snes/firmware.stm` and `/sd2snes/firmware.img` (whichever exist).
2. Copy `build\sd\sd2snes\firmware.stm`, `firmware.img` and `fpga_hx422.bi3` into `/sd2snes/`.
   HX-421 testing found the FXPak Pro flashing from `firmware.stm`; an earlier session saw it take
   `firmware.img`. Both are the same file, so copy both.
3. Copy `build\sd\hx422\hx422_probe.sfc` anywhere browsable.
4. **Cold-boot.** The flash is silent. Confirm it took: the menu's firmware version must read
   **`20260911124952`** (or whatever timestamp your build printed).
5. Run `hx422_probe.sfc`.

## Reading the result

| Screen | Meaning |
|---|---|
| `READ 72 88 52 50 / 50 0 1 165`, `HX422 CORE LOADED`, `REV 0 1`, FRAMES climbing, ERRS 0 | **Pass.** The firmware picked the core, our logic answers the window, and the SNES runs from ROM normally on it. |
| Same, but ERRS climbing | The core loaded but window reads are flaky under continuous ROM execution. Note the rate. |
| `READ 72 88 52 50 ...`, `HX421 CORE NOT 422` | The slot has an HX-421 bitstream. Recopy `fpga_hx422.bi3`. |
| All 255, `STOCK CORE` | The firmware didn't flash (check the version) or `fpga_hx422.bi3` is missing. A *missing* file leaves the previous core loaded. |
| Hangs on "Loading ..." | The core file exists but didn't configure. Rebuild and recopy; the packer verifies itself, so suspect a truncated copy. |

The probe runs from ROM with NMI off and polls vblank. FRAMES counts frames (wraps at 65535); ERRS
counts window reads that differ from the first (64 passes × 8 bytes per frame).

## Emulator twins

`build\snes\hx422_probe_emu_stock.sfc` and `hx422_probe_emu_422.sfc` are carttype `$00` copies. The
`_422` twin has the signature baked into ROM, so bsnes-plus shows the pass screen and the soak loop.
They test the probe's own code, not the core. Both were checked in bsnes-plus.
