<#
  hx-area.ps1 -- a folder into one .hxa, everything an area needs in one
  load, for a PSRAM window. docs\map-format.md has the format.

    .\devkit\hx-area.ps1 gfx\areas\city -Out out\city.hxa -Files out

  The folder holds area.txt, and a folder like gfx\maps\town for each zone:

    # a zone, and its music: map, battle, mid-boss, main boss. Any can be left off
    zone streets music=theme.wav,battle.wav,midboss.wav,boss.wav
    zone interiors music=inn.wav
    # any other file, from -Files: hx_area_file(0) is the first
    file hero.chr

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
if (-not $Out) { $Out = Join-Path (Get-Location) ((Split-Path -Leaf $Folder) + ".hxa") }
$Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
$cfg = Join-Path $Folder "area.txt"
if (-not (Test-Path $cfg)) { throw "no area.txt in $Folder" }

$zones = New-Object System.Collections.Generic.List[object]
$blobs = New-Object System.Collections.Generic.List[string]
$n = 0
foreach ($raw in [IO.File]::ReadAllLines($cfg)) {
    $n++
    $l = ($raw -replace '#.*$', '').Trim()
    if (-not $l) { continue }
    $w = $l -split '\s+'
    if ($w[0] -eq "zone") {
        if ($w.Length -lt 2 -or $w.Length -gt 3) { throw "area.txt line ${n}: zone <folder> [music=map,battle,midboss,boss]" }
        $music = @("", "", "", "")
        if ($w.Length -eq 3) {
            if (-not $w[2].StartsWith("music=")) { throw "area.txt line ${n}: what's $($w[2])?" }
            $m = $w[2].Substring(6) -split ','
            if ($m.Length -gt 4) { throw "area.txt line ${n}: 4 tracks at most: map, battle, mid-boss, main boss" }
            for ($i = 0; $i -lt $m.Length; $i++) { $music[$i] = $m[$i] }
        }
        $zones.Add(@{ name = $w[1]; music = $music })
    } elseif ($w[0] -eq "file") {
        if ($w.Length -ne 2) { throw "area.txt line ${n}: file <name>" }
        $blobs.Add($w[1])
    } else { throw "area.txt line ${n}: zone or file, not $($w[0])" }
}

function Put16([byte[]] $b, [int] $o, [int] $v) { $b[$o] = $v -band 255; $b[$o + 1] = ($v -shr 8) -band 255 }
function Put32([byte[]] $b, [int] $o, [long] $v) { Put16 $b $o ($v -band 0xFFFF); Put16 $b ($o + 2) (($v -shr 16) -band 0xFFFF) }

# the directory, then strings: a name in the directory once however often it's used
$dirEnd = 16 + $zones.Count * 12 + $blobs.Count * 8
$strings = New-Object IO.MemoryStream
$strAt = @{}
function Str([string] $s) {
    if (-not $s) { return 0 }
    if (-not $strAt.ContainsKey($s)) {
        $strAt[$s] = $dirEnd + $strings.Length
        $b = [Text.Encoding]::ASCII.GetBytes($s + [char] 0)
        $strings.Write($b, 0, $b.Length)
    }
    return $strAt[$s]
}
foreach ($z in $zones) { foreach ($m in $z.music) { [void] (Str $m) } }
$pos = [long] ($dirEnd + $strings.Length)

# files fill the first banks, and one of 64 KB or less doesn't cross a bank
$blobData = New-Object System.Collections.Generic.List[object]
foreach ($f in $blobs) {
    $p = Join-Path $Files $f
    if (-not (Test-Path $p)) { throw "area.txt: no $f in $Files" }
    $d = [IO.File]::ReadAllBytes($p)
    if ($d.Length -le 0x10000 -and ($pos -band 0xFFFF) + $d.Length -gt 0x10000) { $pos = ($pos + 0xFFFF) -band (-bnot 0xFFFFL) }
    $blobData.Add(@{ at = $pos; data = $d })
    $pos += $d.Length
}

# each zone is a map on a bank of its own
$tmp = [IO.Path]::GetTempFileName()
try {
    foreach ($z in $zones) {
        $dir = Join-Path $Folder $z.name
        if (-not (Test-Path $dir)) { throw "area.txt: no folder $($z.name)" }
        & (Join-Path $here "hx-map.ps1") $dir -Out $tmp
        $z.data = [IO.File]::ReadAllBytes($tmp)
        $pos = ($pos + 0xFFFF) -band (-bnot 0xFFFFL)
        $z.at = $pos
        $pos += $z.data.Length
    }
} finally { Remove-Item $tmp -ErrorAction SilentlyContinue }
if ($pos -gt 0x200000) { throw "the area is $pos bytes: a window holds 2 MB" }

$o = New-Object byte[] $pos
$o[0] = 0x48; $o[1] = 0x58; $o[2] = 0x41; $o[3] = 0x31     # HXA1
Put32 $o 4 $pos
Put16 $o 8 $zones.Count
Put16 $o 10 $blobs.Count
$at = 16
foreach ($z in $zones) {
    Put16 $o $at ($z.at -shr 16)
    for ($i = 0; $i -lt 4; $i++) { Put16 $o ($at + 2 + $i * 2) (Str $z.music[$i]) }
    Put16 $o ($at + 10) 0
    $at += 12
    [Array]::Copy($z.data, 0, $o, $z.at, $z.data.Length)
}
foreach ($b in $blobData) {
    Put32 $o $at $b.at
    Put32 $o ($at + 4) $b.data.Length
    $at += 8
    [Array]::Copy($b.data, 0, $o, $b.at, $b.data.Length)
}
$s = $strings.ToArray()
[Array]::Copy($s, 0, $o, $dirEnd, $s.Length)
[IO.File]::WriteAllBytes($Out, $o)
Write-Host ("hx-area: {0}: {1} zones, {2} files, {3:N0} bytes of 2,097,152" -f (Split-Path -Leaf $Out), $zones.Count, $blobs.Count, $pos)
