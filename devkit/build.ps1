<#
  build.ps1 -- build an HX-422 game from a project folder.

    .\devkit\build.ps1 templates\minimal
    .\devkit\build.ps1 templates\game
    .\devkit\build.ps1 projects\mygame
    .\devkit\build.ps1 mygame                     # projects\mygame
    .\devkit\build.ps1 C:\games\mygame -Name mygame
    .\devkit\build.ps1 mygame -RomSize 512K       # room for big const tables

  A project is a folder with:
    main.c        the game's main(); the only C file built against the
                  project's hdr.asm
    hdr.asm       the ROM header and vectors (copy a template's)
    *.c           more C files, if any (built against the SDK's asmhdr)
    *.asm         more assembly, if any
    gfx\bg\*.png        backgrounds: 16-colour indexed, made into .pic .pal .map
    gfx\sprites\*.png   sprite sheets: 128 wide, 16-colour indexed, 16x16
                        blocks, made into .pic .pal; next to the ROM, as assets
    gfx\actors\*.png    the same for the actor engine, plus .frm: a frame and
                        collision mask for each block
    gfx\maps\<area>\    an area's map, made into <area>.hxm (docs\map-format.md)
    gfx\chars\*.png     16x24 character frames, made into .chr .pal
    gfx\fonts\*.png     the dialogue box's fonts, each with a .txt, made into .hxf
    gfx\faces\*.png     its 48x48 faces, made into .face
    text\*.txt          its scripts, laid out in their fonts: .hxt, and a
                        <name>_text.h of entry numbers for the C to include
    assets\       copied next to the ROM on the card: everything the game
                  loads by name (hx_sfx_load("jump.wav"), hx_music_load ...)

  Out comes devkit\out\sd, ready to copy onto the SD card's root:
    out\sd\sd2snes\     the HX-422 core and firmware, from devkit\core
    out\sd\<name>\      <name>.sfc, its .sym, and the assets
  A game's file calls only see its own folder (the path sandbox), so each
  game gets one.

  Where things come from, first found wins:
    the toolchain   -Pvsneslib, devkit\tools\pvsneslib, $env:PVSNESLIB_HOME
    the C compiler  -Tcc, $env:HX_TCC, devkit\tools\816-tcc\816-tcc.exe, the
                    816-tcc fork built next to the repo, else PVSnesLib's
    the SDK         devkit\sdk\{hxrt,hxaudio} (a release), else the repo's
                    snes\{hxrt,hxaudio}
    the core        devkit\core\*.bi3 / firmware.*, else the repo's
                    build\sd\sd2snes (what build-fpga.ps1 wrote)

  Everything runs from the devkit folder with RELATIVE paths on purpose:
  PowerShell 5.1 mangles native arguments containing spaces, and wla fails
  (INTERNAL_PHASE_1) on absolute paths that have one. So the project and
  the SDK must sit where their path from the devkit has no space.

  Public domain (CC0). No warranty.
#>
param(
    [Parameter(Mandatory = $true, Position = 0)] [string] $Project,
    [string] $Name,
    [string] $Pvsneslib,
    [string] $Tcc,
    [switch] $NoHwMul,
    # Cart RAM: the C globals in PSRAM bank $CartRam, the first $CartRamSize
    # bytes of it (hex), DB pointing there (816-tcc fork's -mcartram; hx422.h
    # HX_WRAM keeps one in WRAM). On unless -NoCartRam, or PVSnesLib's compiler.
    [string] $CartRam = "C8",
    [string] $CartRamSize = "10000",
    [switch] $NoCartRam,
    # The ROM: 128K, 256K, 512K, 1M or 2M. Past 512K it runs on into cart RAM's
    # bank, so that moves to the first bank after the ROM.
    [string] $RomSize = "128K"
)
$ErrorActionPreference = "Stop"
$devkit = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Split-Path -Parent $devkit
# the fork, when it's built next to the repo. Not in a release, and a release
# at a drive's root has no folder above it
$forkHome = @($repo, (Split-Path -Parent $repo)) | Where-Object { $_ } | Select-Object -Last 1
$forkHome = if ($forkHome) { Join-Path $forkHome "816-tcc" } else { Join-Path $devkit "tools\816-tcc" }
function Step($m) { Write-Host "build: $m" -ForegroundColor Cyan }

# A path from the devkit folder, with backslashes.
function Rel([string] $p) {
    $full = [IO.Path]::GetFullPath($p).TrimEnd('\')
    $base = New-Object Uri ($devkit.TrimEnd('\') + '\')
    $r = [Uri]::UnescapeDataString($base.MakeRelativeUri((New-Object Uri $full)).ToString()) -replace '/', '\'
    if ($r -eq "") { $r = "." }
    if ($r -match ':') { throw "$p is on another drive from the devkit" }
    if ($r -match ' ') { throw "the path from the devkit to $p has a space in it ($r): move it" }
    return $r
}

# The actor engine's frames for a sheet of 16x16 blocks: 8 bytes of frame
# descriptor (docs\actor-engine.md) and a 16x16 mask of the opaque pixels, for
# each block. Mask and sprite sit at (-8, -16), so the sprite stands on y.
function Write-Frames([string] $png, [string] $out) {
    Add-Type -AssemblyName System.Drawing
    $bmp = New-Object System.Drawing.Bitmap $png
    try {
        if ($bmp.Width -ne 128 -or $bmp.Height % 16) { throw "$png`: an actor sheet is 128 wide, in rows of 16" }
        $clear = $bmp.Palette.Entries[0].ToArgb()
        $o = New-Object System.Collections.Generic.List[byte]
        for ($by = 0; $by -lt $bmp.Height; $by += 16) {
            for ($bx = 0; $bx -lt 128; $bx += 16) {
                foreach ($v in 16, 16, 2, 0xF8, 0xF0, 0xF8, 0xF0, 0) { $o.Add([byte] $v) }
                for ($y = 0; $y -lt 16; $y++) {
                    $bits = 0
                    for ($x = 0; $x -lt 16; $x++) {
                        if ($bmp.GetPixel($bx + $x, $by + $y).ToArgb() -ne $clear) { $bits = $bits -bor (0x8000 -shr $x) }
                    }
                    $o.Add([byte] ($bits -shr 8))
                    $o.Add([byte] ($bits -band 255))
                }
            }
        }
        [IO.File]::WriteAllBytes($out, $o.ToArray())
    } finally { $bmp.Dispose() }
}

# ---- the project ----
$projFull = if ([IO.Path]::IsPathRooted($Project)) { $Project } else { Join-Path (Get-Location) $Project }
if (-not (Test-Path (Join-Path $projFull "main.c"))) {
    $alts = @((Join-Path $devkit $Project),      # templates\game from anywhere
              (Join-Path $devkit "projects\$Project"))
    $alt = $alts | Where-Object { Test-Path (Join-Path $_ "main.c") } | Select-Object -First 1
    if ($alt) { $projFull = $alt } else { throw "no main.c in $Project" }
}
$projFull = [IO.Path]::GetFullPath($projFull).TrimEnd('\')
if (-not (Test-Path (Join-Path $projFull "hdr.asm"))) { throw "no hdr.asm in $Project (copy one from devkit\templates)" }
if (-not $Name) { $Name = Split-Path -Leaf $projFull }
if ($Name -notmatch '^[A-Za-z0-9_]{1,24}$') { throw "the ROM name '$Name' must be letters, digits and _ (pass -Name)" }

# ---- the ROM's size ----
$sizes = [ordered]@{ "128K" = @(2, 0x07); "256K" = @(4, 0x08); "512K" = @(8, 0x09); "1M" = @(16, 0x0A); "2M" = @(32, 0x0B) }
$sizeKey = $RomSize.ToUpper().Replace("KB", "K").Replace("MB", "M")
if (-not $sizes.Contains($sizeKey)) {
    throw "-RomSize $RomSize`: it must be one of $($sizes.Keys -join ', ') (the header holds a power of 2)"
}
$romBanks = $sizes[$sizeKey][0]
$romByte = $sizes[$sizeKey][1]
$romBig = $romBanks -ne 2
if ($romBanks -gt 8 -and -not $PSBoundParameters.ContainsKey("CartRam")) { $CartRam = "{0:X2}" -f (0xC0 + $romBanks) }
$crBank = [Convert]::ToInt32($CartRam, 16)
if (-not $NoCartRam -and $crBank -ge 0xC0 -and $crBank -lt (0xC0 + $romBanks)) {
    throw ("cart RAM at `$$CartRam is inside the ROM, which ends at `${0:X2}:FFFF: use -CartRam {1:X2} or higher" -f (0xBF + $romBanks), (0xC0 + $romBanks))
}

# ---- the toolchain ----
$cands = @($Pvsneslib, (Join-Path $devkit "tools\pvsneslib"), $env:PVSNESLIB_HOME) | Where-Object { $_ }
$pv = $cands | Where-Object { Test-Path (Join-Path $_ "devkitsnes\bin\816-tcc.exe") } | Select-Object -First 1
if (-not $pv) {
    throw "PVSnesLib not found: unzip it so devkit\tools\pvsneslib\devkitsnes\bin\816-tcc.exe exists (devkit\tools\README.md), or pass -Pvsneslib"
}
$tcc    = @($Tcc, $env:HX_TCC, (Join-Path $devkit "tools\816-tcc\816-tcc.exe"),
            (Join-Path $forkHome "816-tcc.exe"), (Join-Path $pv "devkitsnes\bin\816-tcc.exe")) |
    Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
$wla    = Join-Path $pv "devkitsnes\bin\wla-65816.exe"
$link   = Join-Path $pv "devkitsnes\bin\wlalink.exe"
# 816-opt: the fork's (upstream 2.0 + fixes; takes -i/-o) when it's built, else
# PVSnesLib's 4.5 (writes to stdout)
$optFork = @((Join-Path $devkit "tools\816-tcc\tools\816-opt\816-opt.exe"),
             (Join-Path $forkHome "tools\816-opt\816-opt.exe")) |
    Where-Object { Test-Path $_ } | Select-Object -First 1
$opt    = if ($optFork) { $optFork } else { Join-Path $pv "devkitsnes\tools\816-opt.exe" }
$ctf    = Join-Path $pv "devkitsnes\tools\constify.exe"
$libtcc = Join-Path $pv "pvsneslib\lib\HiROM_FastROM\libtcc.obj"
# the fork's copy of libtcc's source (fixed for cart RAM), assembled per build
$libtccFork = @((Join-Path $devkit "tools\816-tcc\lib816\libtcc.asm"),
                (Join-Path $forkHome "lib816\libtcc.asm")) |
    Where-Object { Test-Path $_ } | Select-Object -First 1
$pvinc  = Join-Path $pv "pvsneslib\include"
# PVSnesLib's own compiler or the fork, which takes more options. By where it
# came from: a kit unzipped under a folder called pvsneslib is still the fork
$fork = [IO.Path]::GetFullPath($tcc) -ne [IO.Path]::GetFullPath((Join-Path $pv "devkitsnes\bin\816-tcc.exe"))
if ($romBig -and -not ($fork -and $libtccFork)) {
    throw "-RomSize needs the 816-tcc fork: PVSnesLib's libtcc.obj is built for 128 KB, and its compiler keeps const data in bank 0"
}
foreach ($t in @($tcc, $wla, $link, $opt, $ctf, $libtcc, $pvinc)) {
    if (-not (Test-Path $t)) { throw "missing from the PVSnesLib install: $t" }
}

# ---- the SDK ----
$sdk = Join-Path $devkit "sdk"
if (-not (Test-Path (Join-Path $sdk "hxrt\crt0.asm"))) { $sdk = Join-Path $repo "snes" }
if (-not (Test-Path (Join-Path $sdk "hxrt\crt0.asm"))) { throw "no SDK: devkit\sdk\hxrt or snes\hxrt" }

# These tools print progress to stderr. Under $ErrorActionPreference Stop
# PowerShell turns that into a fatal error record even when the tool
# succeeded, so the exit code is what decides here.
function Invoke-Tool($exe, $argv, $what) {
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try { & $exe @argv } finally { $ErrorActionPreference = $prev }
    if ($LASTEXITCODE -ne 0) { throw "$what failed" }
}
# The chatty ones (the linker's -v lists every discarded section): to a log,
# shown only if the tool fails.
function Invoke-Quiet($exe, $argv, $what, $log) {
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try { $out = & $exe @argv 2>&1 | ForEach-Object { "$_" } } finally { $ErrorActionPreference = $prev }
    $code = $LASTEXITCODE
    [IO.File]::WriteAllLines((Join-Path $devkit $log), [string[]]$out, [Text.Encoding]::ASCII)
    if ($code -ne 0) { $out | Write-Host; throw "$what failed (the log: $log)" }
}
# Captured rather than redirected: PowerShell's > adds a BOM, and wla
# rejects a BOM on the first directive.
function Invoke-ToolToFile($exe, $argv, $what, $path) {
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try { $out = & $exe @argv } finally { $ErrorActionPreference = $prev }
    if ($LASTEXITCODE -ne 0) { throw "$what failed" }
    [IO.File]::WriteAllLines((Join-Path $devkit $path), [string[]]$out, [Text.Encoding]::ASCII)
}

Push-Location $devkit
try {
    $src = Rel $projFull
    $rt  = Rel (Join-Path $sdk "hxrt")
    $lib = Rel (Join-Path $sdk "hxaudio")
    # relative when it's in the kit: the kit's own path may have a space
    $pvincArg = try { Rel $pvinc } catch { $pvinc }
    $obj = "out\obj\$Name"
    $sd  = "out\sd\$Name"
    New-Item -ItemType Directory -Force $obj, $sd, "out\sd\sd2snes" | Out-Null
    $objs = @()

    # libtcc: with the fork, its copy assembled below; else the install's,
    # whose path may have spaces: stage a copy so the linkfile can name it
    # relatively.
    if (-not ($fork -and $libtccFork)) {
        Copy-Item $libtcc (Join-Path $obj "libtcc.obj") -Force
    }

    # The build stamp the ROM can print (HX_BUILD), so "I copied it" can be
    # checked rather than assumed. In the object folder, first on the
    # include path, so the SDK's own copy is never touched.
    $stamp = (Get-Date).ToString("MMdd HHmm")
    [IO.File]::WriteAllLines((Join-Path $devkit "$obj\build_id.h"),
        [string[]]@('/* generated by devkit\build.ps1 */', ('#define HX_BUILD "' + $stamp + '"')),
        [Text.Encoding]::ASCII)
    Step "$Name, build stamp $stamp"
    Step "compiler $tcc"
    # The fork multiplies on the cart's multiplier (-mhx422) unless -NoHwMul;
    # PVSnesLib's compiler doesn't know the option.
    $mulflag = @()
    if (-not $NoHwMul -and $fork) { $mulflag = @("-mhx422"); Step "multiplies: the HX-422 multiplier (-mhx422)" }
    # Cart RAM: the compiler's -mcartram, and every assembly file told the
    # bank and size (crt0 and isr.asm set DB to it; the rest ignore them)
    $wladefs = @()
    if (-not $NoCartRam -and $fork) {
        $mulflag += @("-mcartram=$CartRam")
        $wladefs = @("-DHX_CARTRAM=`$$CartRam", "-DHX_CARTRAM_SIZE=`$$CartRamSize")
        Step "globals: cart RAM, `$$($CartRam):0000 + `$$CartRamSize (-mcartram=$CartRam)"
    }
    if ($romBig) {
        $wladefs += @("-DHX_ROM_BANKS=$romBanks", ("-DHX_ROMSIZE=`${0:X2}" -f $romByte))
        if ($romBanks -gt 8) { $mulflag += @("-DHX_ROM_BANKS=$romBanks") }    # past the protected 512 KB: the allocator moves up
        Step "ROM: $sizeKey, $romBanks banks"
        if ($romBanks -gt 8) { Write-Warning "above 512 KB the ROM isn't protected: a stray write can change it" }
    }
    Step "optimizer $opt"

    # ---- the dialogue box's scripts first: the C includes their <name>_text.h ----
    foreach ($f in @(Get-ChildItem (Join-Path $projFull "text\*.txt") -ErrorAction SilentlyContinue)) {
        if ($f.BaseName -notmatch '^[A-Za-z0-9_-]{1,24}$') { throw "$($f.Name): letters, digits, _ and - only (the game loads it by name)" }
        & (Join-Path $devkit "hx-map.ps1") $f.FullName -Text -Fonts (Join-Path $projFull "gfx\fonts") -Out (Join-Path $devkit "$sd\$($f.BaseName).hxt") -Header (Join-Path $devkit "$obj\$($f.BaseName)_text.h")
    }

    # ---- C: tcc -> 816-opt -> constify -> wla ----
    # 816-tcc puts `.include "hdr.asm"` into every C file's assembly. The
    # header and vectors must exist once, so only main.c gets the project's
    # hdr.asm; every other file gets the SDK's asmhdr (the memory map alone).
    $cfiles = @(@{ c = "$src\main.c"; name = "main"; hdr = $src })
    foreach ($f in Get-ChildItem (Join-Path $projFull "*.c") | Where-Object { $_.Name -ne "main.c" } | Sort-Object Name) {
        $cfiles += @{ c = "$src\$($f.Name)"; name = "p_" + $f.BaseName; hdr = "$lib\asmhdr" }
    }
    foreach ($l in @("hx_cmd", "hx_bank", "hx_sfx", "hx_stream", "hx_frame", "hx_fmv", "hx_fmv2", "hx_fx", "hx_map", "hx_box", "hx_area")) {
        $cfiles += @{ c = "$lib\$l.c"; name = $l; hdr = "$lib\asmhdr" }
    }
    foreach ($f in $cfiles) {
        $n = $f.name
        Step "compiling $($f.c)"
        Invoke-Tool $tcc (@("-Wall") + $mulflag + @("-I", $obj, "-I", $src, "-I", $rt, "-I", $lib, "-I", $pvincArg, "-c", $f.c, "-H", "-F", "-o", "$obj\$n.ps")) "816-tcc ($($f.c))"
        if ($optFork -and $opt -eq $optFork) { Invoke-Quiet $opt @("-q", "-i", "$obj\$n.ps", "-o", "$obj\$n.asp") "816-opt ($($f.c))" "$obj\$n.opt.log" }
        else { Invoke-ToolToFile $opt @("$obj\$n.ps") "816-opt ($($f.c))" "$obj\$n.asp" }
        Invoke-Quiet $ctf @($f.c, "$obj\$n.asp", "$obj\$n.asm") "constify ($($f.c))" "$obj\$n.constify.log"
        Invoke-Tool $wla (@("-d", "-s", "-x") + $wladefs + @("-I", $f.hdr, "-I", $rt, "-o", "$obj\$n.obj", "$obj\$n.asm")) "wla-65816 ($($f.c))"
        $objs += "$obj\$n.obj"
    }

    # ---- assembly: the runtime, then the project's own ----
    $afiles = @()
    foreach ($a in @("crt0", "hxrt", "text", "release", "isr", "mover", "sfxhw", "apu", "gfx", "map", "fmv", "fmv2", "actor")) {
        $afiles += @{ s = "$rt\$a.asm"; name = "rt_$a" }
    }
    foreach ($f in Get-ChildItem (Join-Path $projFull "*.asm") | Where-Object { $_.Name -ne "hdr.asm" } | Sort-Object Name) {
        $afiles += @{ s = "$src\$($f.Name)"; name = "p_" + $f.BaseName + "_s" }
    }
    foreach ($f in $afiles) {
        Step "assembling $($f.s)"
        Invoke-Tool $wla (@("-d", "-s", "-x") + $wladefs + @("-I", $src, "-I", $rt, "-o", "$obj\$($f.name).obj", $f.s)) "wla-65816 ($($f.s))"
        $objs += "$obj\$($f.name).obj"
    }
    if ($fork -and $libtccFork) {
        Step "assembling libtcc.asm (816-tcc fork)"
        Invoke-Tool $wla (@("-d", "-s", "-x", "-DHIROM", "-DFASTROM") + $wladefs + @("-I", "$lib\asmhdr", "-I", $rt, "-o", "$obj\libtcc.obj", (Rel $libtccFork))) "wla-65816 (libtcc.asm)"
    }

    # ---- link ----
    $linkfile = "$obj\linkfile"
    [IO.File]::WriteAllLines((Join-Path $devkit $linkfile), [string[]](@("[objects]") + $objs + @("$obj\libtcc.obj")), [Text.Encoding]::ASCII)
    $rom = "$sd\$Name.sfc"
    Step "linking $Name.sfc"
    try {
        Invoke-Quiet $link @("-d", "-s", "-v", "-A", "-c", $linkfile, $rom) "wlalink" "$obj\link.log"
    } catch {
        throw "$($_.Exception.Message). If the ROM is full, the next -RomSize up makes room (it's $sizeKey now); each const object must fit in one 64 KB bank."
    }
    if ($wladefs.Count) {
        # the globals must end inside the cart RAM area: the last label in
        # its bank (the linker only knows the slot's 64 KB)
        $bank = [Convert]::ToInt32($CartRam, 16)
        $size = [Convert]::ToInt32($CartRamSize, 16)
        $top = 0
        foreach ($l in Get-Content (Join-Path $devkit ([IO.Path]::ChangeExtension($rom, ".sym")))) {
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

    # ---- check the header the firmware matches on ----
    $b = [IO.File]::ReadAllBytes((Join-Path $devkit $rom))
    $hdr = 0xFFC0
    if ($b[$hdr + 0x15] -ne 0x31) { throw ("map byte is {0:X2}, must be 31 (HiROM+FastROM): check hdr.asm" -f $b[$hdr + 0x15]) }
    if ($b.Length -ne 0x10000 * $romBanks) { throw ("the ROM is {0} bytes, not {1}" -f $b.Length, (0x10000 * $romBanks)) }
    if ($b[$hdr + 0x17] -ne $romByte) { throw ("the header's ROMSIZE is {0:X2}, should be {1:X2}: in hdr.asm write ROMSIZE HX_ROMSIZE, as the templates do" -f $b[$hdr + 0x17], $romByte) }
    if ($b[$hdr + 0x16] -ne 0xE3) { throw ("carttype is {0:X2}, must be E3 (what makes the firmware load the HX-422 core): check hdr.asm" -f $b[$hdr + 0x16]) }
    $rv = $b[0xFFFC] + 256 * $b[0xFFFD]
    if ($b[$rv] -ne 0x78) { throw ("the reset vector {0:X4} does not point at hx_start's sei: check hdr.asm" -f $rv) }
    $comp = $b[$hdr + 0x1C] + 256 * $b[$hdr + 0x1D]
    $csum = $b[$hdr + 0x1E] + 256 * $b[$hdr + 0x1F]
    $sum = 0; foreach ($x in $b) { $sum += $x }; $sum = $sum -band 0xFFFF
    if ((($csum -bxor $comp) -ne 0xFFFF) -or ($csum -ne $sum)) { throw "the checksum is wrong" }
    Step ("{0} bytes, header 31/E3, checksum ok" -f $b.Length)
    # how full it is, from the linker's report
    $free = Select-String -Path (Join-Path $devkit "$obj\link.log") -Pattern '^ROM: (\d+) bytes .*free of total (\d+)' | Select-Object -Last 1
    if ($free) { Step ("ROM: {0:N0} bytes free of {1:N0}" -f [int] $free.Matches[0].Groups[1].Value, [int] $free.Matches[0].Groups[2].Value) }

    # ---- the art: PNGs into what the PPU takes, next to the ROM ----
    $gfx4 = Join-Path $pv "devkitsnes\tools\gfx4snes.exe"
    $art = @(@{ dir = "bg"; opt = @("-s", "8", "-o", "16", "-u", "16", "-p", "-m") },
             @{ dir = "sprites"; opt = @("-s", "16", "-o", "16", "-u", "16", "-p") },
             @{ dir = "actors"; opt = @("-s", "16", "-o", "16", "-u", "16", "-p") })
    foreach ($a in $art) {
        foreach ($f in @(Get-ChildItem (Join-Path $projFull "gfx\$($a.dir)\*.png") -ErrorAction SilentlyContinue)) {
            if ($f.BaseName -notmatch '^[A-Za-z0-9_-]{1,24}$') { throw "$($f.Name): letters, digits, _ and - only (the game loads it by name)" }
            New-Item -ItemType Directory -Force "$obj\gfx" | Out-Null
            Copy-Item $f.FullName "$obj\gfx\$($f.Name)" -Force
            Step "converting $($a.dir)\$($f.Name)"
            Invoke-Quiet $gfx4 ($a.opt + @("-t", "png", "-i", "$obj\gfx\$($f.Name)")) "gfx4snes ($($f.Name)): it must be an indexed PNG of 16 colours" "$obj\gfx\$($f.BaseName).log"
            foreach ($e in ".pic", ".pal", ".map") {
                $o = "$obj\gfx\$($f.BaseName)$e"
                if (Test-Path $o) { Copy-Item $o $sd -Force }
            }
            if ($a.dir -eq "actors") { Write-Frames $f.FullName (Join-Path $devkit "$sd\$($f.BaseName).frm") }
        }
    }
    foreach ($d in @(Get-ChildItem (Join-Path $projFull "gfx\maps") -Directory -ErrorAction SilentlyContinue)) {
        if ($d.Name -notmatch '^[A-Za-z0-9_-]{1,24}$') { throw "$($d.Name): letters, digits, _ and - only (the game loads it by name)" }
        Step "map $($d.Name)"
        & (Join-Path $devkit "hx-map.ps1") $d.FullName -Out (Join-Path $devkit "$sd\$($d.Name).hxm")
        & (Join-Path $devkit "hx-map.ps1") -Bodies -Out (Join-Path $devkit "$sd\bodies.tab")
    }

    foreach ($f in @(Get-ChildItem (Join-Path $projFull "gfx\chars\*.png") -ErrorAction SilentlyContinue)) {
        if ($f.BaseName -notmatch '^[A-Za-z0-9_-]{1,24}$') { throw "$($f.Name): letters, digits, _ and - only (the game loads it by name)" }
        & (Join-Path $devkit "hx-map.ps1") $f.FullName -Chars -Out (Join-Path $devkit "$sd\$($f.BaseName).chr")
    }

    # ---- the dialogue box's: fonts, faces, scripts (docs\dialogue.md) ----
    foreach ($f in @(Get-ChildItem (Join-Path $projFull "gfx\fonts\*.png") -ErrorAction SilentlyContinue)) {
        if ($f.BaseName -notmatch '^[A-Za-z0-9_-]{1,24}$') { throw "$($f.Name): letters, digits, _ and - only (the game loads it by name)" }
        & (Join-Path $devkit "hx-map.ps1") $f.FullName -Font -Out (Join-Path $devkit "$sd\$($f.BaseName).hxf")
    }
    foreach ($f in @(Get-ChildItem (Join-Path $projFull "gfx\faces\*.png") -ErrorAction SilentlyContinue)) {
        if ($f.BaseName -notmatch '^[A-Za-z0-9_-]{1,24}$') { throw "$($f.Name): letters, digits, _ and - only (the game loads it by name)" }
        & (Join-Path $devkit "hx-map.ps1") $f.FullName -Face -Out (Join-Path $devkit "$sd\$($f.BaseName).face")
    }

    # ---- the assets ----
    $assets = Join-Path $projFull "assets"
    if (Test-Path $assets) {
        $files = @(Get-ChildItem $assets -File | Where-Object { $_.Name -ne "README.md" })
        foreach ($f in $files) { Copy-Item $f.FullName (Join-Path $devkit $sd) -Force }
        Step "$($files.Count) asset(s) -> $sd"
    }

    foreach ($d in @(Get-ChildItem (Join-Path $projFull "gfx\areas") -Directory -ErrorAction SilentlyContinue)) {
        if ($d.Name -notmatch '^[A-Za-z0-9_-]{1,24}$') { throw "$($d.Name): letters, digits, _ and - only (the game loads it by name)" }
        Step "area $($d.Name)"
        & (Join-Path $devkit "hx-area.ps1") $d.FullName -Out (Join-Path $devkit "$sd\$($d.Name).hxa") -Files (Join-Path $devkit $sd)
        & (Join-Path $devkit "hx-map.ps1") -Bodies -Out (Join-Path $devkit "$sd\bodies.tab")
    }

    # ---- the core ----
    $core = @(Get-ChildItem (Join-Path $devkit "core") -File -ErrorAction SilentlyContinue | Where-Object { $_.Extension -in ".bi3", ".img", ".stm" })
    if ($core.Count -eq 0) {
        $core = @(Get-ChildItem (Join-Path $repo "build\sd\sd2snes") -File -ErrorAction SilentlyContinue | Where-Object { $_.Extension -in ".bi3", ".img", ".stm" })
    }
    if ($core.Count -eq 0) {
        Write-Warning "no core: put fpga_hx422.bi3, firmware.img and firmware.stm in devkit\core (devkit\core\README.md)"
    } else {
        foreach ($f in $core) { Copy-Item $f.FullName (Join-Path $devkit "out\sd\sd2snes") -Force }
        Step ("core: " + (($core | ForEach-Object { $_.Name }) -join ", "))
    }
    Step "done: copy what's in $(Join-Path $devkit 'out\sd') to the card's root, run /$Name/$Name.sfc"
} finally { Pop-Location }
