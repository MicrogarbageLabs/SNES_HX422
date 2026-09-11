<#
  build-probe.ps1 -- build the HX-422 core probe ROM.

    .\snes\build-probe.ps1        -> build\sd\hx422\hx422_probe.sfc

  Patches the header checksum, then checks the two properties the test rests
  on: carttype $E3 (so the firmware picks fpga_hx422.bi3) and $FF filler at
  the file offset the signature window mirrors to (so the stock-core case
  reads filler, never real code).

  Needs ca65/ld65 (cc65), default C:\cc65\bin.
#>
param([string] $Cc65Bin = "C:\cc65\bin")
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Split-Path -Parent $here
$obj  = Join-Path $repo "build\snes"
$out  = Join-Path $repo "build\sd\hx422"
New-Item -ItemType Directory -Force $obj, $out | Out-Null
function Step($m) { Write-Host "build-probe: $m" -ForegroundColor Cyan }

$ca65 = Join-Path $Cc65Bin "ca65.exe"
$ld65 = Join-Path $Cc65Bin "ld65.exe"
if (-not (Test-Path $ca65)) { throw "ca65 not found at $ca65 (pass -Cc65Bin)" }

$sfc = Join-Path $out "hx422_probe.sfc"
& $ca65 --cpu 65816 -I $here -o "$obj\hx422_probe.o"  "$here\hx422_probe.s"
if ($LASTEXITCODE -ne 0) { throw "ca65 hx422_probe.s failed" }
& $ca65 --cpu 65816 -o "$obj\hx422_header.o" "$here\hx422_header.s"
if ($LASTEXITCODE -ne 0) { throw "ca65 hx422_header.s failed" }
& $ld65 -C "$here\lorom128k.cfg" -o $sfc "$obj\hx422_probe.o" "$obj\hx422_header.o"
if ($LASTEXITCODE -ne 0) { throw "ld65 failed" }

$bytes = [System.IO.File]::ReadAllBytes($sfc)
if ($bytes.Length -ne 0x20000) { throw "image is $($bytes.Length) bytes, expected 131072" }

# checksum over the image with complement FFFF / sum 0000 in place
$sum = 0
foreach ($b in $bytes) { $sum += $b }
$sum = $sum -band 0xFFFF
$comp = $sum -bxor 0xFFFF
$hdr = 0x7FC0
$bytes[$hdr + 0x1C] = [byte]($comp -band 0xFF)
$bytes[$hdr + 0x1D] = [byte](($comp -shr 8) -band 0xFF)
$bytes[$hdr + 0x1E] = [byte]($sum -band 0xFF)
$bytes[$hdr + 0x1F] = [byte](($sum -shr 8) -band 0xFF)
[System.IO.File]::WriteAllBytes($sfc, $bytes)
Step ("linked {0}, checksum {1:X4}" -f $sfc, $sum)

if ($bytes[$hdr + 0x15] -ne 0x30 -or $bytes[$hdr + 0x16] -ne 0xE3) {
    throw ("header map/carttype {0:X2}/{1:X2}, expected 30/E3" -f $bytes[$hdr + 0x15], $bytes[$hdr + 0x16])
}
if ($bytes[$hdr + 0x17] -ne 0x07) { throw "ROM size byte must be 07 (128 KB) so the ROM mask matches the image" }
Step "header map 30 / carttype E3 / 128 KB -> selects /sd2snes/fpga_hx422.bi3"

# bank $3F of a 128 KB LoROM mirrors to bank $03: $3F:F000 -> file 3*$8000 + $7000
$sigoff = 0x1F000
$fill = $bytes[$sigoff..($sigoff + 7)]
if (($fill | Where-Object { $_ -ne 0xFF }).Count -ne 0) {
    throw "file offset 1F000 is not FF filler -- the stock-core case would read real ROM data"
}
Step "signature window mirrors onto FF filler (file 1F000-1F007)"

# ---- emulator twins ----------------------------------------------------------
# Emulators don't know carttype $E3 and have no fabric behind $3F:F000, so these
# are for checking the probe's own code, not the core. Carttype $00 (plain ROM).
#   _emu_stock : filler at the window     -> the "STOCK CORE" screen
#   _emu_422   : the signature baked into ROM at the window -> the "HX422 CORE
#                LOADED" screen and the soak loop (FRAMES climbs, ERRS stays 0)
function Write-Twin([string] $name, [byte[]] $sig) {
    $t = [byte[]]$bytes.Clone()
    $t[$hdr + 0x16] = 0x00
    if ($sig) { for ($i = 0; $i -lt 8; $i++) { $t[$sigoff + $i] = $sig[$i] } }
    $t[$hdr + 0x1C] = 0xFF; $t[$hdr + 0x1D] = 0xFF; $t[$hdr + 0x1E] = 0; $t[$hdr + 0x1F] = 0
    $s = 0; foreach ($b in $t) { $s += $b }; $s = $s -band 0xFFFF; $c = $s -bxor 0xFFFF
    $t[$hdr + 0x1C] = [byte]($c -band 0xFF); $t[$hdr + 0x1D] = [byte]($c -shr 8)
    $t[$hdr + 0x1E] = [byte]($s -band 0xFF); $t[$hdr + 0x1F] = [byte]($s -shr 8)
    [System.IO.File]::WriteAllBytes((Join-Path $obj $name), $t)
    Step "emulator twin build\snes\$name"
}
Write-Twin "hx422_probe_emu_stock.sfc" $null
Write-Twin "hx422_probe_emu_422.sfc" ([byte[]](0x48, 0x58, 0x34, 0x32, 0x32, 0x00, 0x01, 0xA5))
