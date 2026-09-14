#!/bin/sh
# run-cosim.sh -- co-simulate hx_collider.v against the C golden model.
#
# The golden is collide_ref.c on top of HX-421's hx421_mask.c (unchanged).
# gen_vectors builds the scenes; every case must match byte for byte.
# Icarus Verilog. Run from PowerShell with a Windows TMP (MSYS2 cc1 quirk):
#   $env:TMP=$env:TEMP='C:\mgtmp'; & C:\msys64\usr\bin\bash.exe fpga/cores/collider/tb/run-cosim.sh
set -e
export PATH=/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH
cd "$(cd "$(dirname "$0")" && pwd)"
mkdir -p vec

gcc -O2 -Wall -I../ref gen_vectors.c ../ref/collide_ref.c ../ref/hx421_mask.c -o gen_vectors.exe
./gen_vectors.exe | tail -1

iverilog -g2012 -Wall -o collider_sim hx_collider_tb.v ../hx_collider.v

ncases=$(cat vec/ncases.txt)
fail=0
c=0
while [ "$c" -lt "$ncases" ]; do
  out=$(vvp -n collider_sim +case=$c | grep -E "^(case|FAIL)")
  echo "$out"
  echo "$out" | grep -q "FAIL" && fail=1
  c=$((c + 1))
done

if [ "$fail" -eq 0 ]; then
  echo "COSIM PASS: $ncases cases bit-exact against collide_ref.c"
else
  echo "COSIM FAIL"
  exit 1
fi
