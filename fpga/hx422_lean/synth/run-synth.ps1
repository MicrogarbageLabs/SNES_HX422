<#
  run-synth.ps1 -- standalone fit of the stream lanes on the EP4CE15, 96 MHz.

    .\fpga\hx422_lean\synth\run-synth.ps1

  The number this exists to confirm is 6 M9K. Three lanes of 1,024 samples
  at 16 bits is 49,152 bits, which looks like it should fit in 6 blocks of
  9,216 -- and does, but for a reason worth checking rather than assuming:
  an M9K at 16 bits wide holds 512 words, so a 1,024-sample lane is 2
  blocks whatever the bit total says. Getting that wrong by reasoning from
  total bits is exactly what made the fs_* merge recover 1 M9K instead of
  the 2 first claimed.

  Compiles in build\synth\stream and prints the resource and timing summary.
#>
param([string] $QuartusBin = "C:\altera_lite\25.1std\quartus\bin64")
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$core = Split-Path -Parent $here
$repo = (Resolve-Path (Join-Path $core "..\..")).Path
$work = Join-Path $repo "build\synth\stream"
New-Item -ItemType Directory -Force $work | Out-Null
Copy-Item (Join-Path $core "hx_stream_buf.v"), (Join-Path $core "hx_stream_cmd.v"),
          (Join-Path $here "hx_stream_top.v"), (Join-Path $here "hx_stream_synth.qsf"),
          (Join-Path $here "hx_stream.sdc") $work -Force

Push-Location $work
try {
    $ErrorActionPreference = "Continue"
    & (Join-Path $QuartusBin "quartus_sh.exe") --flow compile hx_stream_synth |
        Out-File -Encoding utf8 (Join-Path $work "compile.log")
    $rc = $LASTEXITCODE
    $ErrorActionPreference = "Stop"
} finally { Pop-Location }
if ($rc -ne 0) { throw "Quartus failed (exit $rc); see $work\compile.log" }

Get-Content (Join-Path $work "output_files\hx_stream_synth.fit.summary") |
    Where-Object { $_ -match "logic elements|Total registers|memory bits" } |
    ForEach-Object { "fit: " + $_.Trim() }

# M9K count is in the full report, not the summary, and it is the figure
# that actually decides whether this fits alongside the rest of the core.
Get-Content (Join-Path $work "output_files\hx_stream_synth.fit.rpt") |
    Select-String -Pattern "; M9Ks\s+;" | Select-Object -First 1 |
    ForEach-Object { "fit: M9Ks " + (($_ -split ';')[2]).Trim() }

$sta = Get-Content (Join-Path $work "output_files\hx_stream_synth.sta.summary")
$setup = @($sta | Select-String -Pattern "^Type\s*:.*Setup" -Context 0,1 |
    ForEach-Object { [double]($_.Context.PostContext[0] -replace '.*:\s*', '') })
$hold  = @($sta | Select-String -Pattern "^Type\s*:.*Hold" -Context 0,1 |
    ForEach-Object { [double]($_.Context.PostContext[0] -replace '.*:\s*', '') })
"timing @ 96 MHz: worst setup slack {0} ns, worst hold slack {1} ns" -f
    ($setup | Measure-Object -Minimum).Minimum, ($hold | Measure-Object -Minimum).Minimum
