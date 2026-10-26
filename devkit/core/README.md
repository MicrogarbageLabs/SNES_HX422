# devkit/core: the HX-422 core and firmware

Put these three files here. `build.ps1` copies them to `out/sd/sd2snes/` on
every build:

| File | What it is |
|---|---|
| `fpga_hx422.bi3` | the HX-422 FPGA core. The firmware loads it for any ROM whose header says map `$31`, carttype `$E3` |
| `firmware.img`, `firmware.stm` | the FXPak Pro firmware with the HX-422's file and stream service |

In the repo they're built by `tools/build-fpga.ps1` and the firmware build
(`docs/bringup.md`), which write `build/sd/sd2snes/`. While this folder is
empty, `build.ps1` takes them from there.

The runtime reads the core's signature at start-up (`hx_sig_ok`,
`hx_core_rev`). The templates print an error on screen when it's missing
or wrong, rather than misbehaving. A game that needs a certain core
revision should check `hx_core_rev` the same way.
