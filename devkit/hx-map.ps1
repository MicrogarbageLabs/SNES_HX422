<#
  hx-map.ps1 -- an area's PNGs into one .hxm: tiles with duplicates and flips
  culled, both layers' maps, the palette, tile attributes and the animation
  block. docs\map-format.md has the rules.

    .\devkit\hx-map.ps1 gfx\maps\town
    .\devkit\hx-map.ps1 gfx\maps\town -Out assets\town.hxm

  The folder holds bg1.png (drawn over the characters), bg2.png (under them)
  and, if it wants them, a map.txt:

    anim water.png fps=6                 # 16x16 frames, left to right
    anim torch.png size=16x32 holds=8,12,6,10   # vblanks each frame shows
    attr 1 solid.png                     # these tiles get bit 1 of their attribute
    shape rock.png                       # these tiles collide on their opaque pixels
    shape tree.png mask=tree_mask.png    # or on another sheet's
    footprint 12 8                       # the oval around a body's feet: this is the default
    footprint 12 12 4                    # taller, and lifted 4 pixels above the feet
    layout shared                          # for a town or dungeon: more tiles, and bg3.png
    cycle 1 2 hold=30                    # colours turning round, for water
    sparkle 3 A8C8F0 every=70 hold=3 fade=6   # a colour glinting
    frame 5 hold=30 fade=45 C84010 F07818 C84010   # palette frames, which loop

  hx-build makes a .hxm from each folder in gfx\maps.

  Public domain (CC0). No warranty.
#>
param(
    [Parameter(Position = 0)] [string] $Folder,
    [string] $Out,
    # bodies.tab instead: the tables for bodies against bodies, the same for any game
    [switch] $Bodies,
    # a character sheet instead of an area: -Chars hero.png -Out hero.chr, and
    # the .pal beside it
    [switch] $Chars
)
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
if ($Bodies) {
    if (-not ("HxMap" -as [type])) { Add-Type -Path (Join-Path $here "hxmap.cs") -ReferencedAssemblies "System.Drawing" }
    if (-not $Out) { $Out = Join-Path (Get-Location) "bodies.tab" }
    [HxBodies]::Build($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out))
    return
}
if (-not $Folder) { throw "hx-map <folder>" }
if (-not (Test-Path $Folder)) { throw "no such file or folder: $Folder" }
$Folder = (Resolve-Path $Folder).Path
if (-not $Out) { $Out = Join-Path (Get-Location) ([IO.Path]::GetFileNameWithoutExtension($Folder) + $(if ($Chars) { ".chr" } else { ".hxm" })) }
$Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)

if (-not ("HxMap" -as [type])) {
    Add-Type -Path (Join-Path $here "hxmap.cs") -ReferencedAssemblies "System.Drawing"
}
if ($Chars) {
    try { Write-Host ("hx-map: " + [HxChars]::Build($Folder, $Out, [IO.Path]::ChangeExtension($Out, ".pal"))) }
    catch {
        $e = $_.Exception
        while ($e.InnerException) { $e = $e.InnerException }
        throw "hx-map: $($e.Message)"
    }
    return
}
$m = New-Object HxMap
try { $m.Build($Folder, $Out) }
catch {
    $e = $_.Exception
    while ($e.InnerException) { $e = $e.InnerException }
    throw "hx-map: $($e.Message)"
}
foreach ($l in $m.Log) { Write-Host "hx-map: $l" }
