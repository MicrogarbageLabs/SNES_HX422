<#
  music-wav.ps1 -- a song (MP3 or anything Windows plays) to the WAV the HX-422's music player
  streams: 44.1 kHz stereo 16-bit, cut after its loop's end, with the loop in its smpl chunk
  (where hx_music_load and the stream lanes find it). The intro plays once, then the loop repeats.

    .\tools\music-wav.ps1 bkg.mp3 -LoopStart 705600 -LoopEnd 7937999 -Out build\sd\hx422\bkg.wav

  -LoopStart  the loop's first frame: the intro is frames 0 to LoopStart - 1
  -LoopEnd    the loop's LAST frame (played; then back to LoopStart). Anything after it, an outro,
              is dropped
  -Out        the WAV (default: beside the input, .wav)
  Frames are at 44.1 kHz, counted from the decoder's first sample: an MP3's encoder delay (some
  hundreds to ~2,000 frames of lead-in) isn't removed, so positions taken from the uncompressed
  original can sit that much early here. Listen to the seam (it prints where the loop's end and
  start are, and how loud: a quiet end means a fade, not a loop).

  Uses build\mf_decode.exe (tools\mf_decode.c, Windows' own decoders), built here when missing.

  Public domain (CC0). No warranty.
#>
param(
  [Parameter(Position = 0, Mandatory = $true)][string]$In,
  [Parameter(Mandatory = $true)][long]$LoopStart,
  [Parameter(Mandatory = $true)][long]$LoopEnd,
  [string]$Out = ""
)
$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent $PSScriptRoot
if (-not (Test-Path $In)) { throw "no such file: $In" }
$In = (Resolve-Path $In).Path
if (-not $Out) { $Out = [IO.Path]::ChangeExtension($In, ".wav") }
$Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)   # against PowerShell's folder, not .NET's
if ($LoopStart -lt 0 -or $LoopEnd -le $LoopStart) { throw "the loop's start ($LoopStart) must come before its end ($LoopEnd)" }

$dec = Join-Path $repo "build\mf_decode.exe"
if (-not (Test-Path $dec)) {
  $env:PATH = "C:\msys64\mingw64\bin;" + $env:PATH
  $env:TMP = "C:\mgtmp"; $env:TEMP = "C:\mgtmp"
  New-Item -ItemType Directory -Force (Split-Path $dec) | Out-Null
  & gcc -O2 -o $dec (Join-Path $repo "tools\mf_decode.c") -lmfplat -lmfreadwrite -lmfuuid -lole32
  if ($LASTEXITCODE) { throw "mf_decode didn't build" }
}

# decode, keeping everything up to the loop's end
& $dec $In $Out ($LoopEnd + 1)
if ($LASTEXITCODE) { throw "decoding $In failed" }

$b = [IO.File]::ReadAllBytes($Out)
$frames = ($b.Length - 44) / 4
if ($frames -lt $LoopEnd + 1) {
  Remove-Item $Out -Force                                # no half-made WAV left behind
  $inv0 = [Globalization.CultureInfo]::InvariantCulture
  throw ("$In has $frames frames (" + ($frames / 44100.0).ToString("0.000", $inv0) + " s): the loop's end, frame $LoopEnd, is past it")
}

# how loud each end of the seam is (the peak over 0.1 s): a loop's end should be as loud as its start
function Peak([long]$from) {
  $p = 0
  $to = [Math]::Min($from + 4410, $frames)
  for ($f = [Math]::Max(0, $from); $f -lt $to; $f++) {
    for ($c = 0; $c -lt 2; $c++) {
      $v = [Math]::Abs([int][BitConverter]::ToInt16($b, 44 + 4 * $f + 2 * $c))
      if ($v -gt $p) { $p = $v }
    }
  }
  return $p
}
$inv = [Globalization.CultureInfo]::InvariantCulture
$endPeak = Peak ($LoopEnd + 1 - 4410)
$startPeak = Peak $LoopStart
"intro {0} s, loop {1} s to {2} s; the loop's last 0.1 s peaks at {3}, its first 0.1 s at {4}" -f `
  ($LoopStart / 44100.0).ToString("0.000", $inv), ($LoopStart / 44100.0).ToString("0.000", $inv),
  (($LoopEnd + 1) / 44100.0).ToString("0.000", $inv), $endPeak, $startPeak
if ($endPeak * 8 -lt $startPeak) { "WARNING: the loop ends much quieter than it starts: a fade or the song's end, not a loop point" }

& (Join-Path $PSScriptRoot "wav-loop.ps1") $Out -StartFrame $LoopStart -EndFrame $LoopEnd
"wrote $Out"

# the seam to listen to: the loop's last 4 s straight into its first 4 s, as the game will play it
$n = 4 * 44100
$a0 = [Math]::Max($LoopStart, $LoopEnd + 1 - $n)
$a1 = [Math]::Min($LoopEnd + 1, $LoopStart + $n)
$len = (($LoopEnd + 1 - $a0) + ($a1 - $LoopStart)) * 4
$seam = New-Object byte[] (44 + $len)
[Array]::Copy($b, 0, $seam, 0, 44)
[BitConverter]::GetBytes([uint32](36 + $len)).CopyTo($seam, 4)
[BitConverter]::GetBytes([uint32]$len).CopyTo($seam, 40)
[Array]::Copy($b, 44 + 4 * $a0, $seam, 44, ($LoopEnd + 1 - $a0) * 4)
[Array]::Copy($b, 44 + 4 * $LoopStart, $seam, 44 + ($LoopEnd + 1 - $a0) * 4, ($a1 - $LoopStart) * 4)
$seamPath = [IO.Path]::ChangeExtension($Out, $null).TrimEnd('.') + "_seam.wav"
[IO.File]::WriteAllBytes($seamPath, $seam)
"the seam, to listen to: $seamPath (the loop's last 4 s, then back to its start)"
