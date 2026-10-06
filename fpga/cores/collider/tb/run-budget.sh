#!/bin/sh
# run-budget.sh -- how long the 65816 must stay parked for the collider.
#
# Answers one architecture question. Cycle stealing does not work on this
# cart (bringup.md: tried three ways, a single engine access kills the CPU),
# so every PSRAM engine is release-gated and its cost is frame time the game
# does not get. Those costs are serialized and they accumulate as engines
# are added, whereas moving game logic into WRAM costs a flat 1.335x on CPU
# but lets the engines run concurrently. The crossover is total engine time
# against about a third of the game's own CPU time, so the decision needs
# this number rather than an estimate.
#
# Run from PowerShell with a Windows TMP (MSYS2 cc1 quirk):
#   $env:TMP=$env:TEMP='C:\mgtmp'; & C:\msys64\usr\bin\bash.exe fpga/cores/collider/tb/run-budget.sh
set -e
export PATH=/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH
export TMP=C:/mgtmp TEMP=C:/mgtmp TMPDIR=C:/mgtmp
cd "$(cd "$(dirname "$0")" && pwd)"
mkdir -p vec

#  96 MHz core, and an NTSC frame is 16,639 us. LAT is the PSRAM access
#  length in clocks: hx_eng_psram.v has CYCLE_LEN = 7, and a release-gated
#  engine has the memory to itself, so 7 is the honest figure. The sweep at
#  the end shows what contention would cost if that assumption breaks.
CLK_MHZ=96
FRAME_US=16639
LAT=${LAT:-7}

gcc -O2 -Wall -I../ref gen_budget.c ../ref/collide_ref.c ../ref/hx421_mask.c -o gen_budget.exe
./gen_budget.exe | tail -1
iverilog -g2012 -Wall -o collider_sim hx_collider_tb.v ../hx_collider.v

n=$(cat vec/nbud.txt)

echo
echo "collider frame budget, PSRAM access = $LAT clocks at ${CLK_MHZ} MHz"
echo "  actors  density  contacts   reads   cycles       us   % frame"
echo "  ------  -------  --------  ------  -------  -------  --------"

c=0
while [ "$c" -lt "$n" ]; do
  out=$(vvp -n collider_sim +pfx=bud +case=$c +lat=$LAT | grep -E "^(case|FAIL)")
  case "$out" in
    *FAIL*) echo "$out"; echo "BUDGET FAIL: the engine did not match the golden"; exit 1 ;;
  esac
  #  case 3: n=16 contacts=5 overflow=0 cycles=12345 reads=678 OK
  na=$(echo "$out" | sed -n 's/.* n=\([0-9]*\) .*/\1/p')
  ct=$(echo "$out" | sed -n 's/.*contacts=\([0-9]*\) .*/\1/p')
  cy=$(echo "$out" | sed -n 's/.*cycles=\([0-9]*\) .*/\1/p')
  rd=$(echo "$out" | sed -n 's/.*reads=\([0-9]*\).*/\1/p')
  if [ $((c % 2)) -eq 0 ]; then dens=SPREAD; else dens=DENSE; fi
  us=$((cy / CLK_MHZ))
  pct=$((cy * 1000 / CLK_MHZ / FRAME_US))        # tenths of a percent
  printf "  %6s  %-7s  %8s  %6s  %7s  %7s  %5s.%s%%\n" \
         "$na" "$dens" "$ct" "$rd" "$cy" "$us" "$((pct / 10))" "$((pct % 10))"
  c=$((c + 1))
done

echo
echo "  A frame is ${FRAME_US} us. Audio at 14 voices is about 1,000 us of"
echo "  window on top of whatever this costs, and the metatile fetcher (T12),"
echo "  copy engine staging (T5) and scaler (T15) all draw on the same"
echo "  serialized budget."
echo
echo "contention sensitivity, worst scene (n=64 DENSE):"
echo "  access clocks       us   % frame"
echo "  -------------  -------  --------"
for L in 1 7 14 21; do
  out=$(vvp -n collider_sim +pfx=bud +case=$((n - 1)) +lat=$L | grep -E "^case")
  cy=$(echo "$out" | sed -n 's/.*cycles=\([0-9]*\) .*/\1/p')
  pct=$((cy * 1000 / CLK_MHZ / FRAME_US))
  printf "  %13s  %7s  %5s.%s%%\n" "$L" "$((cy / CLK_MHZ))" "$((pct / 10))" "$((pct % 10))"
done
echo
echo "BUDGET OK: $n scenes, all bit-exact against collide_ref.c"
