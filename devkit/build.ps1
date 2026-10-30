<#
  build.ps1 -- build an HX-422 game from a project folder.

    .\devkit\build.ps1 templates\minimal
    .\devkit\build.ps1 templates\game
    .\devkit\build.ps1 projects\mygame
    .\devkit\build.ps1 C:\games\mygame -Name mygame

  A project is a folder with:
    main.c        the game's main(); the only C file built against the
                  project's hdr.asm
    hdr.asm       the ROM header and vectors (copy a template's)
    *.c           more C files, if any (built against the SDK's asmhdr)
    *.asm         more assembly, if any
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
    [switch] $NoCartRam
)
$ErrorActionPreference = "Stop"
$devkit = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Split-Path -Parent $devkit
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

# ---- the project ----
$projFull = if ([IO.Path]::IsPathRooted($Project)) { $Project } else { Join-Path (Get-Location) $Project }
if (-not (Test-Path (Join-Path $projFull "main.c"))) {
    $alt = Join-Path $devkit $Project            # templates\game from anywhere
    if (Test-Path (Join-Path $alt "main.c")) { $projFull = $alt } else { throw "no main.c in $Project" }
}
$projFull = [IO.Path]::GetFullPath($projFull).TrimEnd('\')
if (-not (Test-Path (Join-Path $projFull "hdr.asm"))) { throw "no hdr.asm in $Project (copy one from devkit\templates)" }
if (-not $Name) { $Name = Split-Path -Leaf $projFull }
if ($Name -notmatch '^[A-Za-z0-9_]{1,24}$') { throw "the ROM name '$Name' must be letters, digits and _ (pass -Name)" }

# ---- the toolchain ----
$cands = @($Pvsneslib, (Join-Path $devkit "tools\pvsneslib"), $env:PVSNESLIB_HOME) | Where-Object { $_ }
$pv = $cands | Where-Object { Test-Path (Join-Path $_ "devkitsnes\bin\816-tcc.exe") } | Select-Object -First 1
if (-not $pv) {
    throw "PVSnesLib not found: unzip it so devkit\tools\pvsneslib\devkitsnes\bin\816-tcc.exe exists (devkit\tools\README.md), or pass -Pvsneslib"
}
$tcc    = @($Tcc, $env:HX_TCC, (Join-Path $devkit "tools\816-tcc\816-tcc.exe"),
            (Join-Path (Split-Path -Parent $repo) "816-tcc\816-tcc.exe"), (Join-Path $pv "devkitsnes\bin\816-tcc.exe")) |
    Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
$wla    = Join-Path $pv "devkitsnes\bin\wla-65816.exe"
$link   = Join-Path $pv "devkitsnes\bin\wlalink.exe"
# 816-opt: the fork's (upstream 2.0 + fixes; takes -i/-o) when it's built, else
# PVSnesLib's 4.5 (writes to stdout)
$optFork = @((Join-Path $devkit "tools\816-tcc\tools\816-opt\816-opt.exe"),
             (Join-Path (Split-Path -Parent $repo) "816-tcc\tools\816-opt\816-opt.exe")) |
    Where-Object { Test-Path $_ } | Select-Object -First 1
$opt    = if ($optFork) { $optFork } else { Join-Path $pv "devkitsnes\tools\816-opt.exe" }
$ctf    = Join-Path $pv "devkitsnes\tools\constify.exe"
$libtcc = Join-Path $pv "pvsneslib\lib\HiROM_FastROM\libtcc.obj"
# the fork's copy of libtcc's source (fixed for cart RAM), assembled per build
$libtccFork = @((Join-Path $devkit "tools\816-tcc\lib816\libtcc.asm"),
                (Join-Path (Split-Path -Parent $repo) "816-tcc\lib816\libtcc.asm")) |
    Where-Object { Test-Path $_ } | Select-Object -First 1
$pvinc  = Join-Path $pv "pvsneslib\include"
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
    $obj = "out\obj\$Name"
    $sd  = "out\sd\$Name"
    New-Item -ItemType Directory -Force $obj, $sd, "out\sd\sd2snes" | Out-Null
    $objs = @()

    # libtcc: with the fork, its copy assembled below; else the install's,
    # whose path may have spaces: stage a copy so the linkfile can name it
    # relatively.
    $fork = $tcc -notlike "*pvsneslib*"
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

    # ---- C: tcc -> 816-opt -> constify -> wla ----
    # 816-tcc puts `.include "hdr.asm"` into every C file's assembly. The
    # header and vectors must exist once, so only main.c gets the project's
    # hdr.asm; every other file gets the SDK's asmhdr (the memory map alone).
    $cfiles = @(@{ c = "$src\main.c"; name = "main"; hdr = $src })
    foreach ($f in Get-ChildItem (Join-Path $projFull "*.c") | Where-Object { $_.Name -ne "main.c" } | Sort-Object Name) {
        $cfiles += @{ c = "$src\$($f.Name)"; name = "p_" + $f.BaseName; hdr = "$lib\asmhdr" }
    }
    foreach ($l in @("hx_cmd", "hx_bank", "hx_sfx", "hx_stream", "hx_frame", "hx_fmv", "hx_fmv2", "hx_fx")) {
        $cfiles += @{ c = "$lib\$l.c"; name = $l; hdr = "$lib\asmhdr" }
    }
    foreach ($f in $cfiles) {
        $n = $f.name
        Step "compiling $($f.c)"
        Invoke-Tool $tcc (@("-Wall") + $mulflag + @("-I", $obj, "-I", $src, "-I", $rt, "-I", $lib, "-I", $pvinc, "-c", $f.c, "-H", "-F", "-o", "$obj\$n.ps")) "816-tcc ($($f.c))"
        if ($optFork -and $opt -eq $optFork) { Invoke-Tool $opt @("-q", "-i", "$obj\$n.ps", "-o", "$obj\$n.asp") "816-opt ($($f.c))" }
        else { Invoke-ToolToFile $opt @("$obj\$n.ps") "816-opt ($($f.c))" "$obj\$n.asp" }
        Invoke-Tool $ctf @($f.c, "$obj\$n.asp", "$obj\$n.asm") "constify ($($f.c))"
        Invoke-Tool $wla (@("-d", "-s", "-x") + $wladefs + @("-I", $f.hdr, "-I", $rt, "-o", "$obj\$n.obj", "$obj\$n.asm")) "wla-65816 ($($f.c))"
        $objs += "$obj\$n.obj"
    }

    # ---- assembly: the runtime, then the project's own ----
    $afiles = @()
    foreach ($a in @("crt0", "hxrt", "text", "release", "isr", "mover", "sfxhw", "apu", "fmv", "fmv2", "actor")) {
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
    Invoke-Tool $link @("-d", "-s", "-v", "-A", "-c", $linkfile, $rom) "wlalink"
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
    if ($b[$hdr + 0x16] -ne 0xE3) { throw ("carttype is {0:X2}, must be E3 (what makes the firmware load the HX-422 core): check hdr.asm" -f $b[$hdr + 0x16]) }
    $rv = $b[0xFFFC] + 256 * $b[0xFFFD]
    if ($b[$rv] -ne 0x78) { throw ("the reset vector {0:X4} does not point at hx_start's sei: check hdr.asm" -f $rv) }
    $comp = $b[$hdr + 0x1C] + 256 * $b[$hdr + 0x1D]
    $csum = $b[$hdr + 0x1E] + 256 * $b[$hdr + 0x1F]
    $sum = 0; foreach ($x in $b) { $sum += $x }; $sum = $sum -band 0xFFFF
    if ((($csum -bxor $comp) -ne 0xFFFF) -or ($csum -ne $sum)) { throw "the checksum is wrong" }
    Step ("{0} bytes, header 31/E3, checksum ok" -f $b.Length)

    # ---- the assets ----
    $assets = Join-Path $projFull "assets"
    if (Test-Path $assets) {
        $files = @(Get-ChildItem $assets -File | Where-Object { $_.Name -ne "README.md" })
        foreach ($f in $files) { Copy-Item $f.FullName (Join-Path $devkit $sd) -Force }
        Step "$($files.Count) asset(s) -> $sd"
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
    Step "done: copy devkit\out\sd\* to the card's root, run /$Name/$Name.sfc"
} finally { Pop-Location }
