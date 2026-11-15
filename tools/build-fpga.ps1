<#
  build-fpga.ps1 -- compile an FPGA core with Quartus and pack it into a .bi3.

    .\tools\build-fpga.ps1              # lean HX-422 core (rev 0.2) -> build\sd\sd2snes\fpga_hx422.bi3
    .\tools\build-fpga.ps1 -Core3D      # the 3D core -> build\sd\hx422\fpga_hx422_3d.bi3 (hx_core_swap loads it)
    .\tools\build-fpga.ps1 -Core ref    # rev 0.1 = stock base + signature -> build\cores\fpga_hx422_ref.bi3
                                        # (known-good fallback: copy it over fpga_hx422.bi3 to use it)
    .\tools\build-fpga.ps1 -Core mini   # stock sd2snes_mini -> build\firmware\verilog\sd2snes_mini\fpga_mini.bi3
                                        # (the boot core the firmware embeds as cfgware)

  Quartus rewrites project files as it runs, so it never compiles in the source
  tree: sources are copied into build\fpga\<core>\ and compiled there. The
  database is kept between runs, so rebuilds are incremental.

  The FXPak MCU streams cores through rle_file_getc(), so a .bi3 is an RLE
  container, not a raw .rbf. tools\rlepack.c decodes its own output and refuses
  to write on any mismatch, because on hardware a bad core is a silent hang.

  Needs Quartus Prime Lite 25.1std with Cyclone IV E (default C:\altera_lite\25.1std)
  and a host gcc (MSYS2 mingw64).
#>
param(
    [ValidateSet("lean", "ref", "mini")] [string] $Core = "lean",
    [switch] $M7,                      # lean: build the mode 7 unit in (off by default)
    [switch] $Collide,                 # lean: build the actor engine's collider in (off by default, rev 0.52)
    [switch] $SortModes,               # lean: and its shuffle and direct sorts (off by default)
    [switch] $BringUp,                 # lean: the bring-up tools: second-bus self-test, SD instruments, checksum, clock test (off by default, rev 0.54)
    [switch] $Core3D,                  # lean: the 3D core (docs/3d-core.md): no actor engine, the 3D windows (hx_3d_if.v)
                                       #   -> build\sd\hx422\fpga_hx422_3d.bi3, beside the games that swap it in (hx_core_swap)
    [switch] $Ge2,                     # with -Core3D: the second geometry engine (hx_3d_ge2.v) in the first's place, a trial: its own
                                       #   work folder, and build\cores\fpga_hx422_3d_ge2_trial.bi3 (the 3D core in build\sd is left as it
                                       #   is; to try it on the cart, put it on the card as hx422\fpga_hx422_3d.bi3)
    [switch] $Front,                   # with -Core3D: the front end (hx_3d_front.v: the setup and the walk on a built-in test
                                       #   frame, its map checked): a trial, its own work folder and build\cores\fpga_hx422_3d_front_trial.bi3
    [switch] $Pattern3D,               # with -Core3D: step 2's test pattern generator in the core (hx_3d_gen.v, ~340 LE; the C4 bring-up ROM asks for it)
    [int] $Seed = 0,                   # a fitter seed for this build only (0: main.qsf's); when timing misses by a hair
    [string] $QuartusBin = "C:\altera_lite\25.1std\quartus\bin64"
)
$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
function Step($m) { Write-Host "build-fpga: $m" -ForegroundColor Cyan }

switch ($Core) {
    "lean" {
        $src     = Join-Path $repo "fpga\hx422_lean"
        $project = "hx422_lean"
        $bi3     = Join-Path $repo "build\sd\sd2snes\fpga_hx422.bi3"
    }
    "ref" {
        $src     = Join-Path $repo "fpga\hx422"
        $project = "sd2snes_base"
        $bi3     = Join-Path $repo "build\cores\fpga_hx422_ref.bi3"
    }
    "mini" {
        $src     = Join-Path $repo "third_party\sd2snes\verilog\sd2snes_mini"
        $project = "sd2snes_mini"
        $bi3     = Join-Path $repo "build\firmware\verilog\sd2snes_mini\fpga_mini.bi3"
    }
}
$work = Join-Path $repo "build\fpga\$Core"
if ($Core3D) {
    if ($Core -ne "lean") { throw "-Core3D is a build of the lean core" }
    $work = Join-Path $repo "build\fpga\lean3d"           # its own database: no churn against the 2D core's
    $bi3  = Join-Path $repo "build\sd\hx422\fpga_hx422_3d.bi3"
    if ($Ge2) {
        $work = Join-Path $repo "build\fpga\lean3d_ge2"
        $bi3  = Join-Path $repo "build\cores\fpga_hx422_3d_ge2_trial.bi3"
    }
} elseif ($Ge2) { throw "-Ge2 goes with -Core3D" }
if ($Front) {
    if (-not $Core3D) { throw "-Front goes with -Core3D" }
    if ($Ge2) { throw "-Front and -Ge2 are separate trials" }
    $work = Join-Path $repo "build\fpga\lean3d_front"
    $bi3  = Join-Path $repo "build\cores\fpga_hx422_3d_front_trial.bi3"
}
$quartus = Join-Path $QuartusBin "quartus_sh.exe"
if (-not (Test-Path $quartus)) { throw "Quartus not found at $quartus (pass -QuartusBin)" }
if (-not (Test-Path (Join-Path $src "main.qsf"))) { throw "no main.qsf in $src (submodule checked out?)" }

# ---- stage sources into the work dir (Xilinx-only files are irrelevant here) ----
New-Item -ItemType Directory -Force $work | Out-Null
Get-ChildItem $src -File | Where-Object { $_.Extension -notin ".xise", ".ucf" } |
    Copy-Item -Destination $work -Force
if ($Core -eq "lean") {
    # the mixer's control engine (rev 0.53): its microcode must match mctl.asm
    & python (Join-Path $src "mcasm.py") --check
    if ($LASTEXITCODE -ne 0) { throw "hx_mctl_ucode.hex is stale: run python fpga\hx422_lean\mcasm.py" }
    # the actor engine (T14) lives with its golden model and co-sim in fpga/cores/actor
    $actor = Join-Path $repo "fpga/cores/actor"
    "hx_actor.v", "hx_ae_sweep.v", "hx_ae_ram.v" | ForEach-Object { Copy-Item (Join-Path $actor $_) -Destination $work -Force }
    # the mode 7 unit (rev 0.48): the engine, its microcode and register-file constants
    $m7dir = Join-Path $repo "fpga/cores/m7"
    "hx_m7.v", "m7_ucode.hex", "m7_rf.hex" | ForEach-Object { Copy-Item (Join-Path $m7dir $_) -Destination $work -Force }
    if ($M7) {
        Add-Content -Path (Join-Path $work "main.qsf") -Value 'set_global_assignment -name VERILOG_MACRO "HX_M7=<None>"'
        Step "mode 7 unit: built in"
    }
    if ($Collide) {
        Add-Content -Path (Join-Path $work "main.qsf") -Value 'set_global_assignment -name VERILOG_MACRO "HX_AE_COLLIDE=<None>"'
        Step "actor collider: built in"
    }
    if ($BringUp) {
        Add-Content -Path (Join-Path $work "main.qsf") -Value 'set_global_assignment -name VERILOG_MACRO "HX_BRINGUP=<None>"'
        Step "bring-up tools: built in"
    }
    if ($Core3D) {
        Add-Content -Path (Join-Path $work "main.qsf") -Value 'set_global_assignment -name VERILOG_MACRO "HX_CORE3D=<None>"'
        Add-Content -Path (Join-Path $work "main.qsf") -Value 'set_global_assignment -name VERILOG_FILE hx_pcm.v'   # the 3D core's music (hx_pcm.v): in place of the mixer's voices
        Step "the 3D core: the 3D windows in the actor engine's place"
    }
    if ($Pattern3D) {
        Add-Content -Path (Join-Path $work "main.qsf") -Value 'set_global_assignment -name VERILOG_MACRO "HX_3D_PATTERN=<None>"'
        Step "the 3D core with step 2's test pattern generator"
    }
    if ($Ge2) {
        Add-Content -Path (Join-Path $work "main.qsf") -Value 'set_global_assignment -name VERILOG_MACRO "HX_GE2=<None>"'
        Add-Content -Path (Join-Path $work "main.qsf") -Value 'set_global_assignment -name VERILOG_FILE hx_3d_ge2.v'
        Step "trial: the second geometry engine in the first's place (-> build\cores, not build\sd)"
    }
    if ($Front) {
        Add-Content -Path (Join-Path $work "main.qsf") -Value 'set_global_assignment -name VERILOG_MACRO "HX_FRONT=<None>"'
        foreach ($f in "hx_3d_front.v", "hx_3d_walk.v", "hx_3d_window.v", "hx_3d_setup.v") {
            Add-Content -Path (Join-Path $work "main.qsf") -Value ('set_global_assignment -name VERILOG_FILE ' + $f)
        }
        Step "trial: the front end (setup and walk, a built-in test frame) in the core (-> build\cores)"
    }
    if ($SortModes) {
        Add-Content -Path (Join-Path $work "main.qsf") -Value 'set_global_assignment -name VERILOG_MACRO "HX_AE_MODES=<None>"'
        Step "actor shuffle and direct sorts: built in"
    }
}
if ($Seed -gt 0) {
    $qsf = Join-Path $work "main.qsf"
    (Get-Content $qsf) -replace '^set_global_assignment -name SEED .*$', "set_global_assignment -name SEED $Seed" | Set-Content $qsf -Encoding ascii
    Step "fitter seed $Seed"
}
Step "staged $src -> $work"

# ---- compile ----
$rbf = Join-Path $work "output_files\main.rbf"
if (Test-Path $rbf) { Remove-Item $rbf }
Step "quartus_sh --flow compile $project -c main (a few minutes)"
Push-Location $work
try {
    $ErrorActionPreference = "Continue"      # Quartus logs to stderr; judge by exit code
    & $quartus --flow compile $project -c main | Out-File -Encoding utf8 (Join-Path $work "compile.log")
    $rc = $LASTEXITCODE
    $ErrorActionPreference = "Stop"
} finally { Pop-Location }
if ($rc -ne 0 -or -not (Test-Path $rbf)) {
    throw "Quartus failed (exit $rc). See $work\compile.log and $work\output_files\*.rpt"
}

# ---- report fit + timing; refuse a core with failing timing ----
$fit = Get-Content (Join-Path $work "output_files\main.fit.summary") -ErrorAction SilentlyContinue
$fit | Where-Object { $_ -match "Total logic elements|Total memory bits|Embedded Multiplier|Total pins" } |
    ForEach-Object { Step ("fit: " + $_.Trim()) }
$sta = Get-Content (Join-Path $work "output_files\main.sta.summary") -ErrorAction SilentlyContinue
$slacks = @($sta | Select-String -Pattern "^Slack\s*:\s*(-?[\d.]+)" | ForEach-Object { [double]$_.Matches[0].Groups[1].Value })
if ($slacks.Count -gt 0) {
    $worst = ($slacks | Measure-Object -Minimum).Minimum
    Step ("timing: worst slack {0} ns over {1} checks" -f $worst, $slacks.Count)
    if ($worst -lt 0) { throw "timing FAILS (worst slack $worst ns) -- do not flash; try a fitter seed" }
}

# ---- pack ----
$packer = Join-Path $repo "build\tools\rlepack.exe"
New-Item -ItemType Directory -Force (Split-Path $packer) | Out-Null
$gcc = Get-Command gcc -ErrorAction SilentlyContinue
$gcc = if ($gcc) { $gcc.Source } else { "C:\msys64\mingw64\bin\gcc.exe" }
# MSYS2's native cc1 needs a Windows-style, writable TMP or it falls back to
# C:\WINDOWS and fails with "Cannot create temporary file".
New-Item -ItemType Directory -Force "C:\mgtmp" | Out-Null
$env:TMP = "C:\mgtmp"; $env:TEMP = "C:\mgtmp"
$env:PATH = (Split-Path $gcc) + ";" + $env:PATH
& $gcc -O2 -std=c99 -o $packer (Join-Path $repo "tools\rlepack.c")
if ($LASTEXITCODE -ne 0) { throw "rlepack build failed" }
New-Item -ItemType Directory -Force (Split-Path $bi3) | Out-Null
& $packer $rbf $bi3
if ($LASTEXITCODE -ne 0) { throw "rlepack round-trip mismatch -- do NOT flash" }
Step ("packed -> {0} ({1} B)" -f $bi3, (Get-Item $bi3).Length)
