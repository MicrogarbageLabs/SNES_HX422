<#
  build-dmawin.ps1 -- build the FMV DMA window test (D1 + D2).

    .\snes\build-dmawin.ps1

  Produces build\sd\hx422\hx422_dmawin.sfc: a plain LoROM (carttype $00)
  that runs on the STOCK FXPak core. It measures the console, not the cart.

  Needs ca65/ld65 (cc65), default C:\cc65\bin.

  Public domain (CC0). No warranty.
#>
param([string] $Cc65Bin = "C:\cc65\bin")
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Split-Path -Parent $here
$obj  = Join-Path $repo "build\snes"
$sd   = Join-Path $repo "build\sd\hx422"
New-Item -ItemType Directory -Force $obj, $sd | Out-Null
function Step($m) { Write-Host "build-dmawin: $m" -ForegroundColor Cyan }

$ca65 = Join-Path $Cc65Bin "ca65.exe"
$ld65 = Join-Path $Cc65Bin "ld65.exe"
if (-not (Test-Path $ca65)) { throw "ca65 not found at $ca65 (pass -Cc65Bin)" }

$o = Join-Path $obj "dma_window.o"
$h = Join-Path $obj "dma_window_hdr.o"
$sfc = Join-Path $sd "hx422_dmawin.sfc"
& $ca65 --cpu 65816 -o $o (Join-Path $here "dma_window.s")
if ($LASTEXITCODE -ne 0) { throw "ca65 dma_window.s failed" }
& $ca65 --cpu 65816 -o $h (Join-Path $here "dma_window_header.s")
if ($LASTEXITCODE -ne 0) { throw "ca65 header failed" }
& $ld65 -C (Join-Path $here "lorom128k.cfg") -o $sfc $o $h
if ($LASTEXITCODE -ne 0) { throw "ld65 failed" }

# LoROM: header at file $7FC0. Complement $FFFF + checksum $0000 contribute
# the same 0x1FE as any real pair, so the plain byte sum is the checksum.
$b = [System.IO.File]::ReadAllBytes($sfc)
$hdr = 0x7FC0
$b[$hdr + 0x1C] = 0xFF; $b[$hdr + 0x1D] = 0xFF; $b[$hdr + 0x1E] = 0; $b[$hdr + 0x1F] = 0
$s = 0; foreach ($x in $b) { $s += $x }; $s = $s -band 0xFFFF; $c = $s -bxor 0xFFFF
$b[$hdr + 0x1C] = [byte]($c -band 0xFF); $b[$hdr + 0x1D] = [byte]($c -shr 8)
$b[$hdr + 0x1E] = [byte]($s -band 0xFF); $b[$hdr + 0x1F] = [byte]($s -shr 8)
[System.IO.File]::WriteAllBytes($sfc, $b)

if ($b[$hdr + 0x16] -ne 0x00) { throw "carttype must be 00 (stock core)" }
$rv = [int]$b[0x7FFC] + 256 * [int]$b[0x7FFD]
if ($b[$rv - 0x8000] -ne 0x78) { throw ("reset vector {0:X4} does not point at sei" -f $rv) }
$iv = [int]$b[0x7FEE] + 256 * [int]$b[0x7FEF]
Step ("{0} ({1} bytes, checksum {2:X4}, reset {3:X4}, irq {4:X4})" -f $sfc, $b.Length, $s, $rv, $iv)
