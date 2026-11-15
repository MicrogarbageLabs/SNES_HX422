# regress.ps1 -- the reference model's regression. Renders a fixed set of frames with the demo's own options
# (the argument list in emu\r3d.c) and checks each record (.rec) and picture (.png) against the golden hashes in
# regress_golden.txt. A change that should not alter the output must pass; a change that should must say so.
#   .\fpga\hx422_3d\ref\regress.ps1            check against the golden file (exit 0 when all match)
#   .\fpga\hx422_3d\ref\regress.ps1 -Update    write the golden file from this build (only once a change is known right)
# Output: build\regress\model\. The tools run from that folder with relative paths: gcc and the renderer
# misread paths with spaces, and this checkout's path has one.

param(
    [switch] $Update,
    [string] $Gcc = "C:\msys64\mingw64\bin\gcc.exe"
)

$ErrorActionPreference = "Stop"
$env:PATH = "C:\msys64\mingw64\bin;" + $env:PATH        # gcc finds its assembler and linker on PATH

$ref    = $PSScriptRoot
$repo   = Resolve-Path (Join-Path $ref "..\..\..")
$work   = Join-Path $repo "build\regress\model"
$golden = Join-Path $ref "regress_golden.txt"
New-Item -ItemType Directory -Force $work | Out-Null

# a path from one existing folder to another (or to an existing item), with no spaces unless the names have them
function Rel([string] $from, [string] $to) {
    $f = (Resolve-Path $from).Path.TrimEnd('\') + '\'
    $t = (Resolve-Path $to).Path
    $r = (New-Object System.Uri $f).MakeRelativeUri((New-Object System.Uri $t)).ToString()
    return ([System.Uri]::UnescapeDataString($r)) -replace '/', '\'
}
$relRef  = Rel $work $ref                  # from the work folder back to the reference folder
$relRepo = Rel $work $repo

# 1. the model's CLI, built as the demo builds it (GN 2048)
$prev = $ErrorActionPreference; $ErrorActionPreference = "Continue"
Push-Location $work
try {
    & $Gcc -O2 -w -DGN=2048 -o r3d_ref.exe (Join-Path $relRef "r3d_ref.c") -lm 2>&1 | Out-Null
    $rc = $LASTEXITCODE
} finally { Pop-Location; $ErrorActionPreference = $prev }
if ($rc -ne 0) { throw "r3d_ref did not build" }

# 2. the demo's options, read from emu\r3d.c's argv list. A bare `edits` is the terrain editor's file, which the
#    demo derives from the source folder; it is passed the same way (the renderer treats a missing file as no edits).
$src = Get-Content (Join-Path $repo "emu\r3d.c") -Raw
$m = [regex]::Match($src, 'char \*argv\[\] = \{(.*?)"emu"', 'Singleline')
if (-not $m.Success) { throw "no demo argv in emu\r3d.c" }
$opts = @()
foreach ($t in [regex]::Matches($m.Groups[1].Value, '"([^"]*)"|\b(edits)\b')) {
    if ($t.Groups[2].Success) { $opts += (Join-Path $relRepo "tools\r3d_edits.txt") }
    else { $opts += $t.Groups[1].Value }
}
$opts = @($opts | Where-Object { $_ -ne "r3d" })

# 3. the frames: time of day, camera position (cells), height ("+N" = N cells above the ground), yaw, pitch
$shots = @(
    @{ name = "a512"; time = 512; x = 128; z = 128; y = "+2"; yaw = 0;   pitch = 0 },
    @{ name = "b608"; time = 608; x = 140; z = 120; y = "+3"; yaw = 300; pitch = 40 },
    @{ name = "c000"; time = 0;   x = 110; z = 150; y = "+2"; yaw = 128; pitch = -30 }
)

$lines = @()
$prev = $ErrorActionPreference; $ErrorActionPreference = "Continue"
Push-Location $work
try {
    foreach ($s in $shots) {
        Remove-Item "$($s.name).rec", "$($s.name).png" -ErrorAction SilentlyContinue
        $shotArgs = @($opts) + @("-time", "$($s.time)", "shot", $s.name, "$($s.x)", "$($s.z)", $s.y, "$($s.yaw)", "$($s.pitch)")
        & .\r3d_ref.exe @shotArgs *> "$($s.name).log"
        $rc = $LASTEXITCODE
        if ($rc -ne 0 -or -not (Test-Path "$($s.name).rec")) { throw "shot $($s.name) failed: see build\regress\model\$($s.name).log" }
        foreach ($ext in "rec", "png") {
            $h = (Get-FileHash -Algorithm SHA256 (Join-Path $work "$($s.name).$ext")).Hash
            $lines += "$($s.name).$ext $h"
        }
    }
} finally { Pop-Location; $ErrorActionPreference = $prev }

# 4. the golden file, or the comparison
if ($Update) {
    Set-Content -Path $golden -Value $lines -Encoding ascii
    Write-Output "golden written: $golden"
    $lines | ForEach-Object { Write-Output "  $_" }
    exit 0
}
if (-not (Test-Path $golden)) { throw "no golden file: run with -Update first" }
$want = Get-Content $golden
$bad = 0
foreach ($l in $lines) {
    $ok = $want -contains $l
    if (-not $ok) { $bad++ }
    Write-Output ("{0,-8} {1}" -f ($(if ($ok) { "same" } else { "CHANGED" })), $l)
}
if ($bad -eq 0) { Write-Output "PASS: every record and picture matches the golden hashes"; exit 0 }
Write-Output "FAIL: $bad of $($lines.Count) changed"
exit 1
