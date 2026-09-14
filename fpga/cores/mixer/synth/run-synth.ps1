<#
  run-synth.ps1 -- standalone fit of hx_mixer_bram (16 channels) on the EP4CE15, at 96 MHz.

    .\fpga\cores\mixer\synth\run-synth.ps1

  Compiles in build\synth\mixer and prints logic elements, registers, memory
  bits, M9Ks, multipliers and the worst setup/hold slack.
#>
param([string] $QuartusBin = "C:\altera_lite\25.1std\quartus\bin64")
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$core = Split-Path -Parent $here
$repo = (Resolve-Path (Join-Path $core "..\..\..")).Path
$work = Join-Path $repo "build\synth\mixer"
New-Item -ItemType Directory -Force $work | Out-Null
foreach ($f in "hx_cubic.v", "hx_lerp.v", "hx_scale.v", "hx_finalize.v", "hx_produce.v", "hx_mixer_bram.v") {
    Copy-Item (Join-Path $core $f) $work -Force
}
Copy-Item (Join-Path $here "hx_mixer_synth.qsf"), (Join-Path $here "hx_mixer.sdc") $work -Force

Push-Location $work
try {
    $ErrorActionPreference = "Continue"
    & (Join-Path $QuartusBin "quartus_sh.exe") --flow compile hx_mixer_synth |
        Out-File -Encoding utf8 (Join-Path $work "compile.log")
    $rc = $LASTEXITCODE
    $ErrorActionPreference = "Stop"
} finally { Pop-Location }
if ($rc -ne 0) { throw "Quartus failed (exit $rc); see $work\compile.log" }

Get-Content (Join-Path $work "output_files\hx_mixer_synth.fit.summary") |
    Where-Object { $_ -match "logic elements|Total registers|memory bits|Embedded Multiplier" } |
    ForEach-Object { "fit: " + $_.Trim() }
Get-Content (Join-Path $work "output_files\hx_mixer_synth.fit.rpt") |
    Where-Object { $_ -match "^; M9Ks\s" } | Select-Object -First 1 | ForEach-Object { "fit: " + ($_ -replace '\s+', ' ').Trim() }
$sta = Get-Content (Join-Path $work "output_files\hx_mixer_synth.sta.summary")
$setup = @($sta | Select-String -Pattern "^Type\s*:.*Setup" -Context 0,1 |
    ForEach-Object { [double]($_.Context.PostContext[0] -replace '.*:\s*', '') })
$hold  = @($sta | Select-String -Pattern "^Type\s*:.*Hold" -Context 0,1 |
    ForEach-Object { [double]($_.Context.PostContext[0] -replace '.*:\s*', '') })
"timing @ 96 MHz: worst setup slack {0} ns, worst hold slack {1} ns" -f
    ($setup | Measure-Object -Minimum).Minimum, ($hold | Measure-Object -Minimum).Minimum
