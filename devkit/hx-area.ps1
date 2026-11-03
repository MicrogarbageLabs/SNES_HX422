<#
  hx-area.ps1 -- a folder into one .hxa, everything an area needs in one
  load, for a PSRAM window. docs\map-format.md has the format.

    .\devkit\hx-area.ps1 gfx\areas\city -Out out\city.hxa -Files out

  The folder holds area.txt, and folders named in it:

    pack town                          a zone type: its folder's map.txt, as in gfx\maps
    # a zone on that pack: bg1.png, bg2.png, and rooms in a zone.txt. Its music
    # is map, battle, mid-boss, main boss: any can be left off
    zone streets pack=town music=theme.wav,battle.wav,midboss.wav,boss.wav
    zone sewers pack=town music=theme.wav
    # a zone with no pack= has a pack of its own, from a folder like gfx\maps\town
    zone hideout
    # any other file, from -Files: hx_area_file(0) is the first
    file hero.chr
    # exit hooks, numbered from 1: where an exit goes, and the cell it arrives on
    hook inn zone=hideout room=2 at=12,8 face=up fade
    hook world area=world.hxa zone=0 at=40,22

  A zone's zone.txt marks its exits, in cells: exit <x> <y> <width> <height> <hook>

  hx-build makes a .hxa from each folder in gfx\areas.

  Public domain (CC0). No warranty.
#>
param(
    [Parameter(Position = 0, Mandatory = $true)] [string] $Folder,
    [string] $Out,
    # where file lines look
    [string] $Files = "."
)
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$Folder = (Resolve-Path $Folder).Path
$Files = (Resolve-Path $Files).Path
if (-not $Out) { $Out = Join-Path (Get-Location) ((Split-Path -Leaf $Folder) + ".hxa") }
$Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
if (-not ("HxMap" -as [type])) {
    Add-Type -Path (Join-Path $here "hxmap.cs") -ReferencedAssemblies "System.Drawing"
}
$a = New-Object HxArea
try { $a.Build($Folder, $Files, $Out) }
catch {
    $e = $_.Exception
    while ($e.InnerException) { $e = $e.InnerException }
    throw "hx-area: $($e.Message)"
}
foreach ($l in $a.Log) { Write-Host "hx-area: $l" }
