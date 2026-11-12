# ============================================================
#  emu/build.ps1 -- builds the HX-422 emulator DLL (build\emu\hx422emu.dll)
#  and, unless -NoBsnes, puts its bsnes-plus chip into the bsnes-plus tree
#  and rebuilds bsnes.exe there, then stages the DLL beside it.
#
#    .\emu\build.ps1                      DLL + bsnes-plus
#    .\emu\build.ps1 -NoBsnes             DLL only
#    .\emu\build.ps1 -Bsnes <dir>         bsnes-plus elsewhere (default ..\bsnes-plus)
#
#  The chip's source of truth is emu\bsnes-plus\ here; the copies in the
#  bsnes-plus tree are overwritten every build (nothing syncs them back).
#
#  Public domain (CC0). No warranty.
# ============================================================
param(
    [switch]$NoBsnes,
    [string]$Bsnes = ""
)
$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent $PSScriptRoot
if (-not $Bsnes) { $Bsnes = Join-Path (Split-Path -Parent $repo) "bsnes-plus" }
$env:PATH = "C:\msys64\mingw64\bin;C:\msys64\usr\bin;" + $env:PATH
$env:TMP = "C:\mgtmp"; $env:TEMP = "C:\mgtmp"
New-Item -ItemType Directory -Force "C:\mgtmp" | Out-Null

$out = Join-Path $repo "build\emu"
New-Item -ItemType Directory -Force $out | Out-Null
$src = @("core.c", "mixer.c", "arm.c", "r3d.c") | ForEach-Object { Join-Path $PSScriptRoot $_ }
$dll = Join-Path $out "hx422emu.dll"
Write-Host "hx422emu.dll ..."
# r3d.c includes the 3D reference model, built as r3d-world.bat's world (GN 2048); its own warnings are the model's
& gcc -O2 -Wall -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable -Wno-unused-result `
    -Wno-format-truncation -Wno-misleading-indentation -DHX422EMU_BUILD -DGN=2048 -shared `
    -static-libgcc -o $dll @src -lm -lwinmm
if ($LASTEXITCODE) { throw "the DLL didn't build" }
Write-Host "  $dll"

# the live clip the 3D demo (snes/r3d_game) plays: a header the 3D core fills (tools/r3d_hxv.c -live)
$live = Join-Path $repo "build\sd\hx422\r3dlive.hxv"
# a colour families clip (header +221 = 1: r3d.c renders with -fam and packs their bytes); an older one is made again
$liveok = (Test-Path $live) -and ([System.IO.File]::ReadAllBytes($live)[44 + 221] -eq 1)
if (-not $liveok) {
    Write-Host "r3dlive.hxv ..."
    Push-Location $repo
    try {
        & gcc -O2 -w -o build/r3d_ref.exe fpga/hx422_3d/ref/r3d_ref.c -lm
        & gcc -std=c11 -O2 -o build/r3d_hxv.exe tools/r3d_hxv.c
        $fly = "build\emu\fly2"
        New-Item -ItemType Directory -Force $fly | Out-Null
        & .\build\r3d_ref.exe -fam -fixedlight -skydith -sun fly build/emu/fly2 2 | Out-Null
        & .\build\r3d_hxv.exe -live build/emu/fly2 2 build/sd/hx422/r3dlive.hxv
        if ($LASTEXITCODE) { throw "r3dlive.hxv didn't build" }
    } finally { Pop-Location }
}

# the scene test ROMs render on the core one frame of the model's (r3d_ref -tridump; the airship over
# the coast, its shadow, clouds): C5 (snes/c5_scene, step 3a) its set-up triangles, r3dscene.tri; C6
# (snes/c6_setup, step 3b) its camera-space triangles with their corners numbered, r3dvert.vt2 (R3V2,
# from -vtxlean's .vtx: the calls that touch the screen); and the model's picture of it
$scene = Join-Path $repo "build\sd\hx422\r3dscene.tri"
$vert  = Join-Path $repo "build\sd\hx422\r3dvert.vt2"
if (-not (Test-Path $scene) -or -not (Test-Path $vert)) {
    Write-Host "r3dscene.tri, r3dvert.vt2 ..."
    Push-Location $repo
    try {
        & gcc -O2 -w -o build/r3d_ref.exe fpga/hx422_3d/ref/r3d_ref.c -lm
        & gcc -O2 -w -o build/r3d_geocheck.exe fpga/hx422_3d/ref/r3d_geocheck.c
        $d = "build\emu\scene"
        New-Item -ItemType Directory -Force $d | Out-Null
        & .\build\r3d_ref.exe -tridump -vtxlean -nosky -sun -time 700 -sprites -clouds fly build/emu/scene 40 | Out-Null
        if ($LASTEXITCODE) { throw "r3dscene.tri didn't build" }
        Copy-Item "$d\f010.tri" $scene -Force
        & .\build\r3d_geocheck.exe -v2 "$d\f010.vtx" $vert | Out-Null
        if ($LASTEXITCODE) { throw "r3dvert.vt2 didn't build" }
        Copy-Item "$d\f010.png" (Join-Path $repo "build\sd\hx422\r3dscene.png") -Force
        Copy-Item "$d\f010.png" (Join-Path $repo "build\sd\hx422\r3dvert.png") -Force
    } finally { Pop-Location }
}
# C7 (snes/c7_look, the demo's step 1): six still scenes of the current look, r3dlook0-5.vf2 (R3F2) and their pictures
if (-not (Test-Path (Join-Path $repo "build\sd\hx422\r3dlook0.vf2"))) {
    Write-Host "r3dlook0-5.vf2 ..."
    & (Join-Path $repo "tools\r3d-look.ps1")
}
if ($NoBsnes) { return }

$tree = Join-Path $Bsnes "bsnes"
$chip = Join-Path $tree "snes\chip\hx422"
New-Item -ItemType Directory -Force $chip | Out-Null
Copy-Item (Join-Path $PSScriptRoot "bsnes-plus\hx422.cpp") (Join-Path $chip "hx422.cpp") -Force
Copy-Item (Join-Path $PSScriptRoot "bsnes-plus\hx422.hpp") (Join-Path $chip "hx422.hpp") -Force
Copy-Item (Join-Path $PSScriptRoot "hx422emu.h") (Join-Path $chip "hx422emu.h") -Force
# bsnes-plus's object rules list their dependencies by hand: force the ones that include the chip
foreach ($o in @("snes-hx422.o", "snes-cartridge.o", "snes-system.o")) {
    Get-ChildItem -Path (Join-Path $tree "obj") -Recurse -Filter $o -ErrorAction SilentlyContinue | Remove-Item -Force
}
Write-Host "bsnes-plus ..."
Push-Location $tree
try {
    & mingw32-make -j8 2>&1 | Select-String -Pattern "error|Error|warning: unused" -NotMatch | Select-Object -Last 5
    if ($LASTEXITCODE) { throw "bsnes-plus didn't build" }
} finally { Pop-Location }
$exeDir = Join-Path $tree "out"
$running = Get-Process -Name bsnes -ErrorAction SilentlyContinue
if ($running) { Write-Host "bsnes is running: close it, then copy $dll to $exeDir"; return }
Copy-Item $dll $exeDir -Force
Write-Host "  staged hx422emu.dll in $exeDir"
