<#
  build-memtest.ps1 -- build the HX-422 lean-core memory test.

    .\snes\build-memtest.ps1

  Produces:
    build\sd\hx422\hx422_memtest.sfc        the real test (HiROM, $31/$E3)
    build\snes\hx422_memtest_emu_ok.sfc     EMU=1: tests WRAM bank $7F, every pass OK
    build\snes\hx422_memtest_emu_fail.sfc   EMU=2: tests ROM bank $C1, must FAIL

  The emulator variants (carttype $00) check the program's own logic: pass
  sequencing, error capture and display. Only the hardware run tests the core.

  Needs ca65/ld65 (cc65), default C:\cc65\bin.
#>
param([string] $Cc65Bin = "C:\cc65\bin")
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Split-Path -Parent $here
$obj  = Join-Path $repo "build\snes"
$sd   = Join-Path $repo "build\sd\hx422"
New-Item -ItemType Directory -Force $obj, $sd | Out-Null
function Step($m) { Write-Host "build-memtest: $m" -ForegroundColor Cyan }

$ca65 = Join-Path $Cc65Bin "ca65.exe"
$ld65 = Join-Path $Cc65Bin "ld65.exe"
if (-not (Test-Path $ca65)) { throw "ca65 not found at $ca65 (pass -Cc65Bin)" }

$hdr = 0xFFC0

function Set-Checksum([byte[]] $b) {
    $b[$hdr + 0x1C] = 0xFF; $b[$hdr + 0x1D] = 0xFF; $b[$hdr + 0x1E] = 0; $b[$hdr + 0x1F] = 0
    $s = 0; foreach ($x in $b) { $s += $x }; $s = $s -band 0xFFFF; $c = $s -bxor 0xFFFF
    $b[$hdr + 0x1C] = [byte]($c -band 0xFF); $b[$hdr + 0x1D] = [byte]($c -shr 8)
    $b[$hdr + 0x1E] = [byte]($s -band 0xFF); $b[$hdr + 0x1F] = [byte]($s -shr 8)
    return $s
}

function Build-Variant([int] $emu, [string] $out, [byte] $carttype) {
    $o = Join-Path $obj ("memtest_emu{0}.o" -f $emu)
    & $ca65 --cpu 65816 -D ("EMU=" + $emu) -I $here -o $o (Join-Path $here "hx422_memtest.s")
    if ($LASTEXITCODE -ne 0) { throw "ca65 hx422_memtest.s (EMU=$emu) failed" }
    $h = Join-Path $obj "memtest_header.o"
    & $ca65 --cpu 65816 -o $h (Join-Path $here "hx422_memtest_header.s")
    if ($LASTEXITCODE -ne 0) { throw "ca65 header failed" }
    & $ld65 -C (Join-Path $here "hirom64k.cfg") -o $out $o $h
    if ($LASTEXITCODE -ne 0) { throw "ld65 failed (EMU=$emu)" }

    $b = [System.IO.File]::ReadAllBytes($out)
    if ($b.Length -ne 0x10000) { throw "$out is $($b.Length) bytes, expected 65536" }
    $b[$hdr + 0x16] = $carttype
    $s = Set-Checksum $b
    [System.IO.File]::WriteAllBytes($out, $b)
    Step ("{0} (carttype {1:X2}, checksum {2:X4})" -f $out, $carttype, $s)
    return ,$b
}

$real = Build-Variant 0 (Join-Path $sd "hx422_memtest.sfc") 0xE3
if ($real[$hdr + 0x15] -ne 0x31) { throw "map byte must be 31 (HiROM) for the lean core" }
# the reset vector must point at our first instruction (sd2snes scores it: sei = +8)
$rv = $real[0xFFFC] + 256 * $real[0xFFFD]
if ($real[$rv] -ne 0x78) { throw ("reset vector {0:X4} does not point at sei" -f $rv) }
# the LoROM header candidate at file $7FC0 must be filler so it cannot win
if (($real[0x7FB0..0x7FFF] | Where-Object { $_ -ne 0xFF }).Count -ne 0) { throw "file 7FB0-7FFF is not FF filler" }
Step "HiROM header 31/E3, reset -> sei, LoROM candidate is filler"

Build-Variant 1 (Join-Path $obj "hx422_memtest_emu_ok.sfc") 0x00 | Out-Null
Build-Variant 2 (Join-Path $obj "hx422_memtest_emu_fail.sfc") 0x00 | Out-Null
