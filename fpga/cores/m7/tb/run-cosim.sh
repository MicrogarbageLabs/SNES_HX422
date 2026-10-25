#!/bin/sh
# run-cosim.sh -- co-simulate hx_m7.v against the mode 7 unit's golden model
# (ref/m7_ref.c): gen_vectors builds the cases and the golden results; every
# register, table byte and point result must match.
#   $env:TMP=$env:TEMP='C:\mgtmp'; & C:\msys64\usr\bin\bash.exe fpga/cores/m7/tb/run-cosim.sh
set -e
export PATH=/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH
export TMP=C:/mgtmp TEMP=C:/mgtmp TMPDIR=C:/mgtmp
cd "$(cd "$(dirname "$0")" && pwd)"
R=../ref
mkdir -p vec
(cd .. && python3 m7asm.py m7.asm m7_ucode.hex m7_rf.hex)
gcc -O2 -Wall -I$R gen_vectors.c $R/m7_ref.c -lm -o gen_vectors.exe
./gen_vectors.exe
iverilog -g2012 -Wall -o m7_sim hx_m7_tb.v ../hx_m7.v ../../actor/hx_ae_ram.v
out=$(vvp -n m7_sim | grep -E "^(PASS|FAIL)")
echo "$out"
echo "$out" | grep -q "^PASS" || { echo "COSIM FAIL"; exit 1; }
echo "COSIM PASS"
