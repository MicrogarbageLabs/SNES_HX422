#!/bin/sh
# build-firmware.sh -- build the HX-422 FXPak Pro (mk3, STM32F401) firmware.
#
# Stock sd2snes firmware plus firmware/sd2snes-hx422.patch, which only
# registers the HX-422 core: a ROM whose header says map $30 + carttype $E3
# loads /sd2snes/fpga_hx422.bi3. Every other ROM behaves exactly as on stock.
#
# Built OUT OF TREE: the pinned submodule is exported (git archive) into
# build/firmware/, patched and compiled there, so third_party/sd2snes is never
# modified. Output goes to build/sd/sd2snes/firmware.stm (+ firmware.img).
#
# Prerequisite: the embedded boot core (cfgware) at
#   build/firmware/verilog/sd2snes_mini/fpga_mini.bi3
# made by:  powershell tools\build-fpga.ps1 -Core mini
#
# Run from PowerShell so native cc1 sees a Windows-style TMP:
#   $env:TMP=$env:TEMP='C:\mgtmp'; & C:\msys64\usr\bin\bash.exe firmware/build-firmware.sh
set -e
export PATH=/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH
mkdir -p /c/mgtmp
export TMPDIR=/c/mgtmp
: "${TMP:=C:/mgtmp}"; : "${TEMP:=C:/mgtmp}"; export TMP TEMP

command -v git >/dev/null 2>&1 || {
  for g in "/c/Program Files/Git/cmd" "/c/Program Files/Git/bin"; do
    [ -x "$g/git.exe" ] && { PATH="$g:$PATH"; break; }
  done
}
command -v git >/dev/null 2>&1 || { echo "!! git not found (need Git for Windows)"; exit 1; }
command -v arm-none-eabi-gcc >/dev/null 2>&1 || { echo "!! arm-none-eabi-gcc not found (MSYS2 mingw64)"; exit 1; }

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/.." && pwd)
sub="$repo/third_party/sd2snes"
out="$repo/build/firmware"
sd="$repo/build/sd/sd2snes"
cfgware="$out/verilog/sd2snes_mini/fpga_mini.bi3"

[ -f "$sub/src/Makefile" ] || { echo "!! submodule not checked out: git submodule update --init"; exit 1; }
[ -f "$cfgware" ] || { echo "!! missing $cfgware -- run: powershell tools\\build-fpga.ps1 -Core mini"; exit 1; }

echo "=== export pristine src/ + utils/ from the submodule ($(git -C "$sub" rev-parse --short HEAD)) ==="
rm -rf "$out/src" "$out/utils"
mkdir -p "$out"
# autocrlf off: export the LF blobs as stored, so the LF patch applies exactly.
git -C "$sub" -c core.autocrlf=false archive HEAD src utils | tar -x -C "$out"

echo "=== apply sd2snes-hx422.patch ==="
# build/firmware sits inside this repo's worktree; the ceiling stops git from
# discovering it, so `git apply` acts as a plain patch tool relative to $out.
# autocrlf off: outside a repo git still honours the user's global
# core.autocrlf and would write the patched files back with CRLF.
( cd "$out" && GIT_CEILING_DIRECTORIES="$(cygpath -m "$repo/build")" \
    git -c core.autocrlf=false apply -v "$(cygpath -m "$here/sd2snes-hx422.patch")" )

echo "=== our own firmware sources into the build tree ==="
# The stream arbiter and the lane bookkeeping are OURS, not patches against
# stock, so they are versioned in firmware/audio/ and copied in. Keeping them
# out of the patch is what lets them be host-tested with no firmware tree at
# all -- tools/hx422_stream_test.c and tools/hx422_lanes_test.c -- and the
# failures in both are off-by-ones at a wrap, which cost a cart session each
# to find on hardware and a second to find on a PC.
cp "$here/audio/hx422_stream.c" "$here/audio/hx422_stream.h" "$here/audio/hx422_lanes.c" "$here/audio/hx422_lanes.h" "$out/src/"

echo "=== host helpers (bin2c for cfgware, genhdr for the firmware header) ==="
gcc -O2 -o "$out/utils/bin2c" "$out/utils/bin2c.c"
gcc -O2 -o "$out/src/utils/genhdr" "$out/src/utils/genhdr.c"

echo "=== make CONFIG=config-mk3-stm32 ==="
cd "$out/src"
# VERSION='*' stamps a build timestamp, so the SD updater always reflashes
# (a same-version file is skipped) and the menu shows which build is live.
make CONFIG=config-mk3-stm32 VERSION='*'

mkdir -p "$sd"
cp obj-mk3-stm32/firmware.stm "$sd/firmware.stm"
cp obj-mk3-stm32/firmware.stm "$sd/firmware.img"
echo
echo "=== built $(cat .ARG_VERSION) ==="
ls -la "$sd/firmware.stm" "$sd/firmware.img"
