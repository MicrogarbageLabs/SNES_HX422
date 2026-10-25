#!/bin/sh
# run-test.sh -- build and run the mode 7 unit's golden-model self-test.
# Run from PowerShell with a space-free TMP (MSYS2 cc1 quirk):
#   $env:TMP=$env:TEMP='C:\mgtmp'; & C:\msys64\usr\bin\bash.exe fpga/cores/m7/ref/run-test.sh
set -e
export PATH=/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH
cd "$(cd "$(dirname "$0")" && pwd)"
gcc -O2 -Wall -Wextra -I. m7_test.c m7_ref.c -lm -o m7_test.exe
./m7_test.exe
