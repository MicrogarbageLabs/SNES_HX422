#!/bin/sh
# run-test.sh -- build and run the actor engine's golden-model self-test.
#
# Pairwise collision uses HX-421's hx421_mask.c and the built collider's
# collide_ref.c (both from ../../collider/ref, unchanged).
# Run from PowerShell with a space-free TMP (MSYS2 cc1 quirk):
#   $env:TMP=$env:TEMP='C:\mgtmp'; & C:\msys64\usr\bin\bash.exe fpga/cores/actor/ref/run-test.sh
set -e
export PATH=/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH
cd "$(cd "$(dirname "$0")" && pwd)"
C=../../collider/ref
gcc -O2 -Wall -Wextra -I. -I$C actor_test.c actor_ref.c actor_sweep.c $C/hx421_mask.c $C/collide_ref.c \
    -o actor_test.exe
./actor_test.exe
