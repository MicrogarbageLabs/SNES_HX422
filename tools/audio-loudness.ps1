<#
  audio-loudness.ps1 -- bring a game's WAVs to one loudness reference before
  they go on the card, keeping each file's format so the cart plays it as
  before.

    .\tools\audio-loudness.ps1 assets\audio                   # every WAV under it, by folder
    .\tools\audio-loudness.ps1 assets\audio -Report           # measure only, write nothing
    .\tools\audio-loudness.ps1 boss.wav -Kind music           # one file
    .\tools\audio-loudness.ps1 assets\audio -Music -18 -Voice -15

  What it does, per kind (one gain for the whole file, never compression):
    music  integrated loudness to -Music LUFS (default -16)
    voice  integrated loudness to -Voice LUFS (default -16)
    sfx    peak to -Ceiling (they're meant to differ; their levels are set
           by design, with the mixer's gains: hx_sfx_play's volume)
  Nothing is pushed past -Ceiling dBTP (default -1). A quiet, peaky file
  that can't reach its target without going past it stops there, and the
  report marks it CAPPED: a limiter in the sound editor is the fix, if it
  matters.

  Then balance at run time, not in the files: hx_music_volume (200 of 256
  by default), hx_line_volume (230), and each effect's volume and pan. The
  mixer sums in 18 bits and clamps rather than wraps, so normal levels
  leave plenty of room.

  The kind comes from -Kind, or from a folder in the file's path: music,
  bgm, song -> music; voice, vo, dialog, dialogue, speech -> voice; sfx,
  se, fx, effects -> sfx. A file it can't place is skipped and named.

  Output keeps the codec, rate, channels and (for IMA ADPCM) block size,
  under -Out (default build\audio) in the same folder layout; the inputs
  are never touched. It warns about any file the library won't load as
  that kind (hx_audio: music 16-bit PCM mono/stereo; voice mono 8/16-bit
  PCM; effects mono 8/16-bit PCM or IMA ADPCM).

  Needs ffmpeg (PATH, tools\, or MSYS2 mingw64). Loudness is EBU R128
  (ffmpeg's loudnorm, measuring only): tools\hx-audio-level.ps1, which the
  FMV encoder shares.

  Public domain (CC0). No warranty.
#>
param(
  [Parameter(Position = 0, Mandatory = $true)][string[]]$Path,
  [string]$Out = "",
  [ValidateSet("auto", "music", "voice", "sfx")][string]$Kind = "auto",
  [double]$Music = -16,
  [double]$Voice = -16,
  [double]$Ceiling = -1,
  [switch]$Report
)
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Split-Path -Parent $here
. (Join-Path $here "hx-audio-level.ps1")

if (-not (Get-Command ffmpeg -ErrorAction SilentlyContinue)) {
  $found = @($here, "C:\msys64\mingw64\bin") | Where-Object { Test-Path (Join-Path $_ "ffmpeg.exe") } | Select-Object -First 1
  if (-not $found) { throw "ffmpeg not found: put ffmpeg.exe in $here (or on PATH)" }
  $env:PATH = "$found;$env:PATH"
}
if ($Out -eq "") { $Out = Join-Path $repo "build\audio" }
$Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
$inv = [Globalization.CultureInfo]::InvariantCulture

# ---- the files, each with the folder it's relative to ----
$items = @()
foreach ($p in $Path) {
  if (-not (Test-Path $p)) { throw "no such file or folder: $p" }
  $full = (Get-Item (Resolve-Path $p).Path).FullName   # the long name: Get-ChildItem gives long names
  if (Test-Path $full -PathType Container) {
    Get-ChildItem $full -Recurse -File -Filter *.wav | ForEach-Object {
      $items += @{ File = $_.FullName; Rel = $_.FullName.Substring($full.Length).TrimStart('\', '/') }
    }
  } else {
    $items += @{ File = $full; Rel = (Split-Path -Leaf $full) }
  }
}
if (-not $items) { throw "no .wav files in $($Path -join ', ')" }

function Kind-Of([string]$file) {
  if ($Kind -ne "auto") { return $Kind }
  $parts = (Split-Path -Parent $file) -split '[\\/]' | ForEach-Object { $_.ToLowerInvariant() }
  [array]::Reverse($parts)
  foreach ($d in $parts) {
    if ($d -in @("music", "bgm", "song", "songs")) { return "music" }
    if ($d -in @("voice", "voices", "vo", "dialog", "dialogue", "speech")) { return "voice" }
    if ($d -in @("sfx", "se", "fx", "effects")) { return "sfx" }
  }
  return $null
}

function Probe([string]$file) {
  $prev = $ErrorActionPreference; $ErrorActionPreference = "Continue"
  try {
    $j = & ffprobe -v error -select_streams a:0 -show_entries stream=codec_name,sample_rate,channels,bits_per_sample,block_align -of json "$file" | Out-String
  } finally { $ErrorActionPreference = $prev }
  $s = ($j | ConvertFrom-Json).streams[0]
  if (-not $s) { throw "ffprobe found no audio in $file" }
  return $s
}

# the fmt chunk's block align (ffprobe doesn't report it for every codec)
function Block-Align([string]$file) {
  $b = [IO.File]::ReadAllBytes($file)
  $at = 12
  while ($at + 8 -le $b.Length) {
    $id = [Text.Encoding]::ASCII.GetString($b, $at, 4)
    $n = [BitConverter]::ToUInt32($b, $at + 4)
    if ($id -eq "fmt ") { return [BitConverter]::ToUInt16($b, $at + 8 + 12) }
    $at += 8 + $n + ($n -band 1)
  }
  throw "no fmt chunk in $file"
}

# will hx_audio load it as this kind? "" = yes, else why not
function Cart-Check($s, [string]$k) {
  $codec = $s.codec_name; $ch = [int]$s.channels
  switch ($k) {
    "music" { if ($codec -ne "pcm_s16le" -or $ch -gt 2) { return "music must be 16-bit PCM, mono or stereo" } }
    "voice" { if (($codec -ne "pcm_s16le" -and $codec -ne "pcm_u8") -or $ch -ne 1) { return "voice must be mono 8/16-bit PCM" } }
    "sfx"   { if (($codec -notin @("pcm_s16le", "pcm_u8", "adpcm_ima_wav")) -or $ch -ne 1) { return "effects must be mono 8/16-bit PCM or IMA ADPCM" } }
  }
  return ""
}

$rows = @()
$skipped = @()
foreach ($it in $items) {
  $k = Kind-Of $it.File
  if (-not $k) { $skipped += $it.Rel; continue }
  $s = Probe $it.File
  $lv = Get-HxLevel $it.File
  $target = if ($k -eq "music") { $Music } elseif ($k -eq "voice") { $Voice } else { 0 }
  $g = Get-HxGain $lv $k $target $Ceiling
  $warn = Cart-Check $s $k
  $row = [ordered]@{
    File = $it.Rel; Kind = $k; Format = "$($s.codec_name) $($s.sample_rate) Hz $($s.channels) ch"
    In = "$(Format-HxDb $lv.I) LUFS / $(Format-HxDb $lv.TP) dBTP"
    Gain = [string]::Format($inv, "{0:+0.0;-0.0} dB", $g.Gain); Rule = $g.Why; Outcome = ""; Note = $warn
  }

  if (-not $Report) {
    $dst = Join-Path $Out $it.Rel
    New-Item -ItemType Directory -Force (Split-Path -Parent $dst) | Out-Null
    $codecArgs = "-c:a $($s.codec_name) -ar $($s.sample_rate) -ac $($s.channels)"
    if ($s.codec_name -eq "adpcm_ima_wav") { $codecArgs += " -block_size $(Block-Align $it.File)" }
    # Lossy formats (IMA ADPCM, 8-bit) add their own error, which can lift
    # the true peak a few tenths past the ceiling: measure what was written
    # and, if so, write it again with the gain trimmed by the overshoot.
    $gain = $g.Gain
    for ($pass = 0; $pass -lt 3; $pass++) {
      $vol = [string]::Format($inv, "{0:0.00}", $gain)
      # bitexact + no metadata: a plain RIFF with no LIST chunk ahead of "data"
      $line = "ffmpeg -hide_banner -loglevel error -y -i `"$($it.File)`" -af volume=${vol}dB $codecArgs -fflags +bitexact -flags +bitexact -map_metadata -1 `"$dst`""
      $prev = $ErrorActionPreference; $ErrorActionPreference = "Continue"
      & $script:HxComspec /c $line
      $code = $LASTEXITCODE
      $ErrorActionPreference = $prev
      if ($code -ne 0) { throw "ffmpeg failed on $($it.File)" }
      $smpl = Get-HxSmpl $it.File        # ffmpeg drops the loop
      if ($smpl) { Set-HxSmpl $dst $smpl }
      $lo = Get-HxLevel $dst
      $over = $lo.TP - $Ceiling
      if ([double]::IsNegativeInfinity($lo.TP) -or $over -le 0.05) { break }
      $gain -= $over + 0.05
    }
    if ($gain -ne $g.Gain) { $row.Gain = [string]::Format($inv, "{0:+0.0;-0.0} dB", $gain) }
    $row.Outcome = "$(Format-HxDb $lo.I) LUFS / $(Format-HxDb $lo.TP) dBTP"
    if ($g.Capped) { $row.Note = (@("CAPPED: $(Format-HxDb ($lv.I + $g.Gain)) LUFS of $(Format-HxDb $target)", $row.Note) | Where-Object { $_ }) -join "; " }
  } elseif ($g.Capped) {
    $row.Note = (@("would be CAPPED at $(Format-HxDb ($lv.I + $g.Gain)) LUFS", $row.Note) | Where-Object { $_ }) -join "; "
  }
  $rows += [pscustomobject]$row
}

$cols = if ($Report) { "File", "Kind", "Format", "In", "Gain", "Rule", "Note" } else { "File", "Kind", "In", "Gain", "Outcome", "Note" }
$rows | Format-Table -AutoSize -Wrap -Property $cols | Out-String -Width 220 | Write-Host
if ($skipped) { Write-Host "skipped (no -Kind and no music/voice/sfx folder in the path): $($skipped -join ', ')" -ForegroundColor Yellow }
if (-not $Report) { Write-Host "wrote $($rows.Count) file(s) under $Out" }
