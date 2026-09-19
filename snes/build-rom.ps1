<#
  build-rom.ps1 -- build an HX-422 test ROM with PVSnesLib's compiler.

    .\snes\build-rom.ps1 -Project t1_ping
    .\snes\build-rom.ps1 -Project t2_load
    .\snes\build-rom.ps1 -Project t3_files
    .\snes\build-rom.ps1 -Project t4_vblank

  Produces build\sd\hx422\hx422_<project>.sfc (HiROM, map $31, carttype
  $E3), plus the known files the tests use: t2data.bin for t2_load;
  t3in.bin and t3out_expected.bin (what the test's t3out.bin must match
  byte for byte on a PC) for t3_files.

  PVSnesLib is the development base only: its compiler, assembler and
  linker, plus libtcc for the compiler's own helper routines. None of its
  runtime is linked, so the ROM has our start-up code, our vectors and no
  NMI handler beyond a stub (docs/api.md).

  Everything runs from the repo root with RELATIVE paths on purpose:
  PowerShell 5.1 mangles native arguments containing spaces, and this
  repo lives under a path that has one. Absolute paths made wla fail with
  INTERNAL_PHASE_1 while the same command worked from a shell.
#>
param(
    [ValidateSet("t1_ping", "t2_load", "t3_files", "t4_vblank", "t5_copy")]
    [string] $Project = "t2_load",
    [string] $PvsneslibHome = "C:\Users\IP Freely\Documents\Source\pvsneslib_450_64b_windows\pvsneslib"
)
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Split-Path -Parent $here
function Step($m) { Write-Host "build-rom: $m" -ForegroundColor Cyan }

$bin    = Join-Path $PvsneslibHome "devkitsnes\bin"
$tools  = Join-Path $PvsneslibHome "devkitsnes\tools"
$tcc    = Join-Path $bin "816-tcc.exe"
$wla    = Join-Path $bin "wla-65816.exe"
$link   = Join-Path $bin "wlalink.exe"
$opt    = Join-Path $tools "816-opt.exe"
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

    # libtcc comes from the install, whose path has spaces: stage a copy so
    # the linkfile can name it relatively.
    Copy-Item $libtcc (Join-Path $obj "libtcc.obj") -Force

    # ---- C sources: tcc -> 816-opt -> constify -> wla ----
    foreach ($name in @("main")) {
        $c   = "$src\$name.c"
        $ps  = "$obj\$name.ps"
        $asp = "$obj\$name.asp"
        $asm = "$obj\$name.asm"
        $o   = "$obj\$name.obj"
        Step "compiling $Project\$name.c"
        Invoke-Tool $tcc @("-Wall", "-I", $rt, "-I", $pvinc, "-c", $c, "-H", "-F", "-o", $ps) "816-tcc"
        Invoke-ToolToFile $opt @($ps) "816-opt" $asp
        Invoke-Tool $ctf @($c, $asp, $asm) "constify"
        # -I both: the generated assembly includes hdr.asm (project), which
        # includes memmap.asm (runtime).
        Invoke-Tool $wla @("-d", "-s", "-x", "-I", $src, "-I", $rt, "-o", $o, $asm) "wla-65816"
        $objs += $o
    }

    # ---- runtime assembly ----
    foreach ($a in @("crt0", "hxrt", "text", "release", "isr", "engine")) {
        $o = "$obj\$a.obj"
        Step "assembling $a.asm"
        Invoke-Tool $wla @("-d", "-s", "-x", "-I", $rt, "-o", $o, "$rt\$a.asm") "wla-65816"
        $objs += $o
    }

    # ---- link ----
    $linkfile = "$obj\linkfile"
    $lines = @("[objects]") + $objs + @("$obj\libtcc.obj")
    [IO.File]::WriteAllLines((Join-Path $repo $linkfile), [string[]]$lines, [Text.Encoding]::ASCII)
    # Short, stable ROM names: the card already carries hx422_t1.sfc.
    $romname = @{ "t1_ping" = "hx422_t1"; "t2_load" = "hx422_t2"; "t3_files" = "hx422_t3"; "t4_vblank" = "hx422_t4"; "t5_copy" = "hx422_t5" }[$Project]
    $out = "$sd\$romname.sfc"
    Step "linking $romname.sfc"
    Invoke-Tool $link @("-d", "-s", "-v", "-A", "-c", $linkfile, $out) "wlalink"

    # ---- the known file T2 loads: byte i = (i * 13 + 7) & 0xFF ----
    if ($Project -eq "t2_load") {
        $n = 32768
        $d = New-Object byte[] $n
        for ($i = 0; $i -lt $n; $i++) { $d[$i] = [byte]((($i * 13) + 7) -band 0xFF) }
        [IO.File]::WriteAllBytes((Join-Path $repo "$sd\t2data.bin"), $d)
        Step "wrote $sd\t2data.bin ($n bytes)"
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
