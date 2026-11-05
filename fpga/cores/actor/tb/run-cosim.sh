#!/bin/sh
# run-cosim.sh -- co-simulate hx_actor.v against the actor engine's C golden
# model (ref/actor_ref.c). gen_vectors builds the scenes and the golden OAM
# and results for every frame; every byte must match.
#   $env:TMP=$env:TEMP='C:\mgtmp'; & C:\msys64\usr\bin\bash.exe fpga/cores/actor/tb/run-cosim.sh [group...]
#
# With no argument, runs every case. The cases come in groups, which can be
# run one at a time:
#   draw     sort, camera and edges, fairness, flicker groups, pins, clamp (0-6)
#   walkers  the three walker runs (7-9)
#   chaos    every byte random (10)
#   collide  the 20 random collision scenes and the overflow pile (11-31)
#   coarse   the same on 2x2 cells: 15 scenes and the pile (32-47)
#   modes    the sort modes and locked actors: walkers in depth, shuffle and
#            direct, and a shuffled crowded row (48-51)
# A case number runs just that case. "build" only builds the vectors and the
# sim; "cost" runs the doc's three cost scenes and prints their clock counts.
# "lean" first (run-cosim.sh lean [group...]) builds the lean engine (COLLIDE 0,
# MODES 0) and runs the scenes against the model with collision off and the
# depth sort, in vlean/.
#
# The vectors and the sim are rebuilt only when a source is newer, so the
# groups can run as separate commands, or side by side after a "build".
set -e
export PATH=/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH
export TMP=C:/mgtmp TEMP=C:/mgtmp TMPDIR=C:/mgtmp
cd "$(cd "$(dirname "$0")" && pwd)"
R=../ref
C=../../collider/ref
D=vec
gen_arg=
SIM=actor_sim
DEFS=
[ "$1" = "cost" ] && { D=vcost; gen_arg=cost; shift; }
[ "$1" = "lean" ] && { D=vlean; gen_arg=lean; SIM=actor_sim_lean; DEFS=-DLEAN; shift; }

# ---- build, if anything changed --------------------------------------------
stale() {   # stale TARGET SOURCE...: the target is missing or older than a source
  t=$1; shift
  [ -f "$t" ] || return 0
  [ -n "$(find "$@" -newer "$t" 2>/dev/null)" ]
}
if stale gen_vectors.exe gen_vectors.c $R/actor_ref.c $R/actor_ref.h $R/actor_sweep.c $C/hx421_mask.c; then
  gcc -O2 -Wall -I$R -I$C gen_vectors.c $R/actor_ref.c $R/actor_sweep.c $C/hx421_mask.c -o gen_vectors.exe
fi
if stale $D/ncases.txt gen_vectors.exe; then
  rm -rf "$D"; mkdir -p "$D"
  ./gen_vectors.exe $gen_arg
fi
if stale $SIM hx_actor_tb.v ../hx_actor.v ../hx_ae_sweep.v ../hx_ae_ram.v; then
  iverilog -g2012 -Wall $DEFS -o $SIM hx_actor_tb.v ../hx_actor.v ../hx_ae_sweep.v ../hx_ae_ram.v
fi
[ "$1" = "build" ] && { echo "built: vectors in $D, $SIM"; exit 0; }

# ---- which cases ----------------------------------------------------------------
ncases=$(cat $D/ncases.txt)
if [ $# -eq 0 ] || [ "$D" = vcost ]; then
  cases=$(seq 0 $((ncases - 1)))
  what="$ncases cases"
else
  cases=
  for g in "$@"; do
    case "$g" in
      [0-9]*) cases="$cases $g" ;;
      *) sel=$(awk -v g="$g" '$2 == g { print $1 }' $D/groups.txt)
         [ -n "$sel" ] || { echo "no group \"$g\" (groups: $(awk '{print $2}' $D/groups.txt | uniq | tr '\n' ' '))"; exit 1; }
         cases="$cases $sel" ;;
    esac
  done
  what="$(echo $cases | wc -w) cases ($*)"
fi

fail=0
for c in $cases; do
  out=$(vvp -n $SIM +case=$c +dir=$D | grep -E "^(case|FAIL)")
  echo "$out"
  echo "$out" | grep -q "FAIL" && fail=1
done

if [ "$fail" -eq 0 ]; then
  echo "COSIM PASS: $what bit-exact against actor_ref.c${DEFS:+ (lean engine)}"
else
  echo "COSIM FAIL"
  exit 1
fi
