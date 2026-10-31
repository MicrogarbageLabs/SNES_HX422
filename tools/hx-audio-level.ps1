<#
  hx-audio-level.ps1 -- loudness measurement and the gain rule shared by
  tools\audio-loudness.ps1 (game assets) and tools\encode-fmv2l.ps1 (FMV
  soundtracks). Dot-source it; it defines functions only.

  Loudness is EBU R128 integrated loudness (LUFS) with true peak (dBTP),
  from ffmpeg's loudnorm filter in measure-only mode. The gain is always ONE
  number for the whole file (ffmpeg's volume filter), never compression:
  dynamics are the sound designer's, levels are the build's.

    Get-HxLevel <file> [<raw format>] -> @{ I; TP; Peak; Seconds }
    Get-HxGain  <level> <kind> ...    -> @{ Gain; Capped; Why }

  Public domain (CC0). No warranty.
#>

# A WAV's smpl chunk, which holds its loop. ffmpeg drops it, so what rewrites a
# WAV carries it across. Get-HxSmpl: the whole chunk's bytes, or $null.
# Set-HxSmpl: replaces it ($null removes it), at the end of the file.
function Get-HxWavChunks([byte[]]$b) {
  if ($b.Length -lt 12 -or [Text.Encoding]::ASCII.GetString($b, 0, 4) -ne "RIFF" -or [Text.Encoding]::ASCII.GetString($b, 8, 4) -ne "WAVE") { throw "not a WAV" }
  $pos = 12
  while ($pos + 8 -le $b.Length) {
    $len = [BitConverter]::ToUInt32($b, $pos + 4)
    [pscustomobject]@{ Id = [Text.Encoding]::ASCII.GetString($b, $pos, 4); Pos = $pos; Len = $len }
    $pos += 8 + $len + ($len -band 1)
  }
}

function Get-HxSmpl([string]$file) {
  $b = [IO.File]::ReadAllBytes($file)
  $c = Get-HxWavChunks $b | Where-Object { $_.Id -eq "smpl" } | Select-Object -First 1
  if (-not $c) { return $null }
  $o = New-Object byte[] (8 + $c.Len)
  [Array]::Copy($b, $c.Pos, $o, 0, $o.Length)
  return ,$o
}

function Set-HxSmpl([string]$file, [byte[]]$chunk) {
  $b = [IO.File]::ReadAllBytes($file)
  $out = New-Object IO.MemoryStream
  $out.Write($b, 0, 12)
  foreach ($c in (Get-HxWavChunks $b)) {
    if ($c.Id -eq "smpl") { continue }
    $n = [Math]::Min(8 + $c.Len + ($c.Len -band 1), $b.Length - $c.Pos)
    $out.Write($b, $c.Pos, $n)
  }
  if ($chunk) {
    $out.Write($chunk, 0, $chunk.Length)
    if ($chunk.Length -band 1) { $out.WriteByte(0) }
  }
  $r = $out.ToArray()
  [Array]::Copy([BitConverter]::GetBytes([uint32]($r.Length - 8)), 0, $r, 4, 4)
  [IO.File]::WriteAllBytes($file, $r)
}

$script:HxComspec = if ($env:ComSpec) { $env:ComSpec } else { Join-Path $env:SystemRoot "system32\cmd.exe" }

# $fmt is what ffmpeg needs before -i for a headerless file, e.g.
# "-f s16le -ar 44100 -ac 2"; empty for a WAV.
function Get-HxLevel([string]$file, [string]$fmt = "") {
  $prev = $ErrorActionPreference
  $ErrorActionPreference = "Continue"
  try {
    $out = & $script:HxComspec /c "ffmpeg -hide_banner -nostats $fmt -i `"$file`" -af loudnorm=print_format=json,volumedetect -f null NUL 2>&1"
  } finally { $ErrorActionPreference = $prev }
  $text = ($out | Out-String)
  $num = { param($re) $m = [regex]::Match($text, $re); if ($m.Success) { $m.Groups[1].Value } else { $null } }
  $i  = & $num '"input_i"\s*:\s*"(-?inf|-?[\d.]+)"'
  $tp = & $num '"input_tp"\s*:\s*"(-?inf|-?[\d.]+)"'
  $pk = & $num 'max_volume:\s*(-?inf|-?[\d.]+) dB'
  $dur = & $num 'Duration:\s*(\d+:\d+:[\d.]+)'
  $toD = { param($s) if ($null -eq $s -or $s -match 'inf') { [double]::NegativeInfinity } else { [double]::Parse($s, [Globalization.CultureInfo]::InvariantCulture) } }
  $secs = if ($dur) { [TimeSpan]::Parse($dur).TotalSeconds } else { 0 }
  return @{ I = (& $toD $i); TP = (& $toD $tp); Peak = (& $toD $pk); Seconds = $secs }
}

# music / voice: to $Target LUFS, but never past $Ceiling dBTP (then it stays
#   quieter than the target, and says so). Under 0.5 s there's no integrated
#   loudness to speak of: those fall back to peak, like effects.
# sfx: peak to $Ceiling dBTP. Effects are short and meant to differ (a
#   footstep isn't an explosion): this only gives them all the same headroom,
#   and their level is set by design, through the mixer's gains.
function Get-HxGain($lv, [string]$kind, [double]$Target, [double]$Ceiling) {
  $tp = if ([double]::IsNegativeInfinity($lv.TP)) { $lv.Peak } else { $lv.TP }
  if ([double]::IsNegativeInfinity($tp)) { return @{ Gain = 0.0; Capped = $false; Why = "silent" } }
  $byPeak = $Ceiling - $tp
  if ($kind -eq "sfx" -or $lv.Seconds -lt 0.5 -or [double]::IsNegativeInfinity($lv.I)) {
    $why = if ($kind -eq "sfx") { "peak" } else { "peak (too short to measure loudness)" }
    return @{ Gain = $byPeak; Capped = $false; Why = $why }
  }
  $g = $Target - $lv.I
  if ($g -gt $byPeak) { return @{ Gain = $byPeak; Capped = $true; Why = "loudness, capped by peak" } }
  return @{ Gain = $g; Capped = $false; Why = "loudness" }
}

# ---- FMV soundtracks (tools\encode-fmv2l.ps1, tools\encode-hxv.ps1) ----

function Invoke-HxCmd([string]$line) {      # cmd.exe, judged by its exit code
  $prev = $ErrorActionPreference
  $ErrorActionPreference = "Continue"
  try { & $script:HxComspec /c $line } finally { $ErrorActionPreference = $prev }
  if ($LASTEXITCODE -ne 0) { throw "failed ($LASTEXITCODE): $line" }
}

# A soundtrack as raw s16le 44.1 kHz stereo, cut like the video ($cut and
# $dur are "-ss S " / "-t T " or ""): $src "" = the video's own audio,
# "a:N" = its audio stream N, anything else a file. Returns $false when
# the video has no audio (only for $src "").
function Get-HxPcm([string]$video, [string]$src, [string]$cut, [string]$dur, [string]$pcm) {
  if ($src -eq "") {
    $prev = $ErrorActionPreference; $ErrorActionPreference = "Continue"
    try { & $script:HxComspec /c "ffmpeg -hide_banner -loglevel error -y $cut-i `"$video`" $dur-vn -ar 44100 -ac 2 -f s16le `"$pcm`"" }
    finally { $ErrorActionPreference = $prev }
    return (Test-Path $pcm) -and (Get-Item $pcm).Length -gt 0
  }
  if ($src -match '^a:(\d+)$') {
    Invoke-HxCmd "ffmpeg -hide_banner -loglevel error -y $cut-i `"$video`" $dur-map 0:a:$($Matches[1]) -vn -ar 44100 -ac 2 -f s16le `"$pcm`""
  } else {
    Invoke-HxCmd "ffmpeg -hide_banner -loglevel error -y $cut-i `"$src`" $dur-vn -ar 44100 -ac 2 -f s16le `"$pcm`""
  }
  return $true
}

# One gain for the whole soundtrack: $gain "auto" = to $loudness LUFS (as
# the game's music), never past -1 dBTP; a number = dB; "0" = as is.
function Set-HxPcmLevel([string]$pcm, [string]$gain, [double]$loudness, [string]$what) {
  if ($gain -eq "0") { return }
  $fmt = "-f s16le -ar 44100 -ac 2"
  if ($gain -eq "auto") {
    $lv = Get-HxLevel $pcm $fmt
    $lv.Seconds = (Get-Item $pcm).Length / (44100 * 4)   # raw PCM has no duration to report
    $g = Get-HxGain $lv "music" $loudness -1.0
    $db = $g.Gain
    $capped = if ($g.Capped) { "; capped by the peak, so it ends at $(Format-HxDb ($lv.I + $db)) LUFS" } else { "" }
    Write-Host ("  {0}: {1} LUFS, {2} dBTP: gain {3:+0.0;-0.0} dB to {4} LUFS{5}" -f $what, (Format-HxDb $lv.I), (Format-HxDb $lv.TP), $db, $loudness, $capped)
  } else {
    $db = [double]$gain
    Write-Host ("  {0}: gain {1:+0.0;-0.0} dB" -f $what, $db)
  }
  if ([Math]::Abs($db) -ge 0.1) {
    $vol = [string]::Format([Globalization.CultureInfo]::InvariantCulture, '{0:0.00}', $db)
    Invoke-HxCmd "ffmpeg -hide_banner -loglevel error -y $fmt -i `"$pcm`" -af volume=${vol}dB $fmt `"$pcm.gain`""
    Move-Item -Force "$pcm.gain" $pcm
  }
}

function Format-HxDb([double]$v) {
  if ([double]::IsNegativeInfinity($v)) { return "-inf" }
  return [string]::Format([Globalization.CultureInfo]::InvariantCulture, "{0:0.0}", $v)
}
