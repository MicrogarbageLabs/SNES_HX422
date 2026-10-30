<#
  shell.ps1 -- the devkit's command line. "HX422 Shell.bat" opens it.

  Puts the compiler, the assembler and the graphics and sound tools on the
  PATH of this window only (nothing on the machine changes), and adds:

    hx-new <name>      start a game in projects\<name>
    hx-build [name]    build it (no name: the project in this folder)
    hx-help            this list

  The tools it finds are named when it opens. Any option build.ps1 and
  new-project.ps1 take works here too: hx-new mygame -From minimal.

  Public domain (CC0). No warranty.
#>
$kit = Split-Path -Parent $MyInvocation.MyCommand.Path
$env:HX422_DEVKIT = $kit
try { $Host.UI.RawUI.WindowTitle = "HX-422 devkit" } catch { }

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

function global:hx-help {
    Write-Host ""
    Write-Host "  hx-new <name>      start a game in projects\<name>" -ForegroundColor Cyan
    Write-Host "  hx-build [name]    build it (no name: the project in this folder)" -ForegroundColor Cyan
    Write-Host "  hx-help            this list" -ForegroundColor Cyan
    Write-Host ""
    Write-Host "  The result is in out\sd: copy what's in it to the SD card's root."
    Write-Host "  On the path: 816-tcc, 816-opt, wla-65816, wlalink, gfx4snes, snesbrr, ..."
    Write-Host "  The manual is README.md, the API docs\api.md."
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
