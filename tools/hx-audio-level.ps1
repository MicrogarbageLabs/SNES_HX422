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

function Format-HxDb([double]$v) {
  if ([double]::IsNegativeInfinity($v)) { return "-inf" }
  return [string]::Format([Globalization.CultureInfo]::InvariantCulture, "{0:0.0}", $v)
}
