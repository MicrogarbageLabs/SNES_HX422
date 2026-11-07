<#
  build-hdma-siphon.ps1 -- build the H-blank siphon sweep ROMs (HDMA set + irq_siphon).

    .\snes\hdma_siphon\build-hdma-siphon.ps1   -> build\snes\hdma_siphon\*.sfc

  Each variant is hdma_siphon.s with different -D knobs (see the table below
  and README.md). Plain LoROM, carttype $00: runs on ares, bsnes-plus, and the
  FXPak as an ordinary ROM.

  Needs ca65/ld65 (cc65), default C:\cc65\bin.
#>
param([string] $Cc65Bin = "C:\cc65\bin")
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Split-Path -Parent (Split-Path -Parent $here)
$out  = Join-Path $repo "build\snes\hdma_siphon"
New-Item -ItemType Directory -Force $out | Out-Null
$ca65 = Join-Path $Cc65Bin "ca65.exe"
$ld65 = Join-Path $Cc65Bin "ld65.exe"
if (-not (Test-Path $ca65)) { throw "ca65 not found at $ca65 (pass -Cc65Bin)" }

# name            DATA_CH VMADD_CH SIP_LINES OBJ
# OBJ=0 on all: hs_d5_noobj worked on the cart where hs_d5 (sprites on) did not
$variants = @(
    @("hs_d3",        3, 0, 150, 0),   # 12 B/line: comfortable baseline
    @("hs_d4",        4, 0, 150, 0),   # 16 B/line
    @("hs_d5",        5, 0, 150, 0),   # 20 B/line: the target
    @("hs_d6",        6, 0, 150, 0),   # 24 B/line: est. ~7 dots over
    @("hs_d5a",       5, 1, 150, 0),   # 20 B/line + VMADD/line: hvdma.sfc's layout
    @("hs_d5_l127",   5, 0, 127, 0),   # one HDMA entry: no mid-band reload line
    @("hs_d6_l127",   6, 0, 127, 0)
)

# H-IRQ + GP-DMA ROM: one image, HTIME / bytes / trigger mode swept live from the joypad
$variants += ,@("irq_siphon", 0, 0, 150, 0)
# the same with a grid of outlined 8x8 sprites over the band: does an earlier blank save the sprite fetch?
$variants += ,@("irq_siphon_obj", 0, 0, 150, 2)

foreach ($v in $variants) {
    $name, $dc, $va, $sl, $ob = $v
    $obj = Join-Path $out "$name.o"
    $sfc = Join-Path $out "$name.sfc"
    Write-Host "== $name" -ForegroundColor Cyan
    if ($name -like "irq_siphon*") {
        & $ca65 --cpu 65816 -D SIP_LINES=$sl -D OBJ=$ob -o $obj (Join-Path $here "irq_siphon.s")
    } else {
        & $ca65 --cpu 65816 -D DATA_CH=$dc -D VMADD_CH=$va -D SIP_LINES=$sl -D OBJ=$ob `
            -o $obj (Join-Path $here "hdma_siphon.s")
    }
    if ($LASTEXITCODE -ne 0) { throw "ca65 $name failed" }
    & $ld65 -C (Join-Path $here "hdma_siphon.cfg") -o $sfc $obj
    if ($LASTEXITCODE -ne 0) { throw "ld65 $name failed" }

    $bytes = [System.IO.File]::ReadAllBytes($sfc)
    if ($bytes.Length -ne 0x8000) { throw "$name is $($bytes.Length) bytes, expected 32768" }
    $hdr = 0x7FC0
    $bytes[$hdr + 0x1C] = 0xFF; $bytes[$hdr + 0x1D] = 0xFF
    $bytes[$hdr + 0x1E] = 0;    $bytes[$hdr + 0x1F] = 0
    $sum = 0; foreach ($b in $bytes) { $sum += $b }
    $sum = $sum -band 0xFFFF; $comp = $sum -bxor 0xFFFF
    $bytes[$hdr + 0x1C] = [byte]($comp -band 0xFF); $bytes[$hdr + 0x1D] = [byte]($comp -shr 8)
    $bytes[$hdr + 0x1E] = [byte]($sum -band 0xFF);  $bytes[$hdr + 0x1F] = [byte]($sum -shr 8)
    [System.IO.File]::WriteAllBytes($sfc, $bytes)
    Remove-Item $obj
}
Write-Host "built $($variants.Count) ROMs in $out" -ForegroundColor Green
