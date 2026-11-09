# vlc-hxv: play .hxv clips in VLC

A VLC 3.0 plugin (`libhxv_plugin.dll`) that plays HX-422 FMV files on the PC, so a
clip can be previewed without copying it to the cart:

- 200 mode (header version 5, `hx422_fmvpack.c`)
- 192hq film (version 3/4, `hx422_fmv2l_pack.c`), with subtitles and the box
- 3D engine clips (version 4, `r3d_hxv.c`)

Each soundtrack is a VLC audio track, and each subtitle track is a VLC
subtitle track (Audio / Subtitle menus, or `--audio-track N` / `--sub-track N`).
Language tags from `--audiolang` / `--sublang` show up in the menus.

## How it decodes

It doesn't use a codec of its own. The demuxer replays each record into a
model of VRAM and CGRAM the way the cart's DMA does: the header's run table for
192hq and 3D clips, the part table for 200 mode. It then draws the frame through a
Mode 1 PPU model:

- BG1 4bpp.
- BG3 gray added to BG1 + the backdrop, clamped.
- The box: no gray on its lines, and the area inside it at half brightness.
- A 3D clip in colour families (header +221, `r3d_ref -fam`): BG3 *subtracted* from BG1 + the
  backdrop, clamped at 0, COLDATA where BG3 is 0, then the master brightness. COLDATA and the
  brightness are each record's 4 bytes before V0's runs. Checked bit-exact against the model's
  previews.
- The sky's gradient (header +222, `r3d_ref -skybg2`): where BG1 is 0, each line's own backdrop
  colour, outside the colour math. It comes from the WRAM table the record's target-2 run fills (the
  cart's HDMA channel 5 writes CGRAM 0 from it every line). It matches the model's previews to within
  1/255.

Because everything comes from the header, a new VRAM layout plays as long as its
header describes it. Subtitles go to a small subtitle decoder in the same DLL as
RGBA regions. The picture uses the SNES's 8:7 pixel aspect (`--hxv-square` for
square pixels).

It was checked against `hx422_fmv2l_play`. On `fmv192font` (both subtitle tracks,
box on), all 600 frames are bit-exact, including after a seek. Soundtrack 1 of
`fmv192.hxv` is sample-exact against its `hxa1` chunk.

## Build / run

    .\tools\vlc-hxv\build.ps1            # -> build\vlc-hxv\plugins\demux\libhxv_plugin.dll
    .\tools\vlc-hxv\build.ps1 -Install   # also copy into VLC (admin prompt) for double-click use

On the first build the script fetches the SDK matching the installed VLC into
`C:\mgtmp\vlcsdk`. It needs MSYS2 mingw64 gcc and 7-Zip.

To run it without installing:

    $env:VLC_PLUGIN_PATH = "$PWD\build\vlc-hxv\plugins"
    & "C:\Program Files\VideoLAN\VLC\vlc.exe" build\sd\hx422\r3d.hxv

## Options

| option | default | |
|---|---|---|
| `--hxv-sub N` | 0 | subtitle track selected at open (-1 none) |
| `--[no-]hxv-box` | on | the half-brightness box behind subtitles |
| `--hxv-square` | off | square pixels instead of 8:7 |
| `--hxv-dump F` | | test: write every frame (picture + selected subtitle, as the cart composites it) as raw RGB24 |

If VLC is updated, rebuild: the plugin ABI is tied to the 3.0.x SDK.
