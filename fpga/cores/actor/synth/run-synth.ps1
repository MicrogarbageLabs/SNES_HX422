<#
  run-synth.ps1 -- standalone fit of hx_actor (the actor engine) on the EP4CE15, at 96 MHz.

    .\fpga\cores\actor\synth\run-synth.ps1

  Compiles in build\synth\actor (Quartus writes its database next to the
  project) and prints logic elements, registers, memory bits, multipliers
  and the worst setup/hold slack.
#>
param([string] $QuartusBin = "C:\altera_lite\25.1std\quartus\bin64")
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$core = Split-Path -Parent $here
$repo = (Resolve-Path (Join-Path $core "..\..\..")).Path
$work = Join-Path $repo "build\synth\actor"
New-Item -ItemType Directory -Force $work | Out-Null
Copy-Item (Join-Path $core "hx_actor.v"), (Join-Path $core "hx_ae_sweep.v"),
          (Join-Path $core "hx_ae_ram.v"), (Join-Path $here "hx_actor_synth.qsf"),
          (Join-Path $here "hx_actor.sdc") $work -Force

Push-Location $work
try {
    $ErrorActionPreference = "Continue"
    & (Join-Path $QuartusBin "quartus_sh.exe") --flow compile hx_actor_synth |
        Out-File -Encoding utf8 (Join-Path $work "compile.log")
    $rc = $LASTEXITCODE
    $ErrorActionPreference = "Stop"
} finally { Pop-Location }
if ($rc -ne 0) { throw "Quartus failed (exit $rc); see $work\compile.log" }

Get-Content (Join-Path $work "output_files\hx_actor_synth.fit.summary") |
    Where-Object { $_ -match "logic elements|Total registers|memory bits|Embedded Multiplier|M9K|RAM Blocks" } |
    ForEach-Object { "fit: " + $_.Trim() }
$sta = Get-Content (Join-Path $work "output_files\hx_actor_synth.sta.summary")
$setup = @($sta | Select-String -Pattern "^Type\s*:.*Setup" -Context 0,1 |
    ForEach-Object { [double]($_.Context.PostContext[0] -replace '.*:\s*', '') })
$hold  = @($sta | Select-String -Pattern "^Type\s*:.*Hold" -Context 0,1 |
    ForEach-Object { [double]($_.Context.PostContext[0] -replace '.*:\s*', '') })
"timing @ 96 MHz: worst setup slack {0} ns, worst hold slack {1} ns" -f
    ($setup | Measure-Object -Minimum).Minimum, ($hold | Measure-Object -Minimum).Minimum
