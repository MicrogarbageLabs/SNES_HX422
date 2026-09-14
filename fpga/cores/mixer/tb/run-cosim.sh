#!/bin/sh
# run-cosim.sh -- co-simulate hx_mixer_bram.v against the real mixer_render.
#
#   8 channels  : HX-421's gen_mix_vectors.c scene, unchanged -> proves the
#                 BRAM-state engine matches the HX-421 engine it replaces
#  16 channels  : gen_mix16_vectors.c, the HX-422 audio layout + stress voices
# each at read latency 1 / 7 / 12 cycles; every frame must be bit-exact.
#
# The golden model is HX-421's engine/audio/audio_mixer.c, copied unchanged
# into ../ref. Run from PowerShell with a Windows TMP (MSYS2 cc1 quirk):
#   $env:TMP=$env:TEMP='C:\mgtmp'; & C:\msys64\usr\bin\bash.exe fpga/cores/mixer/tb/run-cosim.sh
set -e
export PATH=/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH
cd "$(cd "$(dirname "$0")" && pwd)"
mkdir -p vec
REF=../ref
GOLD="$REF/audio/audio_mixer.c $REF/containers/ring_buffer.c"

gcc -O2 -std=c99 -I$REF -o gen_mix8.exe  gen_mix_vectors.c   $GOLD
gcc -O2 -std=c99 -I$REF -o gen_mix16.exe gen_mix16_vectors.c $GOLD
./gen_mix8.exe  vec/mix8.txt
./gen_mix16.exe vec/mix16.txt

RTL="../hx_cubic.v ../hx_lerp.v ../hx_scale.v ../hx_finalize.v ../hx_produce.v ../hx_mixer_bram.v"
iverilog -g2012 -Ptb_mixer_bram.N=8  -Ptb_mixer_bram.CHW=3 -o mix8_sim  $RTL tb_mixer_bram.v
iverilog -g2012 -Ptb_mixer_bram.N=16 -Ptb_mixer_bram.CHW=4 -o mix16_sim $RTL tb_mixer_bram.v

fail=0
for cfg in "mix8_sim vec/mix8.txt" "mix16_sim vec/mix16.txt"; do
  set -- $cfg
  for lat in 1 7 12; do
    out=$(vvp -n "$1" "+VEC=$2" "+LAT=$lat" | grep -E "co-sim|^RESULT|^MISMATCH|^POSFAIL|FATAL")
    echo "$out"
    echo "$out" | grep -qE "RESULT: FAIL|MISMATCH|POSFAIL|FATAL" && fail=1
  done
done

if [ "$fail" -eq 0 ]; then
  echo "COSIM PASS: hx_mixer_bram bit-exact to mixer_render at 8 and 16 channels, latency 1/7/12"
else
  echo "COSIM FAIL"
  exit 1
fi
