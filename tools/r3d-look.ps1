<#
  r3d-look.ps1 -- the still scenes of the current look for the cart (snes/c7_look, docs/3d-core.md "The demo
  on the cart", step 1): six frames of the model's world as the core takes them.

    .\tools\r3d-look.ps1          # -> build\sd\hx422\r3dlook0.vf2 ... r3dlook5.vf2, and each one's picture, .png

  Each: r3d_ref (the 2,048 world, the look as the emulator has it, no sky bodies, no flow patterns, the trees and
  clouds as triangles) writes one frame with -tridump -vtxlean; r3d_backcheck -v checks it against the model's own
  record (the setup's triangles, the picture byte for byte); r3d_geocheck -v2 numbers its corners (R3F2).
  A scene must fit the bus above the player's ring: 243,712 B.

  Needs gcc (MSYS2 mingw64) on the path.
#>
$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$look = Join-Path $repo "tools\r3d_look"
$sd   = Join-Path $repo "build\sd\hx422"
$work = Join-Path $repo "build\r3d_look"
New-Item -ItemType Directory -Force $sd, $work | Out-Null
Push-Location $repo
try {
    & gcc -O2 -w -DGN=2048 -o build/r3d_look_ref.exe fpga/hx422_3d/ref/r3d_ref.c -lm
    if ($LASTEXITCODE) { throw "r3d_ref didn't build" }
    & gcc -O2 -w -o build/r3d_backcheck.exe fpga/hx422_3d/ref/r3d_backcheck.c
    & gcc -O2 -w -o build/r3d_geocheck.exe fpga/hx422_3d/ref/r3d_geocheck.c
    if ($LASTEXITCODE) { throw "the checks didn't build" }
    $base = "-clouds -volcano -worldc 2048 -curvc -flatmap 60 -sunk 0.25 -skyk 0.03125 -fam -fixedlight -skydith -skyhorizon -skycurve -splitmtn -nodusk -graymtn -tall -grassbake -mbsoft 4 -mbfam -despeckle 8 -sun -flatground -tin -tinlowmerge -fallvol -lavadither -lavafringe -tinfar 512 -nosky -skytab -noflowpat -tridump -vtxlean".Split(" ")
    # the scenes: what they are, the camera (FLY_CAM x,z,alt,yaw,pitch or FLY_WALK x,z,yaw,alt,pitch,step), the hour, more options
    $scenes = @(
        @{ what = "the lake and the volcano by day";  cam = "150,-20,60,200,90"; time = 100; more = @() },
        @{ what = "the volcano at midnight";          cam = "176,4,12,144,50";   time = 512; more = @() },
        @{ what = "the canyon: the tunnel, the bridge"; walk = "189.5,-110,0,6,20,0.5"; time = 0; more = @("-matedit", (Join-Path $look "canyon_edits.txt")) },
        @{ what = "the river's fall over the cliff";  walk = "195,-60,0,8,30,0.3"; time = 0; more = @("-cliff", "0 m14 165 -40 185 -36 205 -38 225 -32", "-cliffraise", "40", "60", "-matedit", (Join-Path $look "fall_edits.txt")) },
        @{ what = "the volcano from above, afternoon"; cam = "160,30,50,300,80";  time = 200; more = @() },
        @{ what = "the plain and the lake";           cam = "190,-80,40,0,70";   time = 0;   more = @() }
    )
    for ($i = 0; $i -lt $scenes.Count; $i++) {
        $s = $scenes[$i]
        $d = Join-Path $work "s$i"
        New-Item -ItemType Directory -Force $d | Out-Null
        $env:FLY_DAYS = "0"; $env:FLY_CAM = $null; $env:FLY_WALK = $null; $env:FLY_HERO = $null
        if ($s.cam) { $env:FLY_CAM = $s.cam } else { $env:FLY_WALK = $s.walk; $env:FLY_HERO = "18" }
        $a = $base + @("-time", "$($s.time)") + $s.more + @("fly", $d, "1")
        $ErrorActionPreference = "Continue"              # (the model reports on stderr; judge by its exit code)
        & .\build\r3d_look_ref.exe @a 2>$null | Out-Null
        $ErrorActionPreference = "Stop"
        if ($LASTEXITCODE) { throw "scene $i didn't render" }
        & .\build\r3d_backcheck.exe $d 1 -v | Select-Object -Last 1 | Out-Host
        if ($LASTEXITCODE) { throw "scene ${i}: the specification's picture isn't the model's" }
        $out = Join-Path $sd "r3dlook$i.vf2"
        & .\build\r3d_geocheck.exe -v2 "$d\f000.vtx" $out | Out-Null
        if ($LASTEXITCODE) { throw "scene ${i}: no R3F2" }
        $n = (Get-Item $out).Length
        if ($n -gt 243712) { throw "scene $i is $n B: past the bus above the ring (243,712)" }
        Copy-Item "$d\f000.png" (Join-Path $sd "r3dlook$i.png") -Force
        Write-Host ("r3dlook{0}.vf2: {1,7} B  {2}" -f $i, $n, $s.what)
    }
} finally {
    $env:FLY_DAYS = $null; $env:FLY_CAM = $null; $env:FLY_WALK = $null; $env:FLY_HERO = $null
    Pop-Location
}
