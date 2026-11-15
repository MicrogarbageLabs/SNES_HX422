# regress.ps1 -- the 3D core's RTL regression:
#   the interface bench (hx_3d_if_tb.v: every window written and read back), and
#   the rasteriser bench (hx_3d_rast_tb.v, +rand: two random scenes of 2,000 calls, each record checked byte for
#   byte against the reference model's record).
# Output: build\regress\rtl\. Exit code 0 when every bench run passes.
#   .\fpga\hx422_lean\tb\regress.ps1          both benches
#   .\fpga\hx422_lean\tb\regress.ps1 -Quick   the interface bench only
# Needs Icarus Verilog (iverilog, vvp) and gcc (msys2). The scene tools are built from fpga\hx422_3d\ref.
# The tools run from the output folder with relative paths: gcc and iverilog misread paths with spaces, and
# this checkout's path has one.

param(
    [string] $Iverilog = "C:\msys64\mingw64\bin\iverilog.exe",
    [string] $Vvp      = "C:\msys64\mingw64\bin\vvp.exe",
    [string] $Gcc      = "C:\msys64\mingw64\bin\gcc.exe",
    [switch] $Quick
)

$ErrorActionPreference = "Stop"
$env:PATH = "C:\msys64\mingw64\bin;" + $env:PATH        # gcc finds its assembler and linker on PATH

$tb    = $PSScriptRoot
$lean  = Split-Path -Parent $tb
$repo  = Resolve-Path (Join-Path $lean "..\..")
$ref   = Join-Path $repo "fpga\hx422_3d\ref"
$tools = Join-Path $repo "build\regress\tools"
$out   = Join-Path $repo "build\regress\rtl"
New-Item -ItemType Directory -Force $tools, $out | Out-Null

# a path from one existing folder to another, with no spaces in the result
function Rel([string] $from, [string] $to) {
    $f = (Resolve-Path $from).Path.TrimEnd('\') + '\'
    $t = (Resolve-Path $to).Path
    $r = (New-Object System.Uri $f).MakeRelativeUri((New-Object System.Uri $t)).ToString()
    return ([System.Uri]::UnescapeDataString($r)) -replace '/', '\'
}

# run a tool from a folder, output to a log, and return its exit code
function Invoke-In([string] $dir, [string] $exe, [string[]] $argv, [string] $log) {
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"                   # the tools write progress to stderr
    Push-Location $dir
    try { & $exe @argv *> $log; return $LASTEXITCODE }
    finally { Pop-Location; $ErrorActionPreference = $prev }
}

$relRef  = Rel $tools $ref
$relLean = Rel $out $lean
$relTb   = Rel $out $tb

# 1. the scene tools, from source
if ((Invoke-In $tools $Gcc @("-O2", "-w", "-o", "r3d_vtxgen.exe", (Join-Path $relRef "r3d_vtxgen.c"), "-lm") "gcc_vtxgen.log") -ne 0) { throw "r3d_vtxgen did not build" }
if ((Invoke-In $tools $Gcc @("-O2", "-w", "-o", "r3d_geocheck.exe", (Join-Path $relRef "r3d_geocheck.c"), "-lm") "gcc_geocheck.log") -ne 0) { throw "r3d_geocheck did not build" }

# 2. the hex files the engine loads, and the two random scenes with their expected records
foreach ($h in "hx_3d_masters.hex", "hx_3d_geo_uc.hex", "hx_3d_geo_rf.hex", "hx_3d_geo_rt.hex") {
    Copy-Item (Join-Path $lean $h) $out -Force
}
$vtx = Join-Path (Rel $out $tools) "r3d_vtxgen.exe"
$gc  = Join-Path (Rel $out $tools) "r3d_geocheck.exe"
$null = Invoke-In $out $vtx @("1", "2000", "0", "r0", "fam") (Join-Path $out "vtxgen0.log")
$null = Invoke-In $out $vtx @("2", "2000", "1", "r1", "fam") (Join-Path $out "vtxgen1.log")
foreach ($s in "r0", "r1") {
    $null = Invoke-In $out $gc @("-v2", "$s.vtx", "$s.vf2") (Join-Path $out "geo_$s.log")
    $null = Invoke-In $out $gc @("-pack", "$s.prec", "$s.frec") (Join-Path $out "pack_$s.log")
}
foreach ($f in "r0.vf2", "r0.frec", "r1.vf2", "r1.frec") {
    if (-not (Test-Path (Join-Path $out $f))) { throw "scene file $f was not made: see build\regress\rtl\*.log" }
}

$results = [ordered]@{}

# 3. the interface bench
$ifSim = Join-Path $out "if_sim.exe"
if ((Invoke-In $out $Iverilog @("-g2012", "-I", $relLean, "-o", "if_sim",
        (Join-Path $relTb "hx_3d_if_tb.v"), (Join-Path $relLean "hx_3d_if.v"), (Join-Path $relLean "hx_3d_gen.v"),
        (Join-Path $relLean "hx_3d_rast.v"), (Join-Path $relLean "hx_3d_geo.v")) "if_compile.log") -ne 0) {
    $results["hx_3d_if_tb"] = "NO COMPILE"
} else {
    $null = Invoke-In $out $Vvp @("-n", "if_sim") "if.log"
    $results["hx_3d_if_tb"] = if ((Get-Content (Join-Path $out "if.log")) -cmatch "0 failed: PASS") { "PASS" } else { "FAIL (see build\regress\rtl\if.log)" }
}

# 4. the rasteriser bench on the two random scenes
if (-not $Quick) {
    if ((Invoke-In $out $Iverilog @("-g2012", "-I", $relLean, "-o", "rast_sim",
            (Join-Path $relTb "hx_3d_rast_tb.v"), (Join-Path $relLean "hx_3d_rast.v"), (Join-Path $relLean "hx_3d_geo.v"),
            (Join-Path $relLean "hx_sram2.v"), (Join-Path $relTb "sram_model.v")) "rast_compile.log") -ne 0) {
        $results["hx_3d_rast_tb +rand"] = "NO COMPILE"
    } else {
        $null = Invoke-In $out $Vvp @("-n", "rast_sim", "+rand") "rast.log"
        $log = Get-Content (Join-Path $out "rast.log") -Raw
        $results["hx_3d_rast_tb +rand"] = if ($log -cmatch "PASS" -and $log -cnotmatch "FAIL|MISMATCH") { "PASS" } else { "FAIL (see build\regress\rtl\rast.log)" }
    }
}

Write-Output ""
foreach ($k in $results.Keys) { Write-Output ("{0,-22} {1}" -f $k, $results[$k]) }
if ($results.Values | Where-Object { $_ -ne "PASS" }) { exit 1 }
exit 0
