#!/bin/sh
# run-negative.sh -- negative controls for the BRAM mixer co-sim.
#
# Each mutant breaks one piece of the logic this rework ADDED (RAM load/store
# order, config latch alignment, per-channel flags, the pos export, config
# writes, mute) and must make the 16-channel co-sim FAIL. A survivor means the
# vectors don't exercise that piece.
#
# Needs vec/mix16.txt from run-cosim.sh. Same PowerShell/TMP invocation.
export PATH=/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH
cd "$(cd "$(dirname "$0")" && pwd)"
[ -f vec/mix16.txt ] || { echo "run run-cosim.sh first (no vectors)"; exit 1; }
RTL="../hx_cubic.v ../hx_lerp.v ../hx_scale.v ../hx_finalize.v ../hx_produce.v"
survivors=0

mutant() {
  name=$1; expr=$2
  sed "$expr" ../hx_mixer_bram.v > mut.v
  if [ "$(cksum < mut.v)" = "$(cksum < ../hx_mixer_bram.v)" ]; then
    echo "mutant $name: SED DID NOT CHANGE THE RTL (fix the pattern)"; survivors=1; return
  fi
  iverilog -g2012 -Ptb_mixer_bram.N=16 -Ptb_mixer_bram.CHW=4 -o mut_sim $RTL mut.v tb_mixer_bram.v \
    || { echo "mutant $name: does not compile"; survivors=1; return; }
  if vvp -n mut_sim +VEC=vec/mix16.txt +LAT=7 | grep -qE "RESULT: FAIL|FATAL"; then
    echo "mutant $name: caught"
  else
    echo "mutant $name: SURVIVED"; survivors=1
  fi
}

mutant tap-word-swap   "s/3'd2: begin w_tap0 <= st_q\[15:0\]; w_tap1 <= st_q\[31:16\]; end/3'd2: begin w_tap0 <= st_q[31:16]; w_tap1 <= st_q[15:0]; end/"
mutant store-tap-swap  "s/:                {w_tap3, w_tap2};/:                {w_tap2, w_tap3};/"
mutant cfg-latch-skew  "s/3'd3: w_vol         <= cfg_q\[15:0\];/3'd4: w_vol         <= cfg_q[15:0];/"
mutant flags-ch0       "s/w_cubic  <= f_cubic\[cur\];/w_cubic  <= f_cubic[0];/"
mutant pos-wrong-value "s/pos_ram\[cur\] <= w_src_pos;/pos_ram[cur] <= w_phase[23:0];/"
mutant cfg-drop-vol    "s/if (cfg_we \&\& cfg_field != 3'd2) cfg_ram/if (cfg_we \&\& cfg_field != 3'd2 \&\& cfg_field != 3'd3) cfg_ram/"
mutant mute-ignored    "s/w_muted  <= f_muted\[cur\] | ch_mute\[cur\];/w_muted  <= 1'b0;/"

rm -f mut.v mut_sim
if [ "$survivors" -eq 0 ]; then echo "NEGATIVE CONTROLS PASS: every mutant caught"; else echo "NEGATIVE CONTROLS: see above"; exit 1; fi
