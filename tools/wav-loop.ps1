<#
  wav-loop.ps1 -- a song's loop, in its WAV's smpl chunk, where
  hx_music_load finds it.

    .\tools\wav-loop.ps1 song.wav -Start 12.5 -End 74.25    # seconds
    .\tools\wav-loop.ps1 song.wav -StartFrame 551250 -EndFrame 3274424
    .\tools\wav-loop.ps1 song.wav -Start 12.5               # to the end of the file
    .\tools\wav-loop.ps1 song.wav                           # show it
    .\tools\wav-loop.ps1 song.wav -Clear                    # the whole track loops

  -End is the moment the loop ends, so the last frame played is the one before
  it; -EndFrame is that last frame itself, as the chunk holds it. Only the
  smpl chunk changes: the audio stays as it is.

  Public domain (CC0). No warranty.
#>
param(
  [Parameter(Position = 0, Mandatory = $true)][string]$File,
  [double]$Start = -1,
  [double]$End = -1,
  [long]$StartFrame = -1,
  [long]$EndFrame = -1,
  [switch]$Clear
)
$ErrorActionPreference = "Stop"
. (Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) "hx-audio-level.ps1")

if (-not (Test-Path $File)) { throw "no such file: $File" }
$File = (Resolve-Path $File).Path
$b = [IO.File]::ReadAllBytes($File)
$chunks = @(Get-HxWavChunks $b)
$fmt = $chunks | Where-Object { $_.Id -eq "fmt " } | Select-Object -First 1
$data = $chunks | Where-Object { $_.Id -eq "data" } | Select-Object -First 1
if (-not $fmt -or -not $data) { throw "$File has no fmt or data chunk" }
$rate = [BitConverter]::ToUInt32($b, $fmt.Pos + 12)
$align = [BitConverter]::ToUInt16($b, $fmt.Pos + 20)
if (-not $align) { throw "$File has a block size of 0" }
$frames = [long] [Math]::Floor($data.Len / $align)
$name = Split-Path -Leaf $File

function Show-Loop($s, $e) {
  $inv = [Globalization.CultureInfo]::InvariantCulture
  "$name`: frames $s to $e of $frames, " + (($s / $rate).ToString("0.000", $inv)) + " s to " + ((($e + 1) / $rate).ToString("0.000", $inv)) + " s"
}

if ($Clear) {
  Set-HxSmpl $File $null
  "$name`: no loop: the whole track repeats"
  return
}
if ($Start -lt 0 -and $End -lt 0 -and $StartFrame -lt 0 -and $EndFrame -lt 0) {
  $c = Get-HxSmpl $File
  if (-not $c -or $c.Length -lt 68 -or [BitConverter]::ToUInt32($c, 36) -eq 0) { return "$name`: no loop: the whole track repeats" }
  return Show-Loop ([BitConverter]::ToUInt32($c, 52)) ([BitConverter]::ToUInt32($c, 56))
}

$s = if ($StartFrame -ge 0) { $StartFrame } elseif ($Start -ge 0) { [long] [Math]::Round($Start * $rate) } else { 0L }
$e = if ($EndFrame -ge 0) { $EndFrame } elseif ($End -ge 0) { [long] [Math]::Round($End * $rate) - 1 } else { $frames - 1 }
if ($e -ge $frames) { throw "the loop ends at frame $e, past the file's $frames frames" }
if ($s -ge $e) { throw "the loop starts at frame $s, at or after its end, frame $e" }

$c = New-Object byte[] 68
[Array]::Copy([Text.Encoding]::ASCII.GetBytes("smpl"), 0, $c, 0, 4)
[Array]::Copy([BitConverter]::GetBytes([uint32] 60), 0, $c, 4, 4)         # chunk size
[Array]::Copy([BitConverter]::GetBytes([uint32] ([Math]::Round(1e9 / $rate))), 0, $c, 16, 4)   # ns a sample
[Array]::Copy([BitConverter]::GetBytes([uint32] 60), 0, $c, 20, 4)        # MIDI unity note
[Array]::Copy([BitConverter]::GetBytes([uint32] 1), 0, $c, 36, 4)         # one loop
[Array]::Copy([BitConverter]::GetBytes([uint32] $s), 0, $c, 52, 4)
[Array]::Copy([BitConverter]::GetBytes([uint32] $e), 0, $c, 56, 4)
Set-HxSmpl $File $c
Show-Loop $s $e
