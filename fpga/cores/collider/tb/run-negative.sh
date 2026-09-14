#!/bin/sh
# run-negative.sh -- negative controls for the collider co-sim.
#
# Builds deliberately broken copies of hx_collider.v and checks that the
# co-sim FAILS on each. A mutant that passes means the vectors don't exercise
# that logic, and the co-sim's PASS is worth less than it looks (HX-421's
# recurring lesson: assertions that pass against broken code).
#
# Needs the vectors from run-cosim.sh. Same PowerShell/TMP invocation.
export PATH=/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH
cd "$(cd "$(dirname "$0")" && pwd)"
[ -f vec/ncases.txt ] || { echo "run run-cosim.sh first (no vectors)"; exit 1; }
ncases=$(cat vec/ncases.txt)
survivors=0

mutant() {
  name=$1; expr=$2
  sed "$expr" ../hx_collider.v > mut.v
  if [ "$(cksum < mut.v)" = "$(cksum < ../hx_collider.v)" ]; then
    echo "mutant $name: SED DID NOT CHANGE THE RTL (fix the pattern)"; survivors=1; return
  fi
  iverilog -g2012 -o mut_sim hx_collider_tb.v mut.v || { echo "mutant $name: does not compile"; survivors=1; return; }
  c=0
  while [ "$c" -lt "$ncases" ]; do
    if vvp -n mut_sim +case=$c | grep -q "FAIL"; then
      echo "mutant $name: caught (case $c)"; return
    fi
    c=$((c + 1))
  done
  echo "mutant $name: SURVIVED all $ncases cases"
  survivors=1
}

mutant no-width-mask   "s/^  lastmask = (w.*/  lastmask = 8'hFF;/"
mutant box-only        "s/boxA_q <= (Ast == 4'd0);/boxA_q <= 1'b1;/; s/boxB_q <= (Bst == 4'd0);/boxB_q <= 1'b1;/"
mutant contact-plus-1  "s/(7'd64 - s)/(7'd65 - s)/"
mutant one-sided-layer "s/Bact & Acm\[Blay\] & Bcm\[Alay\]/Bact \& Acm[Blay]/"
# Not here: making the box edges inclusive. It is an EQUIVALENT mutant: the
# pixel test is exact, so boxes that only touch share no pixels and produce no
# contact either way. It only costs time, which output comparison can't see.
# Dropping one side of the box test is not equivalent: far-apart pairs reach
# the pixel test with |dx| >= 64, and the 6-bit shift amount wraps.
mutant no-left-check   "s/^wire xb_ok = .*/wire xb_ok = 1'b1;/"
mutant wrong-row-shift "s/if (rightB) rB <= rB >> 8; else rA <= rA >> 8;/if (rightB) rA <= rA >> 8; else rB <= rB >> 8;/"
mutant bottom-band     "s/yEnd   <= (dyBh < sAh) ? dyBh\[6:0\] : Ah;/yEnd   <= Ah;/"

rm -f mut.v mut_sim
if [ "$survivors" -eq 0 ]; then echo "NEGATIVE CONTROLS PASS: every mutant caught"; else echo "NEGATIVE CONTROLS: see above"; exit 1; fi
