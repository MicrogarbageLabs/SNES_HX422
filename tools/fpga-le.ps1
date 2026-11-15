# fpga-le.ps1 -- logic budget of the default 3D core, by block, from synthesis only (quartus_map, about a
# minute). Takes the current RTL from fpga\hx422_lean and the project settings of the last staged 3D build
# (build\fpga\lean3d; run tools\build-fpga.ps1 -Core3D once to stage it). Works in build\fpga\le\, prints the
# per-block rows and the total. The fitter's number (after packing) is the one that counts for the device;
# this one is for comparing a change with the baseline.
#   .\tools\fpga-le.ps1
# The tool runs from its folder with relative paths: Quartus misreads paths with spaces.

param([string] $QuartusBin = "C:\altera_lite\25.1std\quartus\bin64")

$ErrorActionPreference = "Stop"
$repo   = Resolve-Path (Join-Path $PSScriptRoot "..")
$staged = Join-Path $repo "build\fpga\lean3d"
$src    = Join-Path $repo "fpga\hx422_lean"
$work   = Join-Path $repo "build\fpga\le"

if (-not (Test-Path (Join-Path $staged "main.qsf"))) { throw "no staged 3D build: run tools\build-fpga.ps1 -Core3D once" }
if (Test-Path $work) { Remove-Item $work -Recurse -Force }
Copy-Item $staged $work -Recurse
Remove-Item (Join-Path $work "output_files") -Recurse -Force -ErrorAction SilentlyContinue
Get-ChildItem $src -File | Where-Object { $_.Extension -in ".v", ".vh", ".hex" } | Copy-Item -Destination $work -Force

$map = Join-Path $QuartusBin "quartus_map.exe"
$prev = $ErrorActionPreference; $ErrorActionPreference = "Continue"
Push-Location $work
try {
    & $map hx422_lean -c main *> map.log
    $rc = $LASTEXITCODE
} finally { Pop-Location; $ErrorActionPreference = $prev }
if ($rc -ne 0) { throw "quartus_map failed: see build\fpga\le\map.log" }

$rpt = Get-Content (Join-Path $work "output_files\main.map.rpt")
$total = $rpt | Where-Object { $_ -match "Total logic elements" } | Select-Object -First 1
Write-Output "synthesis (before packing): $($total.Trim())"
$start = ($rpt | Select-String -SimpleMatch "Analysis & Synthesis Resource Utilization by Entity" | Select-Object -Last 1).LineNumber
Write-Output ""
Write-Output "block (own + below)                                  comb.   regs"
foreach ($line in $rpt[($start - 1)..($start + 159)]) {
    if ($line -match "^; *\|" -and $line -notmatch "altsyncram|lpm_mult|mult_") {
        $name = ($line -split ";")[1].Trim()
        $cols = ($line -split ";")
        Write-Output ("{0,-52} {1,8} {2,8}" -f $name, $cols[2].Trim(), $cols[3].Trim())
    }
}
