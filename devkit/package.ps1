<#
  package.ps1 -- make the devkit zip: unzip it and go, nothing else to install.

    .\devkit\package.ps1
    .\devkit\package.ps1 -Version 0.2 -NoTest

  Writes build\devkit\HX422-devkit-<version>.zip. Inside: the build scripts,
  the double-click shell, the templates, the runtime and libraries (sdk\),
  the compiler (tools\816-tcc), the assembler, linker and asset tools
  (tools\pvsneslib), the core and firmware (core\), the API docs and every
  tool's licence (licenses\).

  It takes the compiler from the 816-tcc fork next to the repo (build that
  first), and the core and firmware from build\sd\sd2snes. Then it unzips the
  result into a folder with a space in its name, with the tools taken off
  the PATH and the repo out of reach, and builds every template and a new
  project from it, so the zip is known to stand on its own (-NoTest skips
  this). With MSYS2's ffmpeg on the machine, it encodes a clip in both modes
  from the zip too.

  The FMV tools are compiled here (MSYS2 gcc, static) and go in tools\fmv,
  laid out like the repo so the scripts run unchanged. The 240x200 encoder
  comes from the HX-421 checkout next to the repo, branch fmv-height-option.

  Public domain (CC0). No warranty.
#>
param(
    [string] $Version = (Get-Date).ToString("yyyy.MM.dd"),
    [string] $Pvsneslib = $(if ($env:PVSNESLIB_HOME) { $env:PVSNESLIB_HOME } else { Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) "pvsneslib_450_64b_windows\pvsneslib" }),
    [string] $Fork,
    [string] $Hx421,
    [switch] $NoTest
)
$ErrorActionPreference = "Stop"
$devkit = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Split-Path -Parent $devkit
if (-not $Fork) { $Fork = Join-Path (Split-Path -Parent $repo) "816-tcc" }
if (-not $Hx421) { $Hx421 = Join-Path (Split-Path -Parent $repo) "SNES_HX_421" }
function Step($m) { Write-Host "package: $m" -ForegroundColor Cyan }

$name = "HX422-devkit-$Version"
$outdir = Join-Path $repo "build\devkit"
$stage = Join-Path $outdir $name
$zip = "$stage.zip"

function Need($p, $what) { if (-not (Test-Path $p)) { throw "$what is missing: $p" } }
Need (Join-Path $Fork "816-tcc.exe") "the fork's compiler (build it)"
Need (Join-Path $Fork "tools\816-opt\816-opt.exe") "the fork's 816-opt (make opt)"
Need (Join-Path $Pvsneslib "devkitsnes\bin\wla-65816.exe") "PVSnesLib"
foreach ($f in "fpga_hx422.bi3", "firmware.img", "firmware.stm") { Need (Join-Path $repo "build\sd\sd2snes\$f") "the core" }
Need (Join-Path $Hx421 "tools\hx421_fmv_encode.c") "the HX-421 repo (branch fmv-height-option)"
$gcc = "C:\msys64\mingw64\bin\gcc.exe"
Need $gcc "MSYS2 mingw64 gcc"

function Copy-To($src, $dst) {
    New-Item -ItemType Directory -Force (Split-Path -Parent $dst) | Out-Null
    Copy-Item $src $dst -Recurse -Force
}

Step "staging $name"
New-Item -ItemType Directory -Force $outdir | Out-Null
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
if (Test-Path $zip) { Remove-Item $zip -Force }
New-Item -ItemType Directory -Force $stage | Out-Null

# the kit itself. The tools and core READMEs below are for the repo's empty
# folders: in the kit those are full, so it gets its own words
foreach ($f in "build.ps1", "new-project.ps1", "shell.ps1", "make-reference.ps1", "hx-map.ps1", "hx-area.ps1", "hxmap.cs", "HX422 Shell.bat", "README.md") {
    Copy-Item -LiteralPath (Join-Path $devkit $f) (Join-Path $stage $f)
}
Copy-Item (Join-Path $devkit "templates") (Join-Path $stage "templates") -Recurse
Copy-To (Join-Path $devkit "projects\README.md") (Join-Path $stage "projects\README.md")
New-Item -ItemType Directory -Force (Join-Path $stage "tools") | Out-Null
[IO.File]::WriteAllLines((Join-Path $stage "tools\README.md"), [string[]]@(
    '# tools',
    '',
    '| Folder | What''s in it |',
    '|---|---|',
    '| `816-tcc` | The compiler and optimizer. `816-tcc\Readme.md` is their manual. |',
    '| `pvsneslib` | The assembler and linker, and the asset tools (`gfx4snes`, `snesbrr`, `smconv`). |',
    '',
    '| `fmv` | The video encoders and the loudness tool, behind `hx-encode` and `hx-loudness`. |',
    '| `SNES_HX_421` | The tile encoder of the 240x200 video mode. |',
    '| `ffmpeg` | Empty until you add `ffmpeg.exe` and `ffprobe.exe`, which video and loudness need. |',
    '',
    'The shell puts them on its path.'
), (New-Object Text.UTF8Encoding $false))

# the runtime and libraries
Copy-To (Join-Path $repo "snes\hxrt") (Join-Path $stage "sdk\hxrt")
Copy-To (Join-Path $repo "snes\hxaudio") (Join-Path $stage "sdk\hxaudio")
# (the build writes its own, first on the include path)
Remove-Item (Join-Path $stage "sdk\hxrt\build_id.h") -Force

# the core
foreach ($f in "fpga_hx422.bi3", "firmware.img", "firmware.stm") {
    Copy-To (Join-Path $repo "build\sd\sd2snes\$f") (Join-Path $stage "core\$f")
}
[IO.File]::WriteAllLines((Join-Path $stage "core\README.md"), [string[]]@(
    '# core',
    '',
    'The HX-422''s FPGA core and the FXPak Pro firmware. Every build copies them to `out\sd\sd2snes`. The',
    'firmware loads the core for any ROM whose header says map `$31`, carttype `$E3`.',
    '',
    'A game checks for the core at start-up: `hx_sig_ok` and `hx_core_rev`.'
), (New-Object Text.UTF8Encoding $false))

# the compiler
$t = Join-Path $stage "tools\816-tcc"
Copy-To (Join-Path $Fork "816-tcc.exe") (Join-Path $t "816-tcc.exe")
Copy-To (Join-Path $Fork "tools\816-opt\816-opt.exe") (Join-Path $t "tools\816-opt\816-opt.exe")
Copy-To (Join-Path $Fork "lib816\libtcc.asm") (Join-Path $t "lib816\libtcc.asm")
Copy-To (Join-Path $Fork "Readme.md") (Join-Path $t "Readme.md")
Copy-To (Join-Path $Fork "tools\816-opt\README.md") (Join-Path $t "tools\816-opt\README.md")

# the video and audio tools: the scripts, compiled tools and subtitle font in
# the repo's layout, so they find each other as they do there. No sources:
# they use what's built
Step "compiling the FMV tools"
$f = Join-Path $stage "tools\fmv"
foreach ($s in "encode-hxv.ps1", "encode-fmv2l.ps1", "hx-audio-level.ps1", "audio-loudness.ps1", "wav-loop.ps1") {
    Copy-To (Join-Path $repo "tools\$s") (Join-Path $f "tools\$s")
}
Copy-To (Join-Path $repo "third_party\shinonome\shnm12u.bdf") (Join-Path $f "third_party\shinonome\shnm12u.bdf")
New-Item -ItemType Directory -Force (Join-Path $f "build"), (Join-Path $stage "tools\ffmpeg"), (Join-Path $stage "tools\SNES_HX_421\engine\build") | Out-Null
[IO.File]::WriteAllText((Join-Path $stage "tools\ffmpeg\README.md"), "Put ffmpeg.exe and ffprobe.exe here: the main README's section on video says where to get them.`r`n")
Copy-To (Join-Path $Hx421 "tools\encode-fmv.ps1") (Join-Path $stage "tools\SNES_HX_421\tools\encode-fmv.ps1")
$oldPath = $env:PATH; $oldTmp = $env:TMP
$env:PATH = "C:\msys64\mingw64\bin;$env:PATH"; $env:TMP = Join-Path $env:SystemDrive "mgtmp"; $env:TEMP = $env:TMP
New-Item -ItemType Directory -Force $env:TMP | Out-Null
$tools = @(
    @{ n = "hx422_fmv2l_encode"; src = "$repo\tools\hx422_fmv2l_encode.c"; out = "$f\build"; fl = @("-std=c11", "-fopenmp") },
    @{ n = "hx422_fmv2l_play"; src = "$repo\tools\hx422_fmv2l_play.c"; out = "$f\build"; fl = @("-std=c11") },
    @{ n = "hx422_fmv2l_pack"; src = "$repo\tools\hx422_fmv2l_pack.c"; out = "$f\build"; fl = @("-std=c11") },
    @{ n = "hx422_subrender"; src = "$repo\tools\hx422_subrender.c"; out = "$f\build"; fl = @("-std=c11") },
    @{ n = "hx422_fmvpack"; src = "$repo\tools\hx422_fmvpack.c"; out = "$f\build"; fl = @("-std=c11") },
    @{ n = "fmv_encode_h200"; src = "$Hx421\tools\hx421_fmv_encode.c"; out = "$stage\tools\SNES_HX_421\engine\build"; fl = @("-DH=200") }
)
try {
    foreach ($t in $tools) {
        $prev = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        & $gcc -O2 -w -static @($t.fl) -o "$($t.out)\$($t.n).exe" $t.src -lm 2>&1 | ForEach-Object { "$_" } | Write-Host
        $code = $LASTEXITCODE
        $ErrorActionPreference = $prev
        if ($code -ne 0) { throw "$($t.n) didn't build" }
    }
} finally { $env:PATH = $oldPath; $env:TMP = $oldTmp; $env:TEMP = $oldTmp }

# the assembler, the linker and the asset tools. Of the library, what a build
# uses: its headers and the compiler helpers
$p = Join-Path $stage "tools\pvsneslib"
Copy-To (Join-Path $Pvsneslib "devkitsnes") (Join-Path $p "devkitsnes")
Copy-To (Join-Path $Pvsneslib "pvsneslib\include") (Join-Path $p "pvsneslib\include")
Copy-To (Join-Path $Pvsneslib "pvsneslib\lib\HiROM_FastROM") (Join-Path $p "pvsneslib\lib\HiROM_FastROM")
Copy-To (Join-Path $Pvsneslib "pvsneslib\pvsneslib_version.txt") (Join-Path $p "pvsneslib\pvsneslib_version.txt")

# the docs
# (not the design histories: lean-audio-architecture.md and
# sram-collision-sfx.md describe plans since changed. Not mode7-unit.md: the
# kit's core is built without that unit)
foreach ($f in "api.md", "file-api.md", "actor-engine.md", "mixer.md", "math-unit.md", "fmv-2layer.md", "map-format.md", "dialogue.md") {
    Copy-To (Join-Path $repo "docs\$f") (Join-Path $stage "docs\$f")
}
& (Join-Path $devkit "make-reference.ps1") -Sdk (Join-Path $stage "sdk") -Out (Join-Path $stage "docs\reference.md")

# the licences, and the source of what's ours and GPL
$l = Join-Path $stage "licenses"
Copy-To (Join-Path $Fork "COPYING") (Join-Path $l "816-tcc-LGPL.txt")
Copy-To (Join-Path $Fork "RELICENSING") (Join-Path $l "816-tcc-RELICENSING.txt")
Copy-To (Join-Path $Pvsneslib "pvsneslib\pvsneslib_license.txt") (Join-Path $l "pvsneslib-license.txt")
Copy-To (Join-Path $repo "third_party\sd2snes\LICENSE") (Join-Path $l "GPL-2.0.txt")
Copy-To (Join-Path $repo "firmware\sd2snes-hx422.patch") (Join-Path $stage "source\sd2snes-hx422.patch")

function GitRev($dir) { $r = & git -C $dir rev-parse --short HEAD 2>$null; if ($r) { $r } else { "unknown" } }
$repoRev = GitRev $repo
$forkRev = GitRev $Fork
$sdRev = & git -C (Join-Path $repo "third_party\sd2snes") rev-parse HEAD 2>$null
$pvVer = (Get-Content (Join-Path $Pvsneslib "pvsneslib\pvsneslib_version.txt") -TotalCount 1)
[IO.File]::WriteAllLines((Join-Path $l "NOTICE.md"), [string[]]@(
    "# What's in this kit, and under what terms",
    "",
    "| Part | Where | Licence |",
    "|---|---|---|",
    "| HX-422 runtime, libraries, templates, build scripts | ``sdk``, ``templates``, top folder | Public domain (CC0), apart from the start-up code's notice in ``sdk/hxrt/crt0.asm`` (zlib) |",
    "| 816-tcc fork, compiler | ``tools/816-tcc/816-tcc.exe`` | LGPL 2.1 (``816-tcc-LGPL.txt``, ``816-tcc-RELICENSING.txt``). Source: https://github.com/MicrogarbageLabs/tcc-6581SUCKS at $forkRev |",
    "| 816-opt | ``tools/816-tcc/tools/816-opt`` | zlib. Source: the same repository |",
    "| libtcc.asm | ``tools/816-tcc/lib816`` | MIT (notice in the file) |",
    "| PVSnesLib and its tools | ``tools/pvsneslib`` | See ``pvsneslib-license.txt``; each tool keeps its own terms. Source: https://github.com/alekmaul/pvsneslib |",
    "| WLA-DX (wla-65816, wlalink) | ``tools/pvsneslib/devkitsnes/bin`` | GPL 2 (``GPL-2.0.txt``). Source: https://github.com/vhelin/wla-dx |",
    "| FXPak Pro firmware, modified | ``core/firmware.*`` | GPL 2 (``GPL-2.0.txt``). Source: https://github.com/mrehkopf/sd2snes at $sdRev plus ``source/sd2snes-hx422.patch``, also in https://github.com/MicrogarbageLabs/SNES_HX422 |",
    "| HX-422 FPGA core | ``core/fpga_hx422.bi3`` | GPL 2 (``GPL-2.0.txt``), as it combines our sources with sd2snes's. Source: https://github.com/MicrogarbageLabs/SNES_HX422 at $repoRev, ``fpga/hx422_lean`` |",
    "| FMV and audio tools | ``tools/fmv``, ``tools/SNES_HX_421`` | Public domain (CC0). Source: the same repository, and https://github.com/MicrogarbageLabs/SNES_HX421 branch fmv-height-option. Linked statically with MinGW-w64's runtime and GCC's libgomp, under the GCC Runtime Library Exception |",
    "| Shinonome subtitle font | ``tools/fmv/third_party/shinonome`` | Public domain |"
), (New-Object Text.UTF8Encoding $false))

[IO.File]::WriteAllLines((Join-Path $stage "version.txt"), [string[]]@(
    "version $Version",
    "hx422 $repoRev",
    "816-tcc $forkRev",
    "pvsneslib $pvVer"
), [Text.Encoding]::ASCII)

# What only makes sense in the repo: the README's section on working there,
# and links to its bring-up notes (the words stay, the link goes)
$rd = Join-Path $stage "README.md"
$t = [IO.File]::ReadAllText($rd)
$t = [regex]::Replace($t, '(?s)## Working from the repo.*?(?=## )', '')
[IO.File]::WriteAllText($rd, $t, (New-Object Text.UTF8Encoding $false))
foreach ($f in Get-ChildItem (Join-Path $stage "docs") -File) {
    $t = [IO.File]::ReadAllText($f.FullName)
    $t = [regex]::Replace($t, '\[([^\]]+)\]\((?:plan|bringup)\.md[^)]*\)', '$1')
    [IO.File]::WriteAllText($f.FullName, $t, (New-Object Text.UTF8Encoding $false))
}

# Every call the docs name must exist: a doc that drifted from the code is
# worse than none. The hardware notes also name Verilog modules, so there
# only what's written as a call counts. And every link must lead somewhere.
$known = New-Object 'System.Collections.Generic.HashSet[string]'
foreach ($f in Get-ChildItem (Join-Path $stage "sdk") -Recurse -File -Include *.h, *.asm, *.c) {
    foreach ($m in [regex]::Matches([IO.File]::ReadAllText($f.FullName), '\bhx_[a-z0-9_]+')) { [void] $known.Add($m.Value) }
}
$missing = @()
foreach ($f in @(Get-Item (Join-Path $stage "README.md")) + @(Get-ChildItem (Join-Path $stage "docs") -File)) {
    $text = [IO.File]::ReadAllText($f.FullName)
    $strict = $f.Name -in "README.md", "api.md", "file-api.md"
    foreach ($m in [regex]::Matches($text, '`[^`\n]*`')) {
        foreach ($n in [regex]::Matches($m.Value, $(if ($strict) { '\bhx_[a-z0-9_]+' } else { '\bhx_[a-z0-9_]+(?=\()' }))) {
            if (-not $known.Contains($n.Value) -and $n.Value -notmatch '_$') { $missing += "$($f.Name): $($n.Value)" }
        }
    }
    foreach ($m in [regex]::Matches($text, '\]\(([^)#:]+\.md)\)')) {
        if (-not (Test-Path (Join-Path $f.DirectoryName $m.Groups[1].Value))) { $missing += "$($f.Name): link to $($m.Groups[1].Value)" }
    }
}
if ($missing.Count) { throw "the docs name what doesn't exist:`n  " + (($missing | Sort-Object -Unique) -join "`n  ") }
Step "docs checked against the SDK"

Step "zipping"
Add-Type -AssemblyName System.IO.Compression.FileSystem
[IO.Compression.ZipFile]::CreateFromDirectory($stage, $zip, [IO.Compression.CompressionLevel]::Optimal, $true)
Step ("{0} ({1:N1} MB)" -f $zip, ((Get-Item $zip).Length / 1MB))

if ($NoTest) { return }

# ---- does the zip stand on its own? ----
$tmp = Join-Path $env:TEMP "hx kit test"
if (Test-Path $tmp) { Remove-Item $tmp -Recurse -Force }
New-Item -ItemType Directory -Force $tmp | Out-Null
Step "testing it in $tmp"
[IO.Compression.ZipFile]::ExtractToDirectory($zip, $tmp)
$kit = Join-Path $tmp $name
$test = @'
param($kit)
$ErrorActionPreference = "Stop"
$env:PVSNESLIB_HOME = $null
$env:HX_TCC = $null
$env:PATH = "$env:SystemRoot\System32;$env:SystemRoot\System32\WindowsPowerShell\v1.0"
. (Join-Path $kit "shell.ps1") | Out-Null
foreach ($c in "816-tcc", "816-opt", "wla-65816", "wlalink", "gfx4snes", "snesbrr") {
    $g = Get-Command $c -ErrorAction Stop
    if (-not $g.Source.StartsWith($kit)) { throw "$c came from $($g.Source)" }
}
hx-build templates\minimal
hx-build templates\game
hx-build templates\sprites
hx-build templates\saves
hx-build templates\actors
hx-build templates\fmv
hx-build templates\maps
hx-build templates\zone
hx-build templates\crowd
$w = New-Object IO.MemoryStream
$bw = New-Object IO.BinaryWriter $w
$bw.Write([Text.Encoding]::ASCII.GetBytes("RIFF")); $bw.Write([uint32] 40044); $bw.Write([Text.Encoding]::ASCII.GetBytes("WAVEfmt "))
$bw.Write([uint32] 16); $bw.Write([uint16] 1); $bw.Write([uint16] 1); $bw.Write([uint32] 8000); $bw.Write([uint32] 16000); $bw.Write([uint16] 2); $bw.Write([uint16] 16)
$bw.Write([Text.Encoding]::ASCII.GetBytes("data")); $bw.Write([uint32] 40000); $bw.Write((New-Object byte[] 40000))
[IO.File]::WriteAllBytes((Join-Path $kit "l.wav"), $w.ToArray())
hx-loop (Join-Path $kit "l.wav") -Start 1 -End 2
if ((hx-loop (Join-Path $kit "l.wav")) -notmatch "8000 to 15999") { throw "hx-loop didn't write the loop" }
hx-new kittest -From minimal
hx-build kittest
Set-Location (Join-Path $kit "projects\kittest")
hx-build
foreach ($r in "minimal\minimal.sfc", "game\game.sfc", "sprites\sprites.sfc", "sprites\bg.pic", "sprites\sprites.pal", "saves\saves.sfc",
             "actors\actors.sfc", "actors\actors.frm", "fmv\fmv.sfc", "maps\maps.sfc", "maps\town.hxm", "zone\zone.sfc", "zone\zone.hxm", "crowd\crowd.sfc", "crowd\town.hxm", "maps\bodies.tab", "maps\hero.chr", "maps\hero.pal", "kittest\kittest.sfc") {
    if (-not (Test-Path (Join-Path $kit "out\sd\$r"))) { throw "no $r" }
}
foreach ($f in "fpga_hx422.bi3", "firmware.img", "firmware.stm") {
    if (-not (Test-Path (Join-Path $kit "out\sd\sd2snes\$f"))) { throw "no $f on the card image" }
}
# video from the kit, using only its own tools but for ffmpeg itself. The
# kit has no sources, so nothing here can quietly be compiled
$mingw = "C:\msys64\mingw64\bin"
if (Test-Path "$mingw\ffmpeg.exe") {
    $env:PATH = "$env:PATH;$mingw"
    Set-Location $kit
    & cmd /c "ffmpeg -hide_banner -loglevel error -y -f lavfi -i testsrc2=size=320x240:rate=20:duration=2 -f lavfi -i sine=frequency=440:sample_rate=44100:duration=2 -ac 2 -c:v ffv1 -c:a pcm_s16le clip.mkv"
    if (-not (Test-Path clip.mkv)) { throw "no test clip" }
    hx-encode clip.mkv -Out c192.hxv
    hx-encode clip.mkv -Mode 200 -Out c200.hxv
    foreach ($c in "c192.hxv", "c200.hxv") {
        if (-not (Test-Path $c) -or (Get-Item $c).Length -lt 100000) { throw "no $c" }
    }
    New-Item -ItemType Directory -Force music | Out-Null
    & cmd /c "ffmpeg -hide_banner -loglevel error -y -f lavfi -i sine=frequency=440:sample_rate=44100:duration=3 -ac 2 -c:a pcm_s16le music\t.wav"
    hx-loop music\t.wav -Start 1 -End 2
    hx-loudness music
    $l = Get-ChildItem loud -Recurse -Filter t.wav | Select-Object -First 1
    if (-not $l) { throw "hx-loudness wrote nothing" }
    if ((hx-loop $l.FullName) -notmatch "44100 to 88199") { throw "hx-loudness lost the loop" }
    Write-Host "KIT FMV OK"
}
Write-Host "KIT OK"
'@
$ps = Join-Path $tmp "test.ps1"
[IO.File]::WriteAllText($ps, $test)
$log = Join-Path $outdir "$name-test.log"
$prev = $ErrorActionPreference
$ErrorActionPreference = "Continue"
try { & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $ps $kit *> $log } finally { $ErrorActionPreference = $prev }
$okk = Select-String -Path $log -Pattern "^KIT OK" -Quiet
if (-not $okk) { Get-Content $log -Tail 25; throw "the zip didn't build on its own: $log" }
$tccs = Select-String -Path $log -Pattern "build: compiler (.*)" | ForEach-Object { $_.Matches[0].Groups[1].Value } | Select-Object -Unique
Step "compiler used: $($tccs -join ', ')"
$fmvOk = if (Select-String -Path $log -Pattern "^KIT FMV OK" -Quiet) { ", video in both modes, and loudness" } else { " (no ffmpeg here: video not tested)" }
Remove-Item $tmp -Recurse -Force
Step "the zip builds on its own: all the templates and a new project$fmvOk"
