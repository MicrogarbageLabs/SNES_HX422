<#
  shell.ps1 -- the devkit's command line. "HX422 Shell.bat" opens it.

  Puts the compiler, the assembler and the graphics and sound tools on the
  PATH of this window only (nothing on the machine changes), and adds:

    hx-new <name>      start a game in projects\<name>
    hx-build [name]    build it (no name: the project in this folder)
    hx-encode <video>  a video into an .hxv (needs ffmpeg)
    hx-loudness <dir>  bring a game's WAVs to one loudness (needs ffmpeg)
    hx-loop <wav>      set or show a song's loop
    hx-map <folder>    an area's PNGs into a .hxm
    hx-help            this list

  The tools it finds are named when it opens. Any option build.ps1 and
  new-project.ps1 take works here too: hx-new mygame -From minimal.

  Public domain (CC0). No warranty.
#>
$kit = Split-Path -Parent $MyInvocation.MyCommand.Path
$env:HX422_DEVKIT = $kit
try { $Host.UI.RawUI.WindowTitle = "HX-422 devkit" } catch { }

# wla and the other tools take paths in the Windows code page. A TEMP under a
# user name outside it can't be reached ("CREATE_TMP_FILE"), so use a plain
# one in this window. Builds work from a folder like that, but video doesn't
$ansi = [Text.Encoding]::Default
if ($ansi.GetString($ansi.GetBytes($kit)) -cne $kit) {
    Write-Warning "this folder's name has letters Windows' language setting doesn't cover, and hx-encode can't work from here: move the kit, to C:\HX422 say"
}
if ($ansi.GetString($ansi.GetBytes($env:TEMP)) -cne $env:TEMP) {
    $t = Join-Path $env:PUBLIC "HX422-temp"
    New-Item -ItemType Directory -Force $t | Out-Null
    $env:TEMP = $t; $env:TMP = $t
}

$pv = Join-Path $kit "tools\pvsneslib"
$dirs = @($kit,
          (Join-Path $kit "tools\816-tcc"),
          (Join-Path $kit "tools\816-tcc\tools\816-opt"),
          (Join-Path $pv "devkitsnes\bin"),
          (Join-Path $pv "devkitsnes\tools"),
          (Join-Path $kit "tools\ffmpeg")) | Where-Object { Test-Path $_ }
$env:PATH = ($dirs -join ";") + ";" + $env:PATH
if (Test-Path (Join-Path $pv "devkitsnes\bin\wla-65816.exe")) { $env:PVSNESLIB_HOME = $pv }

function global:hx-new {
    try { & (Join-Path $env:HX422_DEVKIT "new-project.ps1") @args }
    catch { Write-Host "hx-new: $($_.Exception.Message)" -ForegroundColor Red }
}

function global:hx-build {
    # the first argument is the project unless it's an option: then, or with
    # none, the project is the folder this window is in
    $a = @($args)
    if ($a.Count -eq 0 -or "$($a[0])".StartsWith("-")) { $a = @((Get-Location).Path) + $a }
    try { & (Join-Path $env:HX422_DEVKIT "build.ps1") @a }
    catch { Write-Host "hx-build: $($_.Exception.Message)" -ForegroundColor Red }
}

# the FMV scripts: in the kit, or the repo's when run from a checkout
function global:Find-HxTool([string] $n) {
    @((Join-Path $env:HX422_DEVKIT "tools\fmv\tools\$n"), (Join-Path (Split-Path -Parent $env:HX422_DEVKIT) "tools\$n")) |
        Where-Object { Test-Path $_ } | Select-Object -First 1
}

function global:Test-HxFfmpeg([string[]] $Tools = @("ffmpeg")) {
    $d = Join-Path $env:HX422_DEVKIT "tools\ffmpeg"
    foreach ($t in $Tools) {
        if (Get-Command $t -ErrorAction SilentlyContinue) { continue }
        if (Test-Path (Join-Path $d "$t.exe")) { $env:PATH = "$d;$env:PATH"; continue }
        Write-Host "this needs $t.exe: put it in tools\ffmpeg (README.md, `"Video`")" -ForegroundColor Red
        return $false
    }
    return $true
}

function global:hx-encode {
    # next to where you are unless -Out says, and the better mode unless -Mode says
    if (-not (Test-HxFfmpeg)) { return }
    $a = @($args)
    if ($a.Count -eq 0) { Write-Host "hx-encode <video> [-Mode 192hq|200] [-Out name.hxv] [-Seconds n] [-Start n] [-Subs a.srt]"; return }
    $named = @{}        # a hashtable: an option added to the array would arrive as a plain word
    if ($a -notcontains "-Mode") { $named.Mode = "192hq" }
    if ($a -notcontains "-Out") { $named.Out = Join-Path (Get-Location) ([IO.Path]::GetFileNameWithoutExtension("$($a[0])") + ".hxv") }
    try { & (Find-HxTool "encode-hxv.ps1") @args @named }
    catch { Write-Host "hx-encode: $($_.Exception.Message)" -ForegroundColor Red }
}

function global:hx-loudness {
    # the results go in loud\ where you are unless -Out says: the inputs stay as they are
    if (-not (Test-HxFfmpeg "ffmpeg", "ffprobe")) { return }
    $named = @{}
    if (@($args) -notcontains "-Out") { $named.Out = Join-Path (Get-Location) "loud" }
    try { & (Find-HxTool "audio-loudness.ps1") @args @named }
    catch { Write-Host "hx-loudness: $($_.Exception.Message)" -ForegroundColor Red }
}

function global:hx-loop {
    try { & (Find-HxTool "wav-loop.ps1") @args }
    catch { Write-Host "hx-loop: $($_.Exception.Message)" -ForegroundColor Red }
}

function global:hx-map {
    try { & (Join-Path $env:HX422_DEVKIT "hx-map.ps1") @args }
    catch { Write-Host "$($_.Exception.Message)" -ForegroundColor Red }
}

function global:hx-help {
    Write-Host ""
    Write-Host "  hx-new <name>      start a game in projects\<name>" -ForegroundColor Cyan
    Write-Host "  hx-build [name]    build it (no name: the project in this folder)" -ForegroundColor Cyan
    Write-Host "  hx-encode <video>  a video into an .hxv (needs ffmpeg)" -ForegroundColor Cyan
    Write-Host "  hx-loudness <dir>  bring a game's WAVs to one loudness (needs ffmpeg)" -ForegroundColor Cyan
    Write-Host "  hx-loop <wav>      set or show a song's loop" -ForegroundColor Cyan
    Write-Host "  hx-map <folder>    an area's PNGs into a .hxm" -ForegroundColor Cyan
    Write-Host "  hx-help            this list" -ForegroundColor Cyan
    Write-Host ""
    Write-Host "  The result is in out\sd: copy what's in it to the SD card's root."
    Write-Host "  On the path: 816-tcc, 816-opt, wla-65816, wlalink, gfx4snes, snesbrr, ..."
    Write-Host "  The manual is README.md, the API docs\api.md, every call docs\reference.md."
    Write-Host ""
}

Set-Location $kit
Write-Host ""
Write-Host "  HX-422 devkit" -ForegroundColor White
$ver = Join-Path $kit "version.txt"
if (Test-Path $ver) { Write-Host ("  " + (Get-Content $ver -TotalCount 1)) }
if (-not $env:PVSNESLIB_HOME -or -not (Test-Path (Join-Path $env:PVSNESLIB_HOME "devkitsnes\bin\wla-65816.exe"))) {
    Write-Warning "no toolchain in tools\pvsneslib (tools\README.md): hx-build needs -Pvsneslib <path>"
}
if (-not (Test-Path (Join-Path $kit "tools\816-tcc\816-tcc.exe"))) {
    Write-Host "  (no tools\816-tcc: the build looks for the fork next to the repo)"
}
hx-help
