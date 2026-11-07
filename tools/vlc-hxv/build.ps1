# Build libhxv_plugin.dll, the VLC 3.0 plugin for HX-422 .hxv clips (hxv.c).
#
#   .\tools\vlc-hxv\build.ps1             build into build\vlc-hxv\plugins\demux
#   .\tools\vlc-hxv\build.ps1 -Install    and copy into VLC's own plugins\demux (asks for admin)
#
# The SDK (headers + import libs) must match the installed VLC, so it comes
# from the official win64 7z of that version, fetched once into C:\mgtmp\vlcsdk.
# Needs MSYS2 mingw64 gcc and 7-Zip.
param([switch]$Install, [string]$Vlc = "C:\Program Files\VideoLAN\VLC")
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Resolve-Path "$here\..\.."

$ver = ((Get-Content "$Vlc\NEWS.txt" -TotalCount 1) -replace '.* and ([0-9.]+):.*', '$1')
$sdkRoot = "C:\mgtmp\vlcsdk"
$sdk = "$sdkRoot\vlc-$ver\sdk"
if (-not (Test-Path "$sdk\lib\libvlccore.lib")) {
    New-Item -ItemType Directory -Force $sdkRoot | Out-Null
    $z = "$sdkRoot\vlc-$ver-win64.7z"
    if (-not (Test-Path $z)) {
        Write-Host "fetching the VLC $ver SDK"
        & curl.exe -sSLf -o $z "https://download.videolan.org/pub/videolan/vlc/$ver/win64/vlc-$ver-win64.7z"
        if ($LASTEXITCODE) { throw "download failed" }
    }
    & "C:\Program Files\7-Zip\7z.exe" x -y "-o$sdkRoot" $z "vlc-$ver/sdk/*" | Out-Null
}

$out = "$root\build\vlc-hxv\plugins\demux"
New-Item -ItemType Directory -Force $out | Out-Null
$env:PATH = "C:\msys64\mingw64\bin;$env:PATH"
if (-not $env:TMP -or $env:TMP -match ' ') { $env:TMP = "C:\mgtmp"; $env:TEMP = "C:\mgtmp" }
& gcc -std=gnu11 -O2 -Wall -shared -static-libgcc `
    -D__PLUGIN__ "-DMODULE_STRING=\`"hxv\`"" -DMODULE_NAME=hxv -D_FILE_OFFSET_BITS=64 `
    -I "$sdk\include\vlc\plugins" "$here\hxv.c" `
    -L "$sdk\lib" -lvlccore -o "$out\libhxv_plugin.dll"
if ($LASTEXITCODE) { throw "gcc failed" }
Write-Host "built $out\libhxv_plugin.dll (VLC $ver)"

if ($Install) {
    $dst = "$Vlc\plugins\demux"
    $cmd = "Copy-Item -Force '$out\libhxv_plugin.dll' '$dst'; & '$Vlc\vlc-cache-gen.exe' '$Vlc\plugins'"
    Start-Process powershell -Verb RunAs -Wait -ArgumentList "-NoProfile", "-Command", $cmd
    Write-Host "installed into $dst (plugin cache regenerated)"
} else {
    Write-Host "run without installing:  `$env:VLC_PLUGIN_PATH = '$root\build\vlc-hxv\plugins'; & '$Vlc\vlc.exe' clip.hxv"
}
