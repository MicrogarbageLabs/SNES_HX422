<#
  encode-fmv.ps1 -- a video in, an HX-422 .hxv out, in one command.

    .\tools\encode-fmv.ps1 movie.mp4                  # -> build\sd\hx422\fmv.hxv
    .\tools\encode-fmv.ps1 movie.mp4 -Seconds 30      # the first 30 s only
    .\tools\encode-fmv.ps1 movie.mp4 -Out intro.hxv   # any name or path
    .\tools\encode-fmv.ps1 movie.mp4 -Keep            # keep the FMV2 intermediate

  It runs the HX-421 encoder as it is (..\SNES_HX_421\tools\encode-fmv.ps1,
  branch fmv-height-option, at -Fps 20 -Height 200: 240x200, 20 fps, 44.1 kHz
  stereo), then tools/hx422_fmvpack.c, which lays the clip out for the player
  and self-checks every frame against the encoder's output before it writes
  anything. Copy the result to /hx422/ on the card; ex_fmv plays fmv.hxv.

  Needs: ffmpeg -- on PATH, ffmpeg.exe in this repo's tools\ (git ignores it
  there) or next to the HX-421 script, or MSYS2's (C:\msys64\mingw64\bin,
  pacman mingw-w64-x86_64-ffmpeg) -- and MSYS2 mingw64 gcc for the two tools,
  which are built when missing or out of date.

  Public domain (CC0). No warranty.
#>
param(
  [Parameter(Position = 0, Mandatory = $true)][string]$Video,
  [string]$Out = "",
  [int]$Seconds = 0,
  [string]$Hx421 = "",        # the HX-421 repo; default: next to this one
  [switch]$Keep               # keep the encoder's .fmv next to the output
)
$ErrorActionPreference = "Stop"

$here = Split-Path -Parent $MyInvocation.MyCommand.Path        # tools\
$repo = Split-Path -Parent $here
if ($Hx421 -eq "") { $Hx421 = Join-Path (Split-Path -Parent $repo) "SNES_HX_421" }
$enc421 = Join-Path $Hx421 "tools\encode-fmv.ps1"

if (-not (Test-Path $Video)) { throw "no such file: $Video" }
$Video = (Resolve-Path $Video).Path
if (-not (Test-Path $enc421)) { throw "the HX-421 encoder isn't at $enc421 (use -Hx421 <repo>)" }
if (-not (Select-String -Path $enc421 -Pattern '\$Height' -Quiet)) {
  throw "the HX-421 encoder has no -Height: check out its branch fmv-height-option"
}

if ($Out -eq "") { $Out = Join-Path $repo "build\sd\hx422\fmv.hxv" }
# against PowerShell's location, not the process's (.NET's GetFullPath uses the latter)
$Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
New-Item -ItemType Directory -Force (Split-Path -Parent $Out) | Out-Null

# mingw gcc needs a space-free TMP (the user's %TEMP% has a space in it)
$tmp = Join-Path $env:SystemDrive "mgtmp"
New-Item -ItemType Directory -Force $tmp | Out-Null
$env:TMP = $tmp; $env:TEMP = $tmp; $env:TMPDIR = $tmp
if (-not (Get-Command gcc -ErrorAction SilentlyContinue)) {
  $mingw = "C:\msys64\mingw64\bin"
  if (Test-Path (Join-Path $mingw "gcc.exe")) { $env:PATH = "$mingw;C:\msys64\usr\bin;$env:PATH" }
}

# ffmpeg: PATH, then this repo's tools\, the HX-421 script's folder, MSYS2's
if (-not (Get-Command ffmpeg -ErrorAction SilentlyContinue)) {
  $found = @($here, (Join-Path $Hx421 "tools"), "C:\msys64\mingw64\bin") | Where-Object { Test-Path (Join-Path $_ "ffmpeg.exe") } | Select-Object -First 1
  if (-not $found) { throw "ffmpeg not found: put ffmpeg.exe in $here (or on PATH)" }
  $env:PATH = "$found;$env:PATH"
}

# ---- 1) the HX-421 encoder: video + audio -> FMV2 (240x200, 20 fps) ----------
$work = Join-Path $repo "build\fmvenc"
New-Item -ItemType Directory -Force $work | Out-Null
$base = Join-Path $work ([IO.Path]::GetFileNameWithoutExtension($Video))
$fmv  = "$base.fmv"
if (Test-Path $fmv) { Remove-Item $fmv }

Write-Host "== encode (HX-421 encoder, 240x200 20 fps) =="
$encArgs = @{ Video = $Video; Fps = 20; Height = 200; Out = $base }
if ($Seconds -gt 0) { $encArgs.Seconds = $Seconds }
& $enc421 @encArgs
if (-not (Test-Path $fmv)) { throw "the encoder didn't write $fmv" }

# ---- 2) the HX-422 packer: FMV2 -> .hxv --------------------------------------
$packSrc = Join-Path $here "hx422_fmvpack.c"
$packer  = Join-Path $repo "build\hx422_fmvpack.exe"
if (-not (Test-Path $packer) -or (Get-Item $packSrc).LastWriteTime -gt (Get-Item $packer).LastWriteTime) {
  if (-not (Get-Command gcc -ErrorAction SilentlyContinue)) { throw "hx422_fmvpack.exe needs building and there's no gcc (MSYS2 mingw64)" }
  Write-Host "building hx422_fmvpack ..."
  gcc -std=c11 -Wall -O2 -o $packer $packSrc
  if ($LASTEXITCODE -ne 0) { throw "hx422_fmvpack didn't build" }
}

Write-Host ""
Write-Host "== pack (HX-422, self-checked) =="
& $packer $fmv $Out
if ($LASTEXITCODE -ne 0) { throw "hx422_fmvpack failed: nothing written" }

if ($Keep) {
  $kept = [IO.Path]::ChangeExtension($Out, ".fmv")
  Move-Item -Force $fmv $kept
  Write-Host "kept the encoder's clip: $kept"
} else {
  Remove-Item $fmv
}

Write-Host ""
Write-Host "done: $Out"
Write-Host "copy it to /hx422/ on the card (ex_fmv plays /hx422/fmv.hxv)"
