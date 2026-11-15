<#
  build-rom.ps1 -- build an HX-422 test ROM with PVSnesLib's compiler.

    .\snes\build-rom.ps1 -Project t1_ping
    .\snes\build-rom.ps1 -Project t2_load
    .\snes\build-rom.ps1 -Project t3_files
    .\snes\build-rom.ps1 -Project t4_vblank
    .\snes\build-rom.ps1 -Project g0_sram2     # lean-audio G0: the second bus
    .\snes\build-rom.ps1 -Project g1_sdload    # lean-audio G1: SD -> the second bus (+ g1data.bin)
    .\snes\build-rom.ps1 -Project g2_mix       # lean-audio G2: the mixer sound board (+ g2sfx.bin)
    .\snes\build-rom.ps1 -Project g2b_formats  # lean-audio: SFX from WAVs, IMA ADPCM + 8-bit (+ g2b*.wav)
    .\snes\build-rom.ps1 -Project g4_full      # lean-audio G4: everything at once (+ g3song, g2b*, g4voice.wav, g4asset.bin)
    .\snes\build-rom.ps1 -Project g3_stream    # lean-audio G3: one stream end to end (+ g3song.bin)
    .\snes\build-rom.ps1 -Project ex_sfx       # hxaudio example: sound effects, the bank, pan, pitch, loops
    .\snes\build-rom.ps1 -Project ex_music     # hxaudio example: music, volume, fades, asset loads under it
    .\snes\build-rom.ps1 -Project ex_voice     # hxaudio example: voice lines from any frame, a mouth
    .\snes\build-rom.ps1 -Project game_skeleton  # hxaudio: a game's frame loop with all of it
    .\snes\build-rom.ps1 -Project a1_sort      # actor engine A1: the depth sort by hand (+ a1frames.bin)
    .\snes\build-rom.ps1 -Project a2_flicker   # actor engine A2: flicker, pinned, pairs (+ a1frames.bin)
    .\snes\build-rom.ps1 -Project a3_collide   # actor engine A3: collision, masks, contacts (+ a3frames.bin)
    .\snes\build-rom.ps1 -Project m71_floor  # the mode 7 unit: a floor, HDMA from the unit, PROJECT, POINT_AT, core rev 0.48
    .\snes\build-rom.ps1 -Project m1_mul      # the hardware multiplier, core rev 0.35
    .\snes\build-rom.ps1 -Project vq1_budget  # what fits in vblank through the video queue
    .\snes\build-rom.ps1 -Project mv1_mover   # the PSRAM -> cart SRAM mover, core rev 0.38
    .\snes\build-rom.ps1 -Project sw1_swap    # a core swap mid-game: its time, SRAM and PSRAM kept (firmware op 20, a -BringUp core)
    .\snes\build-rom.ps1 -Project ps1_alloc   # PSRAM placement (hx_psram_*) and the data region's 32-bit masks
    .\snes\build-rom.ps1 -Project sf1_handles # sound handles, loops, pitch, the bank kept over an FMV, core rev 0.45 (+ sf1*.wav, g2bone, g2bpcm8, g2bloop, g3song)
    .\snes\build-rom.ps1 -Project fx1_effects # the echo and the reverb, core rev 0.49 (+ g2bone, g2bpcm8, g3song)
    .\snes\build-rom.ps1 -Project vc1_live    # live voice control: volume, pan, pitch every frame (+ g2bloop, g2bone)
    .\snes\build-rom.ps1 -Project fs1_stream  # the FMV stream port, core rev 0.36
    .\snes\build-rom.ps1 -Project fs2_engine  # the two-layer FMV loop on known data, core rev 0.36
    .\snes\build-rom.ps1 -Project r3d_game    # the 3D core live: walk, board the airship, fly (PC emulator for now: emu/)
    .\snes\build-rom.ps1 -Project c3_core     # the 3D core, step 1: swap it in, its windows, back (+ fpga_hx422_3d.bi3, build-fpga -Core3D)
    .\snes\build-rom.ps1 -Project c4_deliver  # the 3D core, step 2: it fills the player's ring itself, a test pattern (+ r3dlive.hxv)
    .\snes\build-rom.ps1 -Project c5_scene   # the 3D core, step 3a: its back end renders a scene of the model's triangles (+ r3dscene.tri; the 3a core)
    .\snes\build-rom.ps1 -Project c6_setup   # the 3D core, step 3b: it sets up and renders a scene of camera-space triangles (+ r3dvert.vtx)
    .\snesuild-rom.ps1 -Project c7_look    # the 3D core, the demo's step 1: scenes of the current look, the colour families (+ r3dlook0-5.vf2; the R3F2 core)
    .\snesuild-rom.ps1 -Project w1_wram    # a program running from work RAM while the mover reads PSRAM without a pause (the 3D world in PSRAM rests on it)
    .\snes\build-rom.ps1 -Project w2_load     # the card loads into PSRAM while a program runs frames from work RAM, the screen on (+ w2data.bin)
    .\snes\build-rom.ps1 -Project menu        # every test ROM from one menu; RESET comes back to it

  Produces build\sd\hx422\hx422_<project>.sfc (HiROM, map $31, carttype
  $E3), plus the known files the tests use: t2data.bin for t2_load;
  t3in.bin and t3out_expected.bin (what the test's t3out.bin must match
  byte for byte on a PC) for t3_files.

  PVSnesLib is the development base only: its compiler, assembler and
  linker, plus libtcc for the compiler's own helper routines. The C
  compiler is -Tcc, else $env:HX_TCC, else our 816-tcc fork when it's
  built next to the repo (..\816-tcc\816-tcc.exe), else PVSnesLib's. None of its
  runtime is linked, so the ROM has our start-up code, our vectors and no
  NMI handler beyond a stub (docs/api.md).

  Everything runs from the repo root with RELATIVE paths on purpose:
  PowerShell 5.1 mangles native arguments containing spaces, and this
  repo lives under a path that has one. Absolute paths made wla fail with
  INTERNAL_PHASE_1 while the same command worked from a shell.
#>
param(
    [ValidateSet("t1_ping", "t2_load", "t3_files", "t4_vblank", "g0_sram2", "g1_sdload", "g2_mix", "g2b_formats", "g3_stream", "g3b_burst", "g4_full", "ex_sfx", "ex_music", "ex_voice", "ex_fmv", "game_skeleton", "a1_sort", "a2_flicker", "a3_collide", "m71_floor", "m1_mul", "mv1_mover", "sw1_swap", "ps1_alloc", "sf1_handles", "fx1_effects", "vc1_live", "vq1_budget", "fs1_stream", "fs2_engine", "fmv_demo", "fmv_game", "r3d_play", "r3d_game", "c3_core", "c4_deliver", "c5_scene", "c6_setup", "c7_look", "w1_wram", "w2_load", "menu", "cmd_test", "cmd_world", "sky_clock", "mul_bench")]
    [string] $Project = "t2_load",
    [string] $PvsneslibHome = $(if ($env:PVSNESLIB_HOME) { $env:PVSNESLIB_HOME } else { Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) "pvsneslib_450_64b_windows\pvsneslib" }),
    [string] $Tcc,
    [switch] $NoHwMul,
    # Cart RAM: the C globals in PSRAM bank $CartRam, the first $CartRamSize
    # bytes of it (hex), DB pointing there (816-tcc fork's -mcartram; hx422.h
    # HX_WRAM keeps one in WRAM). On unless -NoCartRam, or PVSnesLib's compiler.
    [string] $CartRam = "C8",
    [string] $CartRamSize = "10000",
    [switch] $NoCartRam
)
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Split-Path -Parent $here
function Step($m) { Write-Host "build-rom: $m" -ForegroundColor Cyan }

$bin    = Join-Path $PvsneslibHome "devkitsnes\bin"
$tools  = Join-Path $PvsneslibHome "devkitsnes\tools"
$tcc    = @($Tcc, $env:HX_TCC, (Join-Path (Split-Path -Parent $repo) "816-tcc\816-tcc.exe"), (Join-Path $bin "816-tcc.exe")) |
    Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
if (-not $tcc) { $tcc = Join-Path $bin "816-tcc.exe" }
$wla    = Join-Path $bin "wla-65816.exe"
$link   = Join-Path $bin "wlalink.exe"
# 816-opt: the fork's (816-tcc\tools\816-opt, upstream 2.0 + fixes; takes -i/-o) when
# it's built, else PVSnesLib's 4.5 (writes to stdout)
$optFork = Join-Path (Split-Path -Parent $repo) "816-tcc\tools\816-opt\816-opt.exe"
$opt    = if (Test-Path $optFork) { $optFork } else { Join-Path $tools "816-opt.exe" }
$ctf    = Join-Path $tools "constify.exe"
$libtcc = Join-Path $PvsneslibHome "pvsneslib\lib\HiROM_FastROM\libtcc.obj"
$pvinc  = Join-Path $PvsneslibHome "pvsneslib\include"
foreach ($t in @($tcc, $wla, $link, $opt, $ctf, $libtcc)) {
    if (-not (Test-Path $t)) { throw "missing: $t (pass -PvsneslibHome)" }
}

# Relative to the repo root, which is where every tool is run from.
$obj = "build\snes\$Project"
$sd  = "build\sd\hx422"
$rt  = "snes\hxrt"
$src = "snes\$Project"

# These tools print progress to stderr. Under $ErrorActionPreference Stop
# PowerShell turns that into a fatal error record even when the tool
# succeeded, so the exit code is what decides here.
function Invoke-Tool($exe, $argv, $what) {
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try { & $exe @argv } finally { $ErrorActionPreference = $prev }
    if ($LASTEXITCODE -ne 0) { throw "$what failed ($exe)" }
}

# Captured rather than redirected: PowerShell's > adds a BOM, and wla
# rejects a BOM on the first directive.
function Invoke-ToolToFile($exe, $argv, $what, $path) {
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try { $out = & $exe @argv } finally { $ErrorActionPreference = $prev }
    if ($LASTEXITCODE -ne 0) { throw "$what failed ($exe)" }
    [IO.File]::WriteAllLines((Join-Path $repo $path), [string[]]$out, [Text.Encoding]::ASCII)
}

Push-Location $repo
try {
    New-Item -ItemType Directory -Force $obj, $sd | Out-Null
    $objs = @()

    # libtcc (the compiler's helper routines): with the fork, its copy
    # (..\816-tcc\lib816, fixed for cart RAM), assembled for this memory map
    # below; else the install's, whose path has spaces: stage a copy so the
    # linkfile can name it relatively.
    $fork = $tcc -notlike "*pvsneslib*"
    $libtccFork = "..\816-tcc\lib816\libtcc.asm"
    if (-not ($fork -and (Test-Path $libtccFork))) {
        Copy-Item $libtcc (Join-Path $obj "libtcc.obj") -Force
    }

    # A build stamp each ROM prints on screen, so "I copied it" can be
    # checked rather than assumed. Built with concatenation, not escapes:
    # a \" inside a double-quoted PowerShell string is a parse error.
    $stamp = (Get-Date).ToString("MMdd HHmm")
    $idline = '#define HX_BUILD "' + $stamp + '"'
    [IO.File]::WriteAllLines((Join-Path $repo (Join-Path $rt "build_id.h")),
        [string[]]@('/* generated by build-rom.ps1 */', $idline),
        [Text.Encoding]::ASCII)
    Step "build stamp $stamp"
    Step "compiler $tcc"
    # The fork multiplies on the cart's multiplier (-mhx422) unless -NoHwMul;
    # PVSnesLib's compiler doesn't know the option.
    $mulflag = @()
    if (-not $NoHwMul -and $tcc -notlike "*pvsneslib*") { $mulflag = @("-mhx422"); Step "multiplies: the HX-422 multiplier (-mhx422)" }
    # Cart RAM: the compiler's -mcartram, and every assembly file told the
    # bank and size (crt0 and isr.asm set DB to it; the rest ignore them)
    $wladefs = @()
    if (-not $NoCartRam -and $fork) {
        $mulflag += @("-mcartram=$CartRam")
        $wladefs = @("-DHX_CARTRAM=`$$CartRam", "-DHX_CARTRAM_SIZE=`$$CartRamSize")
        Step "globals: cart RAM, `$$($CartRam):0000 + `$$CartRamSize (-mcartram=$CartRam)"
    }
    Step "optimizer $opt"

    # ---- C sources: tcc -> 816-opt -> constify -> wla ----
    # The examples and the game skeleton also build the hxaudio library
    # (snes\hxaudio). Its files assemble against asmhdr\hdr.asm, the memory
    # map alone: the project's hdr.asm, with the ROM header, goes in once.
    $lib = "snes\hxaudio"
    $cfiles = @(@{ c = "$src\main.c"; name = "main"; hdr = $src })
    if ($Project -eq "sky_clock") { $cfiles += @{ c = "$src\sky.c"; name = "sky"; hdr = $src } }
    if ($Project -like "ex_*" -or $Project -like "a?_*" -or $Project -eq "game_skeleton" -or $Project -eq "fs2_engine" -or $Project -eq "fmv_demo" -or $Project -eq "fmv_game" -or $Project -eq "r3d_play" -or $Project -eq "r3d_game" -or $Project -eq "c3_core" -or $Project -eq "c4_deliver" -or $Project -eq "c5_scene" -or $Project -eq "c6_setup" -or $Project -eq "c7_look" -or $Project -eq "cmd_test" -or $Project -eq "cmd_world" -or $Project -eq "sky_clock" -or $Project -eq "mul_bench" -or $Project -eq "sf1_handles" -or $Project -eq "fx1_effects" -or $Project -eq "vc1_live" -or $Project -eq "ps1_alloc" -or $Project -eq "sw1_swap") {
        foreach ($l in @("hx_cmd", "hx_bank", "hx_sfx", "hx_stream", "hx_frame", "hx_fmv", "hx_fmv2", "hx_fx", "hx_map", "hx_box")) {
            $cfiles += @{ c = "$lib\$l.c"; name = $l; hdr = "$lib\asmhdr" }
        }
    }
    foreach ($f in $cfiles) {
        $name = $f.name
        $c   = $f.c
        $ps  = "$obj\$name.ps"
        $asp = "$obj\$name.asp"
        $asm = "$obj\$name.asm"
        $o   = "$obj\$name.obj"
        Step "compiling $c"
        Invoke-Tool $tcc (@("-Wall") + $mulflag + @("-I", $rt, "-I", $lib, "-I", $pvinc, "-c", $c, "-H", "-F", "-o", $ps)) "816-tcc"
        if ($opt -eq $optFork) { Invoke-Tool $opt @("-q", "-i", $ps, "-o", $asp) "816-opt" }
        else { Invoke-ToolToFile $opt @($ps) "816-opt" $asp }
        Invoke-Tool $ctf @($c, $asp, $asm) "constify"
        # -I both: the generated assembly includes hdr.asm (project, or the
        # library's), which includes memmap.asm (runtime).
        Invoke-Tool $wla (@("-d", "-s", "-x") + $wladefs + @("-I", $f.hdr, "-I", $rt, "-o", $o, $asm)) "wla-65816"
        $objs += $o
    }

    # ---- runtime assembly ----
    foreach ($a in @("crt0", "hxrt", "text", "release", "isr", "mover", "sfxhw", "apu", "gfx", "map", "fmv", "fmv2", "actor")) {
        $o = "$obj\$a.obj"
        Step "assembling $a.asm"
        Invoke-Tool $wla (@("-d", "-s", "-x") + $wladefs + @("-I", $rt, "-o", $o, "$rt\$a.asm")) "wla-65816"
        $objs += $o
    }
    if (Test-Path "$src\extra.asm") {                    # a project's own assembly (w1_wram: its work-RAM routine)
        Step "assembling $src\extra.asm"
        Invoke-Tool $wla (@("-d", "-s", "-x") + $wladefs + @("-I", $rt, "-o", "$obj\extra.obj", "$src\extra.asm")) "wla-65816"
        $objs += "$obj\extra.obj"
    }
    if ($fork -and (Test-Path $libtccFork)) {
        Step "assembling libtcc.asm (816-tcc fork)"
        Invoke-Tool $wla (@("-d", "-s", "-x", "-DHIROM", "-DFASTROM") + $wladefs + @("-I", "snes\hxaudio\asmhdr", "-I", $rt, "-o", "$obj\libtcc.obj", $libtccFork)) "wla-65816"
    }

    # ---- link ----
    $linkfile = "$obj\linkfile"
    $lines = @("[objects]") + $objs + @("$obj\libtcc.obj")
    [IO.File]::WriteAllLines((Join-Path $repo $linkfile), [string[]]$lines, [Text.Encoding]::ASCII)
    # Short, stable ROM names: the card already carries hx422_t1.sfc.
    $romname = @{ "t1_ping" = "hx422_t1"; "t2_load" = "hx422_t2"; "t3_files" = "hx422_t3"; "t4_vblank" = "hx422_t4"; "g0_sram2" = "hx422_g0"; "g1_sdload" = "hx422_g1"; "g2_mix" = "hx422_g2"; "g2b_formats" = "hx422_g2b"; "g3_stream" = "hx422_g3"; "g3b_burst" = "hx422_g3b"; "g4_full" = "hx422_g4"; "ex_sfx" = "hx422_exsfx"; "ex_music" = "hx422_exmus"; "ex_voice" = "hx422_exvoi"; "ex_fmv" = "hx422_exfmv"; "game_skeleton" = "hx422_game"; "a1_sort" = "hx422_a1"; "a2_flicker" = "hx422_a2"; "a3_collide" = "hx422_a3"; "m71_floor" = "hx422_m71"; "m1_mul" = "hx422_m1"; "vq1_budget" = "hx422_vq1"; "mv1_mover" = "hx422_mv1"; "sw1_swap" = "hx422_sw1"; "ps1_alloc" = "hx422_ps1"; "sf1_handles" = "hx422_sf1"; "fx1_effects" = "hx422_fx1"; "vc1_live" = "hx422_vc1"; "fs1_stream" = "hx422_fs1"; "fs2_engine" = "hx422_fs2"; "fmv_demo" = "hx422_fmvdemo"; "fmv_game" = "hx422_fmvgame"; "r3d_play" = "hx422_r3d"; "r3d_game" = "hx422_r3dg"; "c3_core" = "hx422_c3"; "c4_deliver" = "hx422_c4"; "c5_scene" = "hx422_c5"; "c6_setup" = "hx422_c6"; "c7_look" = "hx422_c7"; "w1_wram" = "hx422_w1"; "w2_load" = "hx422_w2"; "menu" = "hx422_menu"; "cmd_test" = "hx422_cmd_test"; "cmd_world" = "hx422_cmd_world"; "sky_clock" = "hx422_sky_clock"; "mul_bench" = "hx422_mul_bench" }[$Project]
    $out = "$sd\$romname.sfc"
    Step "linking $romname.sfc"
    Invoke-Tool $link @("-d", "-s", "-v", "-A", "-c", $linkfile, $out) "wlalink"
    if ($wladefs.Count) {
        # the globals must end inside the cart RAM area: the last label in
        # its bank (the linker only knows the slot's 64 KB)
        $bank = [Convert]::ToInt32($CartRam, 16)
        $size = [Convert]::ToInt32($CartRamSize, 16)
        $top = 0
        foreach ($l in Get-Content ([IO.Path]::ChangeExtension($out, ".sym"))) {
            if ($l -match '^[0-9a-fA-F]{2}([0-9a-fA-F]{2})([0-9a-fA-F]{4}) ') {      # 00BBAAAA name
                if ([Convert]::ToInt32($matches[1], 16) -eq $bank) {
                    $a = [Convert]::ToInt32($matches[2], 16)
                    if ($a -gt $top) { $top = $a }
                }
            }
        }
        if ($top -ge $size) { throw ("cart RAM: a global at `$$CartRam`:{0:X4}, past the area's `${1:X} bytes (-CartRamSize)" -f $top, $size) }
        Step ("cart RAM: globals up to `$$CartRam`:{0:X4} of `${1:X}" -f $top, $size)
    }

    # ---- A1's frame descriptor, loaded onto the second bus: one 16x16
    # box-only frame (stride 0), mask box and sprite both at (-8, -16) from
    # the actor's (x, y), so the sprite's bottom edge sits on y. ----
    if ($Project -eq "a1_sort" -or $Project -eq "a2_flicker") {
        $d = [byte[]](16, 16, 0, 0xF8, 0xF0, 0xF8, 0xF0, 0)
        [IO.File]::WriteAllBytes((Join-Path $repo "$sd\a1frames.bin"), $d)
        Step "wrote $sd\a1frames.bin (8 bytes)"
    }

    # ---- A3's frames: seven shapes, each as a pixel frame and a 2x2-cell
    # frame (for HX_AE_OPT_COARSE). The file starts with 7 x (u16 pixel
    # offset, u16 cell offset); the ROM loads it twice, onto the second bus
    # for the engine and into PSRAM, where it draws the sprites from the
    # same mask bits. Shapes: 0 orb 16, 1 dot 16, 2 ring 32 (a hole in the
    # middle), 3 diagonal bar 32, 4 box-only square 32, 5 plus 32, 6 the
    # contact cursor (box-only 1x1, sprite at -7,-7). Mask and sprite both
    # at (-S/2, -S): the sprite's bottom edge on the actor's feet. ----
    if ($Project -eq "a3_collide") {
        $sizes = @(16, 16, 32, 32, 32, 32, 16)
        function A3Pix([int]$s, [int]$x, [int]$y) {
            switch ($s) {
                0 { $dx = 2 * $x - 15; $dy = 2 * $y - 15; return ($dx * $dx + $dy * $dy) -le 225 }
                1 { $dx = 2 * $x - 15; $dy = 2 * $y - 15; return ($dx * $dx + $dy * $dy) -le 49 }
                2 { $dx = 2 * $x - 31; $dy = 2 * $y - 31; $d = $dx * $dx + $dy * $dy; return ($d -gt 324) -and ($d -le 961) }
                3 { return [Math]::Abs($x - $y) -le 2 }
                5 { return (($x -ge 12) -and ($x -le 19)) -or (($y -ge 12) -and ($y -le 19)) }
            }
            return $true
        }
        $bytes = New-Object System.Collections.Generic.List[byte]
        for ($i = 0; $i -lt 28; $i++) { $bytes.Add(0) }
        for ($s = 0; $s -lt 7; $s++) {
            $size = $sizes[$s]
            foreach ($coarse in 0, 1) {
                $at = $bytes.Count
                $bytes[$s * 4 + $coarse * 2] = [byte]($at -band 0xFF)
                $bytes[$s * 4 + $coarse * 2 + 1] = [byte]($at -shr 8)
                if ($s -eq 6) {
                    foreach ($b in 1, 1, 0, 0, 0, 0xF9, 0xF9, 0) { $bytes.Add([byte]$b) }
                    continue
                }
                $w = if ($coarse) { $size / 2 } else { $size }
                $stride = if ($s -eq 4) { 0 } else { [int][Math]::Floor(($w + 7) / 8) }
                $off = [byte]((256 - $size / 2) -band 0xFF)
                $offy = [byte]((256 - $size) -band 0xFF)
                foreach ($b in $w, $w, $stride, $off, $offy, $off, $offy, 0) { $bytes.Add([byte]$b) }
                for ($r = 0; $r -lt $w; $r++) {
                    for ($k = 0; $k -lt $stride; $k++) {
                        $v = 0
                        for ($c = 0; $c -lt 8; $c++) {
                            $x = $k * 8 + $c
                            if ($coarse) {
                                $on = (A3Pix $s (2 * $x) (2 * $r)) -or (A3Pix $s (2 * $x + 1) (2 * $r)) -or
                                      (A3Pix $s (2 * $x) (2 * $r + 1)) -or (A3Pix $s (2 * $x + 1) (2 * $r + 1))
                            } else {
                                $on = A3Pix $s $x $r
                            }
                            if ($on) { $v = $v -bor (0x80 -shr $c) }
                        }
                        $bytes.Add([byte]$v)
                    }
                }
            }
        }
        [IO.File]::WriteAllBytes((Join-Path $repo "$sd\a3frames.bin"), $bytes.ToArray())
        Step "wrote $sd\a3frames.bin ($($bytes.Count) bytes)"
    }

    # ---- the known file T2 loads: byte i = (i * 13 + 7) & 0xFF ----

    if ($Project -eq "t2_load") {
        $n = 32768
        $d = New-Object byte[] $n
        for ($i = 0; $i -lt $n; $i++) { $d[$i] = [byte]((($i * 13) + 7) -band 0xFF) }
        [IO.File]::WriteAllBytes((Join-Path $repo "$sd\t2data.bin"), $d)
        Step "wrote $sd\t2data.bin ($n bytes)"
    }

    # ---- the known file W2 loads, 1,044,480 bytes: byte p = (p + 3 * (p >> 8) + 5 * (p >> 16) + $5B) & $FF ----
    if ($Project -eq "w2_load") {
        $n = 0xFF000
        $d = New-Object byte[] $n
        for ($i = 0; $i -lt $n; $i++) { $d[$i] = [byte](((($i -band 0xFF) + 3 * (($i -shr 8) -band 0xFF) + 5 * ($i -shr 16)) + 0x5B) -band 0xFF) }
        [IO.File]::WriteAllBytes((Join-Path $repo "$sd\w2data.bin"), $d)
        Step "wrote $sd\w2data.bin ($n bytes)"
    }

    # ---- T3's files. Input byte i = ((i*7+3) & 0xFF) xor ((i >> 8) & 0xFF).
    # The expected output is what the test writes: the input with bytes
    # $1000-$13FF xor $5A, then 16 bytes $A0..$AF patched in at $2001 by a
    # second, unaligned write that must not truncate the file.
    if ($Project -eq "t3_files") {
        $n = 16384
        $d = New-Object byte[] $n
        for ($i = 0; $i -lt $n; $i++) { $d[$i] = [byte](((($i * 7) + 3) -band 0xFF) -bxor (($i -shr 8) -band 0xFF)) }
        [IO.File]::WriteAllBytes((Join-Path $repo "$sd\t3in.bin"), $d)
        $e = [byte[]]$d.Clone()
        for ($i = 0x1000; $i -lt 0x1400; $i++) { $e[$i] = [byte]($e[$i] -bxor 0x5A) }
        for ($i = 0; $i -lt 16; $i++) { $e[0x2001 + $i] = [byte](0xA0 + $i) }
        [IO.File]::WriteAllBytes((Join-Path $repo "$sd\t3out_expected.bin"), $e)
        Step "wrote $sd\t3in.bin and t3out_expected.bin ($n bytes each)"
    }

    # ---- G1's file: 512 KB, loaded whole into the second bus. Byte i is
    # ((lo ^ (mid * 3)) + hi * 5 + $5B) & $FF, with lo/mid/hi the bytes of i,
    # which is what the ROM's f() computes from a window page and offset. ----
    if ($Project -eq "g1_sdload") {
        $n = 524288
        $d = New-Object byte[] $n
        for ($i = 0; $i -lt $n; $i++) {
            $lo = $i -band 0xFF; $mid = ($i -shr 8) -band 0xFF; $hi = ($i -shr 16) -band 0xFF
            $d[$i] = [byte]((($lo -bxor (($mid * 3) -band 0xFF)) + $hi * 5 + 0x5B) -band 0xFF)
        }
        [IO.File]::WriteAllBytes((Join-Path $repo (Join-Path $sd "g1data.bin")), $d)
        Step "wrote g1data.bin ($n bytes)"
    }

    # ---- G2's sound bank, loaded onto the second bus with LOAD2. Offsets match
    # snes/g2_mix/main.c. 16-bit signed little-endian; 8-bit UNSIGNED, as a
    # WAV stores it (the mixer reads 8-bit unsigned since core rev 0.30).
    if ($Project -eq "g2_mix") {
        $n = 0x23080
        $d = New-Object byte[] $n
        function Put16([int]$at, [double]$v) {
            $s = [int][Math]::Round([Math]::Max(-32768, [Math]::Min(32767, $v)))
            $d[$at] = [byte]($s -band 0xFF); $d[$at + 1] = [byte](($s -shr 8) -band 0xFF)
        }
        function Put8([int]$at, [double]$v) {
            $s = [int][Math]::Round([Math]::Max(-128, [Math]::Min(127, $v)))
            $d[$at] = [byte](($s + 128) -band 0xFF)
        }
        # pluck: 16-bit 22,050 Hz, 1 s, 440 Hz, decaying
        for ($i = 0; $i -lt 22050; $i++) {
            $t = $i / 22050.0
            Put16 (0x00000 + 2 * $i) (26000 * [Math]::Sin(2 * [Math]::PI * 440 * $t) * [Math]::Exp(-3 * $t))
        }
        # blip: 8-bit 11,025 Hz, 0.25 s, 880 Hz square, linear decay
        for ($i = 0; $i -lt 2756; $i++) {
            $t = $i / 11025.0
            $sq = if (([Math]::Floor(2 * 880 * $t) % 2) -eq 0) { 1 } else { -1 }
            Put8 (0x0B000 + $i) (90 * $sq * (1 - $i / 2756.0))
        }
        # stereo: 16-bit 44,100 Hz, 0.5 s, LEFT 330 Hz, RIGHT 440 Hz; whole
        # cycles both sides, so it loops without a click
        for ($i = 0; $i -lt 22050; $i++) {
            $t = $i / 44100.0
            Put16 (0x0C000 + 4 * $i)     (14000 * [Math]::Sin(2 * [Math]::PI * 330 * $t))
            Put16 (0x0C000 + 4 * $i + 2) (14000 * [Math]::Sin(2 * [Math]::PI * 440 * $t))
        }
        # noise: 8-bit 8,000 Hz, 0.3 s, decaying
        $r = 12345
        for ($i = 0; $i -lt 2400; $i++) {
            $r = ($r * 1103515245 + 12345) -band 0x7FFFFFFF
            $nz = (($r -shr 16) -band 0xFF) - 128
            Put8 (0x22000 + $i) ($nz * [Math]::Exp(-10 * $i / 8000.0))
        }
        # one cycle of sine, 64 samples, for the bend
        for ($i = 0; $i -lt 64; $i++) {
            Put16 (0x23000 + 2 * $i) (24000 * [Math]::Sin(2 * [Math]::PI * $i / 64.0))
        }
        [IO.File]::WriteAllBytes((Join-Path $repo (Join-Path $sd "g2sfx.bin")), $d)
        Step "wrote g2sfx.bin ($n bytes)"
    }

    # ---- G3's song, g3song.wav: a plain 44.1 kHz stereo 16-bit WAV with the
    # usual 44-byte header, so nothing in it is sector-aligned -- streams
    # read any offset. 6 s: a 2 s intro (a rising arpeggio on both sides),
    # then a 4 s loop (melody RIGHT, bass LEFT), loop point at frame 88,200.
    # Notes are 11,025 frames and fade in over 5 ms and out over 30 ms, so the
    # seam is silent. Made in C# because a PowerShell loop over 265,000
    # frames takes minutes.
    if ($Project -eq "g3_stream" -or $Project -eq "g4_full" -or $Project -eq "ex_music" -or $Project -eq "game_skeleton" -or $Project -eq "sf1_handles" -or $Project -eq "fx1_effects") {
        if (-not ("HxG3Wav" -as [type])) {
            Add-Type -TypeDefinition @"
public static class HxG3Wav {
    static void Note(double[] ch, int start, int n, double f, double amp, int sr) {
        double dur = (double)n / sr;
        for (int i = 0; i < n; i++) {
            double t = (double)i / sr, env = 1.0;
            if (t < 0.005) env = t / 0.005;
            if (t > dur - 0.03) env = (dur - t) / 0.03;
            ch[start + i] += amp * env * (System.Math.Sin(2 * System.Math.PI * f * t)
                                        + 0.3 * System.Math.Sin(4 * System.Math.PI * f * t));
        }
    }
    public static byte[] Make() {
        int sr = 44100, note = 11025, intro = 8 * note, loop = 16 * note, n = intro + loop;
        double[] L = new double[n], R = new double[n];
        double[] arp = { 261.63, 329.63, 392.00, 523.25, 659.26, 783.99, 1046.50, 783.99 };
        for (int k = 0; k < 8; k++) {
            Note(L, k * note, note, arp[k], 8000, sr);
            Note(R, k * note, note, arp[k], 8000, sr);
        }
        double[] mel = { 440.00, 523.25, 659.26, 880.00, 783.99, 659.26, 523.25, 587.33,
                         698.46, 880.00, 1046.50, 880.00, 783.99, 659.26, 523.25, 493.88 };
        double[] bass = { 110.00, 87.31, 130.81, 98.00 };
        for (int k = 0; k < 16; k++) Note(R, intro + k * note, note, mel[k], 9000, sr);
        for (int k = 0; k < 4; k++)  Note(L, intro + k * 4 * note, 4 * note, bass[k], 11000, sr);
        byte[] d = new byte[44 + n * 4];
        int dl = n * 4;
        System.Text.Encoding.ASCII.GetBytes("RIFF").CopyTo(d, 0);
        System.BitConverter.GetBytes(36 + dl).CopyTo(d, 4);
        System.Text.Encoding.ASCII.GetBytes("WAVEfmt ").CopyTo(d, 8);
        System.BitConverter.GetBytes(16).CopyTo(d, 16);
        System.BitConverter.GetBytes((short)1).CopyTo(d, 20);       // PCM
        System.BitConverter.GetBytes((short)2).CopyTo(d, 22);       // stereo
        System.BitConverter.GetBytes(sr).CopyTo(d, 24);
        System.BitConverter.GetBytes(sr * 4).CopyTo(d, 28);
        System.BitConverter.GetBytes((short)4).CopyTo(d, 32);
        System.BitConverter.GetBytes((short)16).CopyTo(d, 34);
        System.Text.Encoding.ASCII.GetBytes("data").CopyTo(d, 36);
        System.BitConverter.GetBytes(dl).CopyTo(d, 40);
        for (int i = 0; i < n; i++) {
            int l = (int)System.Math.Round(System.Math.Max(-32768, System.Math.Min(32767, L[i])));
            int r = (int)System.Math.Round(System.Math.Max(-32768, System.Math.Min(32767, R[i])));
            d[44 + 4 * i] = (byte)l; d[44 + 4 * i + 1] = (byte)(l >> 8);
            d[44 + 4 * i + 2] = (byte)r; d[44 + 4 * i + 3] = (byte)(r >> 8);
        }
        return d;
    }
}
"@
        }
        $d = [HxG3Wav]::Make()
        [IO.File]::WriteAllBytes((Join-Path $repo (Join-Path $sd "g3song.wav")), $d)
        Step ("wrote g3song.wav ({0} bytes)" -f $d.Length)
    }

    # ---- G2B's sound effects: real WAV files, as a game would ship them. IMA
    # ADPCM (format $11, with the usual fmt extension and fact chunk) is
    # encoded here the standard way; the 8-bit one is plain unsigned PCM.
    #   g2bone.wav   IMA 22,050 Hz, block 512: a one-shot falling arpeggio
    #   g2bloop.wav  IMA 22,050 Hz, block 512: a 220 Hz pluck over a 441 Hz
    #                tone fading in, which loops from frame 3,333 (mid-block) to
    #                the end, whole cycles, so the seam is silent if the
    #                decoder's loop-start state is restored exactly
    #   g2b8k.wav    IMA 8,000 Hz, block 256: a falling zap
    #   g2bpcm8.wav  8-bit PCM 11,025 Hz: a decaying square blip
    if ($Project -eq "g2b_formats" -or $Project -eq "g4_full" -or $Project -eq "ex_sfx" -or $Project -eq "game_skeleton" -or $Project -eq "sf1_handles" -or $Project -eq "fx1_effects" -or $Project -eq "vc1_live") {
        if (-not ("HxG2bWav" -as [type])) {
            Add-Type -TypeDefinition @"
public static class HxG2bWav {
    static readonly int[] Step = { 7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
        50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371,
        408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
        2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493,
        10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767 };
    static readonly int[] Idx = { -1, -1, -1, -1, 2, 4, 6, 8 };
    static void Nib(ref int pred, ref int idx, int n) {
        int st = Step[idx], diff = st >> 3;
        if ((n & 4) != 0) diff += st;
        if ((n & 2) != 0) diff += st >> 1;
        if ((n & 1) != 0) diff += st >> 2;
        pred += (n & 8) != 0 ? -diff : diff;
        if (pred > 32767) pred = 32767; if (pred < -32768) pred = -32768;
        idx += Idx[n & 7]; if (idx < 0) idx = 0; if (idx > 88) idx = 88;
    }
    static void Hdr(System.IO.BinaryWriter w, string id, int len) {
        w.Write(System.Text.Encoding.ASCII.GetBytes(id)); w.Write(len);
    }
    public static byte[] Ima(short[] x, int rate, int ba) {
        int spb = 2 * ba - 7, n = x.Length, blocks = (n + spb - 1) / spb;
        byte[] data = new byte[blocks * ba];
        int pred = 0, idx = 0;
        for (int b = 0; b < blocks; b++) {
            int s0 = b * spb, at = b * ba;
            pred = x[s0];
            data[at] = (byte)pred; data[at + 1] = (byte)(pred >> 8); data[at + 2] = (byte)idx; data[at + 3] = 0;
            for (int j = 0; j < spb - 1; j++) {
                int want = (s0 + 1 + j < n) ? x[s0 + 1 + j] : 0, d = want - pred, st = Step[idx], nib = 0;
                if (d < 0) { nib = 8; d = -d; }
                if (d >= st) { nib |= 4; d -= st; }
                if (d >= st / 2) { nib |= 2; d -= st / 2; }
                if (d >= st / 4) { nib |= 1; }
                Nib(ref pred, ref idx, nib);
                int k = at + 4 + (j >> 1);
                data[k] = (j & 1) != 0 ? (byte)((data[k] & 0x0F) | (nib << 4)) : (byte)((data[k] & 0xF0) | nib);
            }
        }
        var ms = new System.IO.MemoryStream(); var w = new System.IO.BinaryWriter(ms);
        Hdr(w, "RIFF", 4 + 28 + 12 + 8 + data.Length); w.Write(System.Text.Encoding.ASCII.GetBytes("WAVE"));
        Hdr(w, "fmt ", 20);
        w.Write((short)0x11); w.Write((short)1); w.Write(rate); w.Write(rate * ba / spb);
        w.Write((short)ba); w.Write((short)4); w.Write((short)2); w.Write((short)spb);
        Hdr(w, "fact", 4); w.Write(n);
        Hdr(w, "data", data.Length); w.Write(data);
        return ms.ToArray();
    }
    public static byte[] Pcm8(short[] x, int rate) {
        var ms = new System.IO.MemoryStream(); var w = new System.IO.BinaryWriter(ms);
        Hdr(w, "RIFF", 36 + x.Length); w.Write(System.Text.Encoding.ASCII.GetBytes("WAVE"));
        Hdr(w, "fmt ", 16);
        w.Write((short)1); w.Write((short)1); w.Write(rate); w.Write(rate); w.Write((short)1); w.Write((short)8);
        Hdr(w, "data", x.Length);
        foreach (short v in x) w.Write((byte)((v >> 8) + 128));
        if ((x.Length & 1) != 0) w.Write((byte)0);
        return ms.ToArray();
    }
    static short S(double v) { return (short)System.Math.Max(-32768, System.Math.Min(32767, System.Math.Round(v))); }
    public static short[] One() {
        int sr = 22050, note = 5000; double[] f = { 1046.5, 783.99, 659.26, 523.25, 392.0, 329.63 };
        short[] x = new short[f.Length * note];
        for (int k = 0; k < f.Length; k++)
            for (int i = 0; i < note; i++) {
                double t = (double)i / sr;
                x[k * note + i] = S(20000 * System.Math.Exp(-6 * t) * (System.Math.Sin(2 * System.Math.PI * f[k] * t)
                                   + 0.25 * System.Math.Sin(6 * System.Math.PI * f[k] * t)));
            }
        return x;
    }
    public static short[] Loop() {            // 3,333 frames of intro, then 300 cycles of 50 frames
        int n = 3333 + 50 * 300; short[] x = new short[n];
        for (int i = 0; i < n; i++) {
            // The tone fades in under the pluck and is already steady well
            // before 3,333, so the encoder is tracking it there: a loop
            // start where the encoder is still catching up would replay
            // that catch-up as a click every lap, which is the content's
            // fault, not the decoder's.
            int p = ((i - 3333) % 50 + 50) % 50;
            double tone = 9000 * System.Math.Sin(2 * System.Math.PI * p / 50.0) + 3000 * System.Math.Sin(6 * System.Math.PI * p / 50.0);
            double v = tone * System.Math.Min(1.0, i / 2000.0);
            if (i < 3333) v += 18000 * System.Math.Exp(-i / 300.0) * System.Math.Sin(2 * System.Math.PI * 220 * i / 22050.0);
            x[i] = S(v);
        }
        return x;
    }
    public static short[] Zap() {
        int sr = 8000, n = 4800; short[] x = new short[n]; double ph = 0;
        for (int i = 0; i < n; i++) {
            double t = (double)i / sr, f = 1800 * System.Math.Exp(-4 * t) + 80;
            ph += 2 * System.Math.PI * f / sr;
            x[i] = S(22000 * System.Math.Exp(-2.5 * t) * (System.Math.Sin(ph) > 0 ? 1 : -1) * 0.7);
        }
        return x;
    }
    public static short[] Blip() {
        int n = 3300; short[] x = new short[n];       // 11,025 Hz
        for (int i = 0; i < n; i++)
            x[i] = S(((i / 9) % 2 == 0 ? 1 : -1) * 24000 * (1 - (double)i / n));
        return x;
    }
}
"@
        }
        $files = @{
            "g2bone.wav"  = [HxG2bWav]::Ima([HxG2bWav]::One(), 22050, 512);
            "g2bloop.wav" = [HxG2bWav]::Ima([HxG2bWav]::Loop(), 22050, 512);
            "g2b8k.wav"   = [HxG2bWav]::Ima([HxG2bWav]::Zap(), 8000, 256);
            "g2bpcm8.wav" = [HxG2bWav]::Pcm8([HxG2bWav]::Blip(), 11025)
        }
        foreach ($k in $files.Keys) {
            [IO.File]::WriteAllBytes((Join-Path $repo (Join-Path $sd $k)), $files[$k])
            Step ("wrote {0} ({1} bytes)" -f $k, $files[$k].Length)
        }
    }

    # ---- G4's own files.
    #   g4voice.wav  22,050 Hz mono 16-bit PCM, the voice line: 16 "syllables",
    #                each 3,308 frames voiced (150 ms) then 2,205 silent
    #                (100 ms), so the ROM's mouth -- driven only by the
    #                voice's position in the stream -- must open exactly
    #                when a syllable is heard. A 140 Hz buzz with vibrato
    #                through two formant-ish resonances, 10 ms edges.
    #   g4asset.bin  256 KB that G4 loads into PSRAM while everything plays,
    #                byte i = (i * 13 + (i >> 9)) & $FF, spot-checked after.
    if ($Project -eq "g4_full" -or $Project -eq "ex_music" -or $Project -eq "ex_voice" -or $Project -eq "game_skeleton") {
        if (-not ("HxG4Files" -as [type])) {
            Add-Type -TypeDefinition @"
public static class HxG4Files {
    public static byte[] Voice() {
        int sr = 22050, on = 3308, period = 5513, syl = 16, n = syl * period;
        byte[] d = new byte[44 + n * 2];
        double ph = 0;
        for (int i = 0; i < n; i++) {
            int k = i / period, p = i % period;
            double v = 0;
            if (p < on) {
                double t = (double)i / sr, env = 1.0;
                if (p < 220) env = p / 220.0;
                if (p > on - 220) env = (on - p) / 220.0;
                double f0 = 140 + 12 * System.Math.Sin(2 * System.Math.PI * 5 * t) + (k % 4) * 9;
                ph += 2 * System.Math.PI * f0 / sr;
                double a1 = 600 + (k % 3) * 150, a2 = 1700 - (k % 5) * 120;
                for (int h = 1; h <= 20; h++) {
                    double fh = h * f0, g = 1.0 / h;
                    g *= 1.0 / (1 + System.Math.Pow((fh - a1) / 180, 2)) + 0.6 / (1 + System.Math.Pow((fh - a2) / 250, 2));
                    v += g * System.Math.Sin(h * ph);
                }
                v *= 9000 * env;
            }
            int s = (int)System.Math.Round(System.Math.Max(-32768, System.Math.Min(32767, v)));
            d[44 + 2 * i] = (byte)s; d[45 + 2 * i] = (byte)(s >> 8);
        }
        System.Text.Encoding.ASCII.GetBytes("RIFF").CopyTo(d, 0);
        System.BitConverter.GetBytes(36 + n * 2).CopyTo(d, 4);
        System.Text.Encoding.ASCII.GetBytes("WAVEfmt ").CopyTo(d, 8);
        System.BitConverter.GetBytes(16).CopyTo(d, 16);
        System.BitConverter.GetBytes((short)1).CopyTo(d, 20);
        System.BitConverter.GetBytes((short)1).CopyTo(d, 22);
        System.BitConverter.GetBytes(sr).CopyTo(d, 24);
        System.BitConverter.GetBytes(sr * 2).CopyTo(d, 28);
        System.BitConverter.GetBytes((short)2).CopyTo(d, 32);
        System.BitConverter.GetBytes((short)16).CopyTo(d, 34);
        System.Text.Encoding.ASCII.GetBytes("data").CopyTo(d, 36);
        System.BitConverter.GetBytes(n * 2).CopyTo(d, 40);
        return d;
    }
    public static byte[] Asset() {
        byte[] d = new byte[262144];
        for (int i = 0; i < d.Length; i++) d[i] = (byte)(i * 13 + (i >> 9));
        return d;
    }
}
"@
        }
        $v = [HxG4Files]::Voice()
        [IO.File]::WriteAllBytes((Join-Path $repo (Join-Path $sd "g4voice.wav")), $v)
        Step ("wrote g4voice.wav ({0} bytes)" -f $v.Length)
        $a = [HxG4Files]::Asset()
        [IO.File]::WriteAllBytes((Join-Path $repo (Join-Path $sd "g4asset.bin")), $a)
        Step ("wrote g4asset.bin ({0} bytes)" -f $a.Length)
    }

    # ---- SF1's own files (PS1's, revs 0.40-0.42).
    #   sf1sw16.wav   44,100 Hz mono 16-bit, 1.5 s: a sine swept 200 Hz -> 4 kHz
    #                 (exponential), 20 ms edges: a pure tone, so a sample out
    #                 of place is a click.
    #   sf1ramp8.wav  22,050 Hz mono 8-bit (unsigned), 2 s: a triangle-ish tone
    #                 rising 300 -> 600 Hz.
    if ($Project -eq "sf1_handles") {
        if (-not ("HxSf1Wav" -as [type])) {
            Add-Type -TypeDefinition @"
public static class HxSf1Wav {
    static byte[] Wav(int sr, int bits, int n) {
        int bps = bits / 8;
        byte[] d = new byte[44 + n * bps];
        System.Text.Encoding.ASCII.GetBytes("RIFF").CopyTo(d, 0);
        System.BitConverter.GetBytes(36 + n * bps).CopyTo(d, 4);
        System.Text.Encoding.ASCII.GetBytes("WAVEfmt ").CopyTo(d, 8);
        System.BitConverter.GetBytes(16).CopyTo(d, 16);
        System.BitConverter.GetBytes((short)1).CopyTo(d, 20);
        System.BitConverter.GetBytes((short)1).CopyTo(d, 22);
        System.BitConverter.GetBytes(sr).CopyTo(d, 24);
        System.BitConverter.GetBytes(sr * bps).CopyTo(d, 28);
        System.BitConverter.GetBytes((short)bps).CopyTo(d, 32);
        System.BitConverter.GetBytes((short)bits).CopyTo(d, 34);
        System.Text.Encoding.ASCII.GetBytes("data").CopyTo(d, 36);
        System.BitConverter.GetBytes(n * bps).CopyTo(d, 40);
        return d;
    }
    static double Edge(int i, int n, int e) {
        if (i < e) return (double)i / e;
        if (i > n - e) return (double)(n - i) / e;
        return 1.0;
    }
    public static byte[] Sweep() {
        int sr = 44100, n = sr * 3 / 2, e = sr / 50;
        byte[] d = Wav(sr, 16, n);
        double ph = 0;
        for (int i = 0; i < n; i++) {
            double f = 200.0 * System.Math.Pow(20.0, (double)i / n);
            ph += 2 * System.Math.PI * f / sr;
            int s = (int)System.Math.Round(20000 * Edge(i, n, e) * System.Math.Sin(ph));
            d[44 + 2 * i] = (byte)s; d[45 + 2 * i] = (byte)(s >> 8);
        }
        return d;
    }
    public static byte[] Ramp() {
        int sr = 22050, n = sr * 2, e = sr / 50;
        byte[] d = Wav(sr, 8, n);
        double ph = 0;
        for (int i = 0; i < n; i++) {
            double f = 300.0 + 300.0 * i / n;
            ph += f / sr;
            double t = ph - System.Math.Floor(ph);
            double v = (t < 0.5 ? 4 * t - 1 : 3 - 4 * t);
            int s = 128 + (int)System.Math.Round(90 * Edge(i, n, e) * v);
            d[44 + i] = (byte)s;
        }
        return d;
    }
}
"@
        }
        $w = [HxSf1Wav]::Sweep()
        [IO.File]::WriteAllBytes((Join-Path $repo (Join-Path $sd "sf1sw16.wav")), $w)
        Step ("wrote sf1sw16.wav ({0} bytes)" -f $w.Length)
        $w = [HxSf1Wav]::Ramp()
        [IO.File]::WriteAllBytes((Join-Path $repo (Join-Path $sd "sf1ramp8.wav")), $w)
        Step ("wrote sf1ramp8.wav ({0} bytes)" -f $w.Length)
    }

    # ---- check the header the firmware matches on ----
    $b = [IO.File]::ReadAllBytes((Join-Path $repo $out))
    $hdr = 0xFFC0
    Step ("{0} bytes, map {1:X2}, carttype {2:X2}" -f $b.Length, $b[$hdr + 0x15], $b[$hdr + 0x16])
    if ($b[$hdr + 0x15] -ne 0x31) { throw ("map byte is {0:X2}, must be 31 (HiROM+FastROM)" -f $b[$hdr + 0x15]) }
    if ($b[$hdr + 0x16] -ne 0xE3) { throw ("carttype is {0:X2}, must be E3" -f $b[$hdr + 0x16]) }
    $rv = $b[0xFFFC] + 256 * $b[0xFFFD]
    if ($b[$rv] -ne 0x78) { throw ("reset vector {0:X4} does not point at sei" -f $rv) }
    $comp = $b[$hdr+0x1C] + 256*$b[$hdr+0x1D]
    $csum = $b[$hdr+0x1E] + 256*$b[$hdr+0x1F]
    $sum = 0; foreach ($x in $b) { $sum += $x }; $sum = $sum -band 0xFFFF
    if ((($csum -bxor $comp) -ne 0xFFFF) -or ($csum -ne $sum)) { throw "checksum is wrong" }
    Step "header 31/E3, reset -> sei, checksum ok"
    Step "wrote $out"
} finally { Pop-Location }
