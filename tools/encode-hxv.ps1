<#
  encode-hxv.ps1 -- a video in, an HX-422 .hxv out, in either FMV mode.

    .\tools\encode-hxv.ps1 movie.mp4 -Mode 192hq                     # -> build\fmvenc\movie.hxv
    .\tools\encode-hxv.ps1 movie.mp4 -Mode 200 -Out intro.hxv
    .\tools\encode-hxv.ps1 movie.mp4 -Mode 192hq -Seconds 30 -Start 60
    .\tools\encode-hxv.ps1 movie.mp4 -Mode 192hq -Subs en.srt,ja.srt -SubLang eng,jpn
    .\tools\encode-hxv.ps1 movie.mp4 -Mode 200 -Audio a:1,dub_fr.wav -AudioLang eng,jpn,fra

  The two modes, one file type (the header's version says which):

    192hq  240x192, 20 fps: a 4bpp picture plus a 2bpp gray layer added by
           colour math, and subtitles on BG2 (up to 8 tracks). The better
           picture; it takes all of VRAM and every HDMA channel.
           (docs/fmv-2layer.md; header version 3/4)
    200    240x200, 20 fps: one 4bpp layer. Leaves room for other assets
           over the video -- sprites, a HUD -- so it has no subtitle layer.
           (tools/hx422_fmvpack.c; header version 2)

  Both modes:
    -Seconds, -Start   the part of the video to encode
    -Audio, -AudioLang more soundtracks, one per language, full mixes (up to
                       7 more): a:N is the video's own audio stream N,
                       anything else a file, cut the same way. The tags name
                       every track, the video's own first.
    -Gain, -Loudness   every soundtrack to -Loudness LUFS (-16, the game
                       music's reference: tools\audio-loudness.ps1), never
                       past -1 dBTP; -Gain <dB> instead, or -Gain 0 as is
  192hq only: -Subs, -SubLang, -SubStyle, -SubLibass, -NoBox, -BoxMargin, -Dither, -Gray, -Play
    (see tools\encode-fmv2l.ps1, which does the encoding)
  200 only: -Hx421, the HX-421 repo (its encoder does the tiles, unchanged;
    default: next to this repo, branch fmv-height-option)

  How 200 gets -Start and the levelled soundtrack without changing the
  HX-421 encoder: the clip is first cut to a lossless 240x200, 20 fps
  intermediate carrying the soundtrack already levelled. The encoder's own
  scale and frame rate are then exact no-ops, and its audio is ours.

  Needs ffmpeg (PATH, tools\, or MSYS2 mingw64) and MSYS2 mingw64 gcc.

  Public domain (CC0). No warranty.
#>
param(
  [Parameter(Position = 0, Mandatory = $true)][string]$Video,
  [Parameter(Mandatory = $true)][ValidateSet("200", "192hq")][string]$Mode,
  [string]$Out = "",
  [double]$Seconds = 0,
  [double]$Start = 0,
  [string]$Audio = "",
  [string]$AudioLang = "",
  [string]$Gain = "auto",
  [double]$Loudness = -16,
  [string]$Subs = "",
  [string]$SubLang = "",
  [string]$SubStyle = "",
  [switch]$NoBox,
  [string]$BoxMargin = "",
  [switch]$SubLibass,
  [int]$Dither = -1,
  [string]$Gray = "",
  [string]$Hx421 = "",
  [switch]$Play,
  [switch]$KeepTemp
)
$ErrorActionPreference = "Stop"

$here = Split-Path -Parent $MyInvocation.MyCommand.Path        # tools\
$repo = Split-Path -Parent $here
if (-not (Test-Path $Video)) { throw "no such file: $Video" }
$Video = (Resolve-Path $Video).Path
$work = Join-Path $repo "build\fmvenc"
New-Item -ItemType Directory -Force $work | Out-Null
if ($Out -eq "") { $Out = Join-Path $work ([IO.Path]::GetFileNameWithoutExtension($Video) + ".hxv") }
$Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
if ([IO.Path]::GetExtension($Out).ToLower() -ne ".hxv") { throw "-Out must be an .hxv file" }
New-Item -ItemType Directory -Force (Split-Path -Parent $Out) | Out-Null
$stem = [IO.Path]::GetFileNameWithoutExtension($Out)

# ===================== 192hq: the two-layer pipeline =====================
if ($Mode -eq "192hq") {
  $fmv3 = Join-Path $work "$stem.fmv3"
  $a = @{ Video = $Video; Out = $fmv3; Height = 192; Seconds = $Seconds; Start = $Start
          Gain = $Gain; Loudness = $Loudness; Audio = $Audio; AudioLang = $AudioLang
          Subs = $Subs; SubLang = $SubLang; SubStyle = $SubStyle; Dither = $Dither; Gray = $Gray }
  if ($Play) { $a.Play = $true }
  if ($KeepTemp) { $a.KeepTemp = $true }
  if ($NoBox) { $a.NoBox = $true }
  if ($SubLibass) { $a.SubLibass = $true }
  if ($BoxMargin -ne "") { $a.BoxMargin = $BoxMargin }
  & (Join-Path $here "encode-fmv2l.ps1") @a
  $made = Join-Path $work "$stem.hxv"
  if ($made -ne $Out) { Move-Item -Force $made $Out }
  Write-Host ""
  Write-Host "done: $Out  (192hq; the .fmv3 and preview are in $work)"
  return
}

# ===================== 200: one 4bpp layer =====================
foreach ($p in @("Subs", "SubLang", "SubStyle", "Gray", "BoxMargin")) {
  if ((Get-Variable $p).Value -ne "") { throw "-$p is 192hq only: the 200 mode has no subtitle layer" }
}
if ($Dither -ge 0) { throw "-Dither is 192hq only" }
if ($Play) { Write-Host "(-Play: the 200 mode makes no preview)" }

if ($Hx421 -eq "") { $Hx421 = Join-Path (Split-Path -Parent $repo) "SNES_HX_421" }
$enc421 = Join-Path $Hx421 "tools\encode-fmv.ps1"
if (-not (Test-Path $enc421)) { throw "the HX-421 encoder isn't at $enc421 (use -Hx421 <repo>)" }
if (-not (Select-String -Path $enc421 -Pattern '\$Height' -Quiet)) {
  throw "the HX-421 encoder has no -Height: check out its branch fmv-height-option"
}

if (-not (Get-Command gcc -ErrorAction SilentlyContinue)) {
  $mingw = "C:\msys64\mingw64\bin"
  if (Test-Path (Join-Path $mingw "gcc.exe")) { $env:PATH = "$mingw;C:\msys64\usr\bin;$env:PATH" }
}
# mingw gcc needs a space-free TMP (the user's %TEMP% has a space in it). No
# gcc, as in the devkit, means nothing here compiles
if (Get-Command gcc -ErrorAction SilentlyContinue) {
  $tmp = Join-Path $env:SystemDrive "mgtmp"
  New-Item -ItemType Directory -Force $tmp | Out-Null
  $env:TMP = $tmp; $env:TEMP = $tmp; $env:TMPDIR = $tmp
}
if (-not (Get-Command ffmpeg -ErrorAction SilentlyContinue)) {
  $found = @($here, (Join-Path $Hx421 "tools"), "C:\msys64\mingw64\bin") | Where-Object { Test-Path (Join-Path $_ "ffmpeg.exe") } | Select-Object -First 1
  if (-not $found) { throw "ffmpeg not found: put ffmpeg.exe in $here (or on PATH)" }
  $env:PATH = "$found;$env:PATH"
}
. (Join-Path $here "hx-audio-level.ps1")

$audList = @($Audio -split ',' | ForEach-Object { $_.Trim() } | Where-Object { $_ -ne "" })
if ($audList.Count -gt 7) { throw "-Audio: at most 7 more soundtracks" }
$audList = @($audList | ForEach-Object {
  if ($_ -match '^a:\d+$') { $_ }
  elseif (-not (Test-Path $_)) { throw "no such file: $_" }
  else { (Resolve-Path $_).Path }
})

$cut = ""
if ($Start -gt 0) { $cut += [string]::Format([Globalization.CultureInfo]::InvariantCulture, "-ss {0} ", $Start) }
$dur = if ($Seconds -gt 0) { [string]::Format([Globalization.CultureInfo]::InvariantCulture, "-t {0} ", $Seconds) } else { "" }
$base = Join-Path $work "$stem.200"
$pcm0 = "$base.aud0.pcm"; $cutClip = "$base.cut.mkv"; $fmv = "$base.fmv"
$temps = @($pcm0, $cutClip)

# ---- 1) the soundtrack, levelled; then the lossless 240x200 intermediate ----
Write-Host "== source (240x200, 20 fps, 44.1 kHz stereo) =="
$hasAudio = Get-HxPcm $Video "" $cut $dur $pcm0
if ($hasAudio) { Set-HxPcmLevel $pcm0 $Gain $Loudness "audio track 0" }
else { Write-Host "  (no audio track: silent)" }
$aIn = if ($hasAudio) { "-f s16le -ar 44100 -ac 2 -i `"$pcm0`" -map 0:v:0 -map 1:a -c:a pcm_s16le" } else { "-map 0:v:0" }
Invoke-HxCmd "ffmpeg -hide_banner -loglevel error -y $cut-i `"$Video`" $dur$aIn -vf scale=240:200,fps=20 -c:v ffv1 -shortest `"$cutClip`""

# ---- 2) the HX-421 encoder, as it is: tiles, palettes and its audio (ours) ---
Write-Host ""
Write-Host "== encode (HX-421 encoder, 240x200 20 fps) =="
if (Test-Path $fmv) { Remove-Item $fmv }
& $enc421 -Video $cutClip -Fps 20 -Height 200 -Out $base
if (-not (Test-Path $fmv)) { throw "the HX-421 encoder didn't write $fmv" }
$temps += $fmv

# ---- 3) language soundtracks, each cut like the video and levelled ------------
$packArgs = ""
for ($k = 0; $k -lt $audList.Count; $k++) {
  $pcm = "$base.aud$($k + 1).pcm"
  $temps += $pcm
  $null = Get-HxPcm $Video $audList[$k] $cut $dur $pcm
  Set-HxPcmLevel $pcm $Gain $Loudness "audio track $($k + 1)"
  $packArgs += " --audio `"$pcm`""
}
if ($AudioLang -ne "") { $packArgs += " --audiolang $AudioLang" }

# ---- 4) the HX-422 packer: records for the player, self-checked --------------
$packSrc = Join-Path $here "hx422_fmvpack.c"
$packer  = Join-Path $repo "build\hx422_fmvpack.exe"
if (-not (Test-Path $packer) -or ((Test-Path $packSrc) -and (Get-Item $packSrc).LastWriteTime -gt (Get-Item $packer).LastWriteTime)) {
  if (-not (Get-Command gcc -ErrorAction SilentlyContinue)) { throw "hx422_fmvpack.exe needs building and there's no gcc (MSYS2 mingw64)" }
  Write-Host "building hx422_fmvpack ..."
  gcc -std=c11 -Wall -O2 -o $packer $packSrc
  if ($LASTEXITCODE -ne 0) { throw "hx422_fmvpack didn't build" }
}
Write-Host ""
Write-Host "== pack (HX-422, self-checked) =="
Invoke-HxCmd "`"$packer`" `"$fmv`" `"$Out`"$packArgs"

if (-not $KeepTemp) { foreach ($t in $temps) { if (Test-Path $t) { Remove-Item $t } } }
Write-Host ""
Write-Host "done: $Out  (200)"
