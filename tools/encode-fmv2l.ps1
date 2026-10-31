<#
  encode-fmv2l.ps1 -- TWO-LAYER FMV test pipeline: a video in, an .fmv3 and a
  watchable preview out.

    .\tools\encode-fmv2l.ps1 movie.mp4                        # whole video
    .\tools\encode-fmv2l.ps1 movie.mp4 -Seconds 20 -Start 60  # 20 s from 1:00
    .\tools\encode-fmv2l.ps1 movie.mp4 -Seconds 20 -Compare   # + A/B vs today's 4bpp
    .\tools\encode-fmv2l.ps1 movie.mp4 -Dither 0 -Gray 2,4,6  # encoder knobs
    .\tools\encode-fmv2l.ps1 movie.mp4 -Play                  # open the preview after
    .\tools\encode-fmv2l.ps1 movie.mp4 -Height 192            # 240x192, the 2-layer cart size
    .\tools\encode-fmv2l.ps1 movie.mp4 -Height 192 -Subs movie.srt              # + subtitles
    .\tools\encode-fmv2l.ps1 movie.mp4 -Height 192 -Subs jp.srt -SubStyle "Fontsize=18"
    .\tools\encode-fmv2l.ps1 movie.mp4 -Gain 0                # soundtrack as is (default: -16 LUFS, peak <= -1 dBTP)
    .\tools\encode-fmv2l.ps1 movie.mp4 -Height 192 -Subs en.srt,ja.srt -SubLang eng,jpn   # subtitle tracks
    .\tools\encode-fmv2l.ps1 movie.mp4 -Height 192 -Audio a:1,dub_fr.wav -AudioLang eng,jpn,fra
                                    # language soundtracks: the input's own audio is track 0;
                                    # a:N is the input's audio stream N, anything else a file

  240x200 (or 240x192 with -Height 192), 20 fps, 44.1 kHz stereo. Layout (tools/hx422_fmv2l_encode.c):
  BG1 4bpp with 7 palettes (CGRAM pal 1-7) + BG3 2bpp with ONE gray palette
  (CGRAM 0-3) for every tile, added by color math.

  Steps:
    1) ffmpeg -> 240xH RGB24 source + s16le PCM (temp files)
    2) hx422_fmv2l_encode -> <name>.fmv3
    3) hx422_fmv2l_play decodes it through a PPU model (checks the file and
       prints PSNR against the source) -> <name>.preview.mp4, 4x nearest, with
       the soundtrack taken back out of the .fmv3
    -Compare also encodes the production layout (1 layer, 8 palettes, dither
    18) and writes <name>.compare.mp4: source | 1 layer | 2 layers, 3x.

  Subtitles (-Height 192 only; the file always carries the slot, blank without
  -Subs), into the 168x24 band at x 36, y 160, timed to the same -Start:
  - an .srt is drawn by hx422_subrender with a 12-dot bitmap font (Shinonome,
    Latin and Japanese): white, a black outline, yellow inside <i>/<b>/<font>,
    up to two centred lines (about 33 Latin or 13 Japanese characters each);
    a cue longer than that is cut, and counted;
  - an .ass (karaoke \k wipes work), an .srt with -SubStyle, or any .srt with
    -SubLibass goes through ffmpeg's libass on a transparent 240x192 canvas,
    cropped to the band. An .srt gets a default style there that wraps inside
    the band, two lines of ~10 px text (Fontsize 16 at the SRT play size
    384x288), which reads poorly; -SubStyle adds force_style overrides.
  Several files (comma-separated, up to 8) make several tracks, one per
  language, sharing one palette; the cart plays one of them, chosen at play
  time (hx_fmv2_play). Track 0 is the default.

  The subtitle box (default; -NoBox leaves it out): each subtitle carries a
  box round its text that the player can darken to half behind it (SELECT
  in hx_fmv2_play, hx_fmv_set_box under a game). On the box's lines the
  gray layer can't be added, so those rows are fitted without it: about
  0.4 dB on a clip with text most of the time. -BoxMargin x,y (default 4,2)
  is the space round the text, in pixels.

  Language soundtracks (-Audio, up to 7 more): full mixes, each cut like the
  video and brought to -Loudness on its own. They must cover the clip; a
  short one is padded with silence. The preview plays track 0.

  Output goes to build\fmvenc\ unless -Out names the .fmv3. At -Height 192
  hx422_fmv2l_pack also writes <name>.hxv, the cart file laid out for
  docs/fmv-2layer.md, which snes/ex_fmv2 plays.

  Needs ffmpeg (PATH, tools\, or MSYS2 mingw64) and MSYS2 mingw64 gcc; the two
  tools are built when missing or out of date.

  Public domain (CC0). No warranty.
#>
param(
  [Parameter(Position = 0, Mandatory = $true)][string]$Video,
  [string]$Out = "",
  [double]$Seconds = 0,
  [double]$Start = 0,
  [ValidateSet(192, 200)][int]$Height = 200,   # picture height: 192 is the 2-layer cart layout (docs/fmv-2layer.md)
  [int]$Dither = -1,          # -1: the encoder's default (4 for 2 layers, 18 for 1)
  [string]$Gray = "",         # e.g. 1,2,3 (5-bit gray levels; encoder default 1,2,3)
  [string]$Subs = "",         # .srt or .ass, comma-separated for several tracks (needs -Height 192)
  [string]$SubLang = "",      # their language tags, e.g. eng,jpn (up to 4 characters each)
  [string]$SubStyle = "",     # extra libass force_style, e.g. Fontsize=18
  [switch]$NoBox,             # no subtitle box (the gray layer kept on the text's rows)
  [switch]$SubLibass,         # .srt through libass, as before the bitmap font
  [string]$BoxMargin = "",    # the box round the text: x,y pixels (encoder default 4,2)
  [string]$Audio = "",        # more soundtracks, comma-separated: a:N (the input's stream N) or a file
  [string]$AudioLang = "",    # tags for every soundtrack, the input's own first: eng,jpn,...
  [string]$Gain = "auto",     # soundtrack: "auto" = to -Loudness, a number = dB, "0" = as is
  [double]$Loudness = -16,    # LUFS for "auto": the game music's reference (audio-loudness.ps1)
  [switch]$Compare,
  [switch]$Play,
  [switch]$KeepTemp
)
$ErrorActionPreference = "Stop"

$here = Split-Path -Parent $MyInvocation.MyCommand.Path        # tools\
$repo = Split-Path -Parent $here
if (-not (Test-Path $Video)) { throw "no such file: $Video" }
$Video = (Resolve-Path $Video).Path
$subList = @($Subs -split ',' | ForEach-Object { $_.Trim() } | Where-Object { $_ -ne "" })
if ($subList.Count -gt 8) { throw "-Subs: at most 8 tracks" }
if ($subList.Count -and $Height -ne 192) { throw "-Subs needs -Height 192 (the cart layout)" }
$subList = @($subList | ForEach-Object {
  if (-not (Test-Path $_)) { throw "no such file: $_" }
  (Resolve-Path $_).Path
})
$audList = @($Audio -split ',' | ForEach-Object { $_.Trim() } | Where-Object { $_ -ne "" })
if ($audList.Count -gt 7) { throw "-Audio: at most 7 more soundtracks" }
if ($audList.Count -and $Height -ne 192) { throw "-Audio needs -Height 192 (the cart layout)" }
$audList = @($audList | ForEach-Object {
  if ($_ -match '^a:\d+$') { $_ }
  elseif (-not (Test-Path $_)) { throw "no such file: $_" }
  else { (Resolve-Path $_).Path }
})

$work = Join-Path $repo "build\fmvenc"
New-Item -ItemType Directory -Force $work | Out-Null
if ($Out -eq "") { $Out = Join-Path $work ([IO.Path]::GetFileNameWithoutExtension($Video) + ".fmv3") }
$Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
New-Item -ItemType Directory -Force (Split-Path -Parent $Out) | Out-Null
$stem = [IO.Path]::Combine((Split-Path -Parent $Out), [IO.Path]::GetFileNameWithoutExtension($Out))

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
  $found = @($here, "C:\msys64\mingw64\bin") | Where-Object { Test-Path (Join-Path $_ "ffmpeg.exe") } | Select-Object -First 1
  if (-not $found) { throw "ffmpeg not found: put ffmpeg.exe in $here (or on PATH)" }
  $env:PATH = "$found;$env:PATH"
}

function Build-Tool($name, [string[]]$flags = @()) {
  $src = Join-Path $here "$name.c"
  $exe = Join-Path $repo "build\$name.exe"
  if (-not (Test-Path $exe) -or ((Test-Path $src) -and (Get-Item $src).LastWriteTime -gt (Get-Item $exe).LastWriteTime)) {
    if (-not (Get-Command gcc -ErrorAction SilentlyContinue)) { throw "$name.exe needs building and there's no gcc (MSYS2 mingw64)" }
    Write-Host "building $name ..."
    gcc -std=c11 -Wall -O2 @flags -o $exe $src -lm
    if ($LASTEXITCODE -ne 0) { throw "$name didn't build" }
  }
  return $exe
}
$enc  = Build-Tool "hx422_fmv2l_encode" @("-fopenmp", "-static")
$player = Build-Tool "hx422_fmv2l_play"
$packer = Build-Tool "hx422_fmv2l_pack"
$subr = Build-Tool "hx422_subrender"

# cmd.exe carries the binary pipes (PowerShell's pipeline corrupts them); full
# path, so a PATH without cmd can't pop the "select an app" dialog.
$comspec = if ($env:ComSpec) { $env:ComSpec } else { Join-Path $env:SystemRoot "system32\cmd.exe" }
function Run([string]$line) {
  # judge by exit code only: under "Stop", any stderr text (the encoder's
  # progress) becomes a terminating error once the output is redirected
  $ErrorActionPreference = "Continue"
  & $comspec /c $line
  if ($LASTEXITCODE -ne 0) { throw "failed ($LASTEXITCODE): $line" }
}
function TryRun([string]$line) {        # same, but a failure is the caller's to handle
  $ErrorActionPreference = "Continue"
  & $comspec /c $line
  return $LASTEXITCODE
}

$cut = ""
if ($Start -gt 0)   { $cut += "-ss $Start " }
$dur = if ($Seconds -gt 0) { "-t $Seconds " } else { "" }
$srcRgb = "$stem.src.rgb"; $srcPcm = "$stem.src.pcm"
$temps = @($srcRgb, $srcPcm)

# ---- 1) source frames + audio ------------------------------------------------
Write-Host "== source (240x$Height, 20 fps, 44.1 kHz stereo) =="
Run "ffmpeg -hide_banner -loglevel error -y $cut-i `"$Video`" $dur-vf scale=240:${Height},fps=20 -f rawvideo -pix_fmt rgb24 `"$srcRgb`""
. (Join-Path $here "hx-audio-level.ps1")
$audio = if (Get-HxPcm $Video "" $cut $dur $srcPcm) { "`"$srcPcm`"" } else { Write-Host "  (no audio track: silent)"; "none" }

# The soundtrack's level: films mix quiet scenes far down (Big Buck Bunny's
# 1:00-1:30 peaks at -11.6 dBFS once 5.1 is folded to stereo), and the cart
# plays it as it comes. "auto" brings the clip to -Loudness LUFS, the same
# reference tools\audio-loudness.ps1 gives the game's music, so a cutscene
# sits at the game's level; never past -1 dBTP. One gain for the whole
# clip: its dynamics are kept and nothing clips.
if ($audio -ne "none") { Set-HxPcmLevel $srcPcm $Gain $Loudness "audio track 0" }

# ---- 1a) language soundtracks: each cut like the video, each to -Loudness ------
$audArgs = ""
for ($k = 0; $k -lt $audList.Count; $k++) {
  $src = $audList[$k]
  $pcm = "$stem.aud$($k + 1).pcm"
  $temps += $pcm
  $null = Get-HxPcm $Video $src $cut $dur $pcm
  Set-HxPcmLevel $pcm $Gain $Loudness "audio track $($k + 1)"
  $audArgs += " --audio `"$pcm`""
}
if ($AudioLang -ne "") { $audArgs += " --audiolang $AudioLang" }
$frames = [int]((Get-Item $srcRgb).Length / (240 * $Height * 3))
if ($frames -eq 0) { throw "ffmpeg produced no frames" }
Write-Host "  $frames frames"

# ---- 1b) subtitles -> 168x24 RGBA band ----------------------------------------
$knobs = ""
for ($k = 0; $k -lt $subList.Count; $k++) {
  $s = $subList[$k]
  # libass reads the file by name inside a filter string, where drive colons and
  # quotes need escaping: copy it beside the output and run ffmpeg from there
  $outDir = Split-Path -Parent $Out
  $ext = [IO.Path]::GetExtension($s).ToLower()
  $subCopy = Join-Path $outDir "fmv2l_subs$k$ext"
  $subRgba = "$stem.sub$k.rgba"
  $temps += @($subRgba)
  if ($ext -eq ".srt" -and $SubStyle -eq "" -and -not $SubLibass) {
    # the bitmap font (hx422_subrender.c): readable at this size, where
    # libass's scaled outline fonts weren't
    Write-Host ""
    Write-Host "== subtitles, track $k ($([IO.Path]::GetFileName($s))): bitmap font =="
    $font = Join-Path $repo "third_party\shinonome\shnm12u.bdf"
    Run "`"$subr`" `"$s`" `"$subRgba`" --frames $frames --start $Start --font `"$font`""
    $knobs += " --subs `"$subRgba`""
    continue
  }
  Copy-Item $s $subCopy -Force
  $temps += @($subCopy)
  $style = if ($ext -eq ".srt") { "MarginV=12,MarginL=58,MarginR=58,Outline=1,Shadow=0" } else { "" }
  if ($SubStyle -ne "") { $style = if ($style -ne "") { "$style,$SubStyle" } else { $SubStyle } }
  $fs = if ($style -ne "") { ":force_style='$style'" } else { "" }
  $vf = "color=c=black@0:s=240x192:r=20,format=rgba,setpts=PTS+$Start/TB," +
        "subtitles=fmv2l_subs$k${ext}:alpha=1$fs,crop=168:24:36:160"
  Write-Host ""
  Write-Host "== subtitles, track $k ($([IO.Path]::GetFileName($s))) =="
  Run "cd /d `"$outDir`" && ffmpeg -hide_banner -loglevel error -y -f lavfi -i `"$vf`" -frames:v $frames -f rawvideo -pix_fmt rgba `"$subRgba`""
  $knobs += " --subs `"$subRgba`""
}
$packArgs = $audArgs
if ($SubLang -ne "") { $packArgs += " --sublang $SubLang" }

# ---- 2) encode ---------------------------------------------------------------
if ($Dither -ge 0) { $knobs += " --dither $Dither" }
if ($Gray -ne "")  { $knobs += " --gray $Gray" }
if ($NoBox) { $knobs += " --no-box" }
if ($BoxMargin -ne "") { $knobs += " --box-margin $BoxMargin" }
Write-Host ""
Write-Host "== encode, 2 layers =="
Run "`"$enc`" `"$srcRgb`" `"$Out`" $audio --layers 2 --height $Height --total $frames$knobs"
if ($Height -eq 192) {
  Write-Host ""
  Write-Host "== pack (cart layout) =="
  Run "`"$packer`" `"$Out`" `"$stem.hxv`"$packArgs"
}

# ---- 3) decode through the PPU model -> preview -------------------------------
function Decode($fmv3, $rgbOut, $pcmOut) {
  Run "`"$player`" `"$fmv3`" --src `"$srcRgb`" --rgb `"$rgbOut`" --pcm `"$pcmOut`""
}
$dec2 = "$stem.dec2.rgb"; $decPcm = "$stem.dec.pcm"; $temps += @($dec2, $decPcm)
Write-Host ""
Write-Host "== decode (PPU model) =="
Decode $Out $dec2 $decPcm

$raw = "-f rawvideo -pix_fmt rgb24 -s 240x$Height -r 20"
$pcmIn = "-f s16le -ar 44100 -ac 2"
$x264 = "-c:v libx264 -crf 12 -preset medium -pix_fmt yuv420p -c:a aac -b:a 192k -shortest"
$preview = "$stem.preview.mp4"
Run "ffmpeg -hide_banner -loglevel error -y $raw -i `"$dec2`" $pcmIn -i `"$decPcm`" -vf scale=960:$($Height * 4):flags=neighbor $x264 `"$preview`""
Write-Host "preview: $preview"

if ($Compare) {
  $out1 = "$stem.1layer.fmv3"; $dec1 = "$stem.dec1.rgb"; $pcm1 = "$stem.dec1.pcm"; $temps += @($dec1, $pcm1)
  Write-Host ""
  Write-Host "== encode, 1 layer (production layout) =="
  Run "`"$enc`" `"$srcRgb`" `"$out1`" $audio --layers 1 --height $Height --total $frames"
  Decode $out1 $dec1 $pcm1
  $cmp = "$stem.compare.mp4"
  $fc = "[0][1][2]hstack=inputs=3,scale=2160:$($Height * 3):flags=neighbor," +
        "drawtext=text='source':x=10:y=10:fontcolor=white:box=1:boxcolor=black@0.6," +
        "drawtext=text='1 layer x8 pal':x=730:y=10:fontcolor=white:box=1:boxcolor=black@0.6," +
        "drawtext=text='2 layers 7 pal + gray':x=1450:y=10:fontcolor=white:box=1:boxcolor=black@0.6[v]"
  $rc = TryRun "ffmpeg -hide_banner -loglevel error -y $raw -i `"$srcRgb`" $raw -i `"$dec1`" $raw -i `"$dec2`" $pcmIn -i `"$decPcm`" -filter_complex `"$fc`" -map [v] -map 3:a $x264 `"$cmp`""
  if ($rc -ne 0) {            # an ffmpeg built without drawtext/fontconfig: no labels
    $fc = "[0][1][2]hstack=inputs=3,scale=2160:$($Height * 3):flags=neighbor[v]"
    Run "ffmpeg -hide_banner -loglevel error -y $raw -i `"$srcRgb`" $raw -i `"$dec1`" $raw -i `"$dec2`" $pcmIn -i `"$decPcm`" -filter_complex `"$fc`" -map [v] -map 3:a $x264 `"$cmp`""
    Write-Host "  (left to right: source | 1 layer | 2 layers)"
  }
  Write-Host "compare: $cmp"
}

if (-not $KeepTemp) { foreach ($t in $temps) { if (Test-Path $t) { Remove-Item $t } } }

Write-Host ""
Write-Host "done: $Out"
if ($Play) { Invoke-Item $(if ($Compare) { "$stem.compare.mp4" } else { $preview }) }
