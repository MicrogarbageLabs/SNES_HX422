<#
  new-project.ps1 -- start a game from a template.

    .\devkit\new-project.ps1 mygame                  # from templates\game
    .\devkit\new-project.ps1 mygame -From minimal
    .\devkit\new-project.ps1 mygame -From sprites
    .\devkit\new-project.ps1 mygame -Title "MY GAME"

  Copies devkit\templates\<From> to devkit\projects\<name> and puts the
  title (21 characters at most, the ROM header's NAME) into its hdr.asm.
  Then:
    .\devkit\build.ps1 projects\mygame

  Public domain (CC0). No warranty.
#>
param(
    [Parameter(Mandatory = $true, Position = 0)] [string] $Name,
    [string] $From = "game",
    [string] $Title
)
$ErrorActionPreference = "Stop"
$devkit = Split-Path -Parent $MyInvocation.MyCommand.Path

if ($Name -notmatch '^[A-Za-z0-9_]{1,24}$') { throw "the name '$Name' must be letters, digits and _ (it's also the ROM's file name)" }
$tpl = Join-Path $devkit "templates\$From"
if (-not (Test-Path (Join-Path $tpl "main.c"))) {
    $have = (Get-ChildItem (Join-Path $devkit "templates") -Directory | ForEach-Object { $_.Name }) -join ", "
    throw "no template '$From' (there are: $have)"
}
$dst = Join-Path $devkit "projects\$Name"
if (Test-Path $dst) { throw "$dst already exists" }

if (-not $Title) { $Title = $Name.Replace("_", " ") }
$Title = $Title.ToUpper()
if ($Title.Length -gt 21) { throw "the title is $($Title.Length) characters; the header holds 21" }
if ($Title -notmatch '^[ -~]*$' -or $Title.Contains('"')) { throw "the title must be plain ASCII, no quotes" }

New-Item -ItemType Directory -Force (Join-Path $devkit "projects") | Out-Null
Copy-Item $tpl $dst -Recurse
$hdr = Join-Path $dst "hdr.asm"
$s = [IO.File]::ReadAllText($hdr)
$s = [regex]::Replace($s, '(?m)^(\s*NAME\s+)"[^"]*"', ('${1}"' + $Title.PadRight(21) + '"'))
[IO.File]::WriteAllText($hdr, $s, (New-Object Text.UTF8Encoding $false))
Write-Host "new-project: $dst (from $From, title `"$Title`")" -ForegroundColor Cyan
$how = if ($env:HX422_DEVKIT) { "hx-build $Name" } else { ".\devkit\build.ps1 $Name" }
Write-Host "new-project: build it with $how" -ForegroundColor Cyan
