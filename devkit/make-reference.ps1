<#
  make-reference.ps1 -- write docs\reference.md: every public call, from the
  headers themselves, so it can't drift from them.

    .\devkit\make-reference.ps1
    .\devkit\make-reference.ps1 -Sdk build\kit\sdk -Out build\kit\docs\reference.md

  package.ps1 runs it for the kit. Run it after changing a header.

  Public domain (CC0). No warranty.
#>
param([string] $Sdk, [string] $Out)
$ErrorActionPreference = "Stop"
$devkit = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Split-Path -Parent $devkit
if (-not $Sdk) { $Sdk = Join-Path $repo "snes" }
if (-not $Out) { $Out = Join-Path $repo "docs\reference.md" }

$headers = @(
    @{ f = "hxrt\hx422.h";     t = "The runtime: boot, pads, vblank, files, actors, multiplier, text" },
    @{ f = "hxaudio\hx_cmd.h"; t = "Loading, and PSRAM placement" },
    @{ f = "hxaudio\hx_audio.h"; t = "Start-up" },
    @{ f = "hxaudio\hx_sfx.h"; t = "Sound effects" },
    @{ f = "hxaudio\hx_bank.h"; t = "The sound bank" },
    @{ f = "hxaudio\hx_stream.h"; t = "Music and voice lines" },
    @{ f = "hxaudio\hx_fx.h";  t = "Echo and reverb" },
    @{ f = "hxaudio\hx_frame.h"; t = "The frame, the data region and collision" },
    @{ f = "hxaudio\hx_fmv.h"; t = "Video" },
    @{ f = "hxaudio\hx_map.h"; t = "Overhead maps" },
    @{ f = "hxaudio\hx_area.h"; t = "Areas" }
)

$o = New-Object System.Collections.Generic.List[string]
$o.Add("# Reference")
$o.Add("")
$o.Add("Every public call, generated from the headers by ``make-reference.ps1``. The comments above each")
$o.Add("group in the header say how the calls fit together; [api.md](api.md) is the place to start.")
$seen = New-Object 'System.Collections.Generic.HashSet[string]'
foreach ($h in $headers) {
    $path = Join-Path $Sdk $h.f
    if (-not (Test-Path $path)) { continue }
    $rows = @()
    foreach ($l in [IO.File]::ReadAllLines($path)) {
        # a prototype, an extern, or a lower-case macro: one line each
        $m = [regex]::Match($l, '^(?:extern\s+)?(?:const\s+)?(?:void|u8|u16|u32|s16|s32|int)\s+\*?(hx_[a-z0-9_]+)[\(\[;,].*?;?\s*(?:/\*\s*(.*?)\s*\*/)?\s*$')
        if (-not $m.Success) { $m = [regex]::Match($l, '^#define\s+(hx_[a-z0-9_]+)(\(.*?\))\s') }
        if (-not $m.Success) { continue }
        $name = $m.Groups[1].Value
        if (-not $seen.Add($name)) { continue }
        $sig = ($l -replace '/\*.*$', '').Trim() -replace '^#define\s+', ''
        if ($l.StartsWith('#define')) { $sig = "$name$($m.Groups[2].Value)" ; $note = "a macro" } else { $note = $m.Groups[2].Value }
        $rows += "| ``$($sig -replace '\|', '\|')`` | $($note -replace '\|', '\|') |"
    }
    if ($rows.Count -eq 0) { continue }
    $o.Add("")
    $o.Add("## $($h.t)")
    $o.Add("")
    $o.Add("``$($h.f -replace '^.*\\', '')``")
    $o.Add("")
    $o.Add("| Call | |")
    $o.Add("|---|---|")
    foreach ($r in $rows) { $o.Add($r) }
}
[IO.File]::WriteAllLines($Out, [string[]] $o, (New-Object Text.UTF8Encoding $false))
Write-Host "make-reference: $($seen.Count) names -> $Out" -ForegroundColor Cyan
