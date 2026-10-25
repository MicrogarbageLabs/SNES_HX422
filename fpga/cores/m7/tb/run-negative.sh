#!/bin/sh
# run-negative.sh -- negative controls for the mode 7 unit's co-sim.
#
# Builds deliberately broken copies of hx_m7.v or of its microcode (m7.asm)
# and checks that the co-sim FAILS on each: the edit must change the file,
# it must build, and a case must then mismatch. Needs the vectors from
# run-cosim.sh. "check" only checks that every pattern applies; ONLY="name"
# runs one.
#   $env:TMP=$env:TEMP='C:\mgtmp'; & C:\msys64\usr\bin\bash.exe fpga/cores/m7/tb/run-negative.sh
export PATH=/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH
export TMP=C:/mgtmp TEMP=C:/mgtmp TMPDIR=C:/mgtmp
cd "$(cd "$(dirname "$0")" && pwd)"
[ -f vec/cases.hex ] || { echo "run run-cosim.sh first (no vectors)"; exit 1; }
CHECK=0
[ "$1" = "check" ] && CHECK=1
M=./mutant.$$
rm -rf "$M"; mkdir -p "$M"
survivors=0

mutant() {
  f=$1; name=$2; expr=$3
  [ -n "$ONLY" ] && [ "$ONLY" != "$name" ] && return
  cp ../hx_m7.v ../m7.asm ../m7asm.py "$M/"
  if ! sed "$expr" "../$f" > "$M/$f"; then echo "mutant $name: SED FAILED"; survivors=1; return; fi
  if [ "$(cksum < "../$f")" = "$(cksum < "$M/$f")" ]; then
    echo "mutant $name: SED DID NOT CHANGE THE FILE (fix the pattern)"; survivors=1; return
  fi
  [ "$CHECK" = 1 ] && return
  if ! (cd "$M" && python3 m7asm.py m7.asm m7_ucode.hex m7_rf.hex > /dev/null 2>&1); then
    echo "mutant $name: DOES NOT ASSEMBLE"; survivors=1; return
  fi
  if ! iverilog -g2012 -o "$M/sim" -Phx_m7_tb.UC=\"$M/m7_ucode.hex\" -Phx_m7_tb.RF=\"$M/m7_rf.hex\" \
       hx_m7_tb.v "$M/hx_m7.v" ../../actor/hx_ae_ram.v 2> "$M/log"; then
    echo "mutant $name: DOES NOT BUILD"; sed -n 1,3p "$M/log"; survivors=1; return
  fi
  if timeout 1200 vvp -n "$M/sim" +stop | grep -q "^FAIL"; then echo "mutant $name: caught"
  else echo "mutant $name: SURVIVED"; survivors=1; fi
}

V=hx_m7.v
A=m7.asm
# ---- the ALU ----
mutant $V "SUB one off"                        "s#O_SUB:   begin opb = ~src; cin = 1'b1; end#O_SUB:   begin opb = ~src; end#"
mutant $V "LD adds ACC"                        "s#O_LD:    begin osel = 2'd1; opb = src; end#O_LD:    opb = src;#"
mutant $V "DIVS never restores"                "s#O_DIVS:  res = sum\[43\] ? rs : sum;#O_DIVS:  res = sum;#"
mutant $V "quotient bits inverted"             "s#nq <= {nq\[42:0\], ~sum\[43\]};#nq <= {nq[42:0], sum[43]};#"
mutant $V "SHR logical"                        "s#O_SHR:   res = {acc\[43\], acc\[43:1\]};#O_SHR:   res = {1'b0, acc[43:1]};#"
mutant $V ".16 not sign-extended"              "s#2'd1: src = {{28{qa\[15\]}}, qa\[15:0\]};#2'd1: src = {28'd0, qa[15:0]};#"
mutant $V ".10 not sign-extended"              "s#2'd2: src = {{34{qa\[9\]}}, qa\[9:0\]};#2'd2: src = {34'd0, qa[9:0]};#"
mutant $V "CLAMP ends swapped"                 "s#O_CLAMP: aux = acc\[43\] ? {{29{1'b1}}, 15'd0} : {29'd0, 15'h7FFF};#O_CLAMP: aux = acc[43] ? {29'd0, 15'h7FFF} : {{29{1'b1}}, 15'd0};#"
mutant $V "CLAMP a bit narrow"                 "s#(acc\[43:15\] == {29{acc\[43\]}})#(acc[43:14] == {30{acc[43]}})#"
mutant $V "SATU never saturates"               "s#O_SATU:  if (over16)#O_SATU:  if (1'b0)#"
mutant $V "ABSG keeps no sign"                 "s#O_ABSG:  sg <= acc\[43\];#O_ABSG:  sg <= 1'b0;#"
mutant $V "PRD not sign-extended"              "s#O_PRD:   aux = {{28{pqo\[7\]}}, pqo, pqe};#O_PRD:   aux = {28'd0, pqo, pqe};#"
# ---- the multiplier ----
mutant $V "the high partial lost"              "s#p_hi <= \$signed(ma\[31:18\]) \* mb;#p_hi <= 32'sd0;#"
mutant $V "mb's sign lost"                     "s#mb <= \$signed(qb\[17:0\]);#mb <= \$signed({1'b0, qb[16:0]});#"
# ---- sequencing ----
mutant $V "NNEG excludes zero"                 "s#3'd4: cond = ~n;#3'd4: cond = ~n \& ~z;#"
mutant $V "DJNZ one extra"                     "s#O_DJNZ: if (lc_dec != 6'd0) pc_nx = imm\[8:0\];#O_DJNZ: if (lc != 6'd0) pc_nx = imm[8:0];#"
mutant $V "repeats one extra"                  "s#if (cnt > 6'd1) begin inrep <= 1'b1; rc <= cnt - 6'd1; end#if (cnt > 6'd1) begin inrep <= 1'b1; rc <= cnt; end#"
mutant $V "IX ignored"                         "s#wire \[6:0\]  ra_e = ra_a + (ix_a ? {2'd0, ix} : 7'd0);#wire [6:0]  ra_e = ra_a;#"
mutant $V "one return address"                 "s#O_RET:  pc_nx = (dp == 2'd2) ? stk1 : stk0;#O_RET:  pc_nx = stk0;#"
mutant $V "commands in the wrong order"        "s#pc_nx = pend\[0\] ? 9'd1 : pend\[1\] ? 9'd2 :#pc_nx = pend[1] ? 9'd2 : pend[0] ? 9'd1 :#"
# ---- the tables, the points, the SNES's bytes ----
mutant $V "second HDMA block a byte off"       "s#(9'd226 + {L - 8'd112, 1'b0})#(9'd225 + {L - 8'd112, 1'b0})#"
mutant $V "odd line's high byte misplaced"     "s#te_we <= 1'b1; te_wa <= tw_b\[10:1\]; te_wd <= acc\[15:8\];#te_we <= 1'b1; te_wa <= tw_a[10:1]; te_wd <= acc[15:8];#"
mutant $V "TWW writes one byte"                "s#if (imm\[11\]) begin te_we#if (1'b0) begin te_we#"
mutant $V "a point's high byte from the low"   "s#wire \[7:0\]  pwd_o = idle ? pt_wd : acc\[15:8\];#wire [7:0]  pwd_o = idle ? pt_wd : acc[7:0];#"
mutant $V "the SNES's low byte lost"           "s#{16'd0, reg_wd, lo_keep}#{16'd0, reg_wd, 8'd0}#"
# ---- the microcode ----
mutant $A "CORDIC a step short"                "0,/SETLC 18/s//SETLC 17/"
mutant $A "the line counter base off"          "s#ADDI YB-256#ADDI YB-255#"
mutant $A "F's last shift a bit short"         "s#ADD TMP ; SHR 12 >FF#ADD TMP ; SHR 11 >FF#"
mutant $A "the far clip ignored"               "s#SUB FAR8 ; BR.POS FR_SKY#SUB FAR8 ; NOP#"
mutant $A "MAG without its split"              "s#MUL XL, K16 ; LD P ; SHR 8 >TMP#LDI 0 >TMP#"
# Not here: the newest-buffer fallback (the bench latches after every
# TABLE, so a TABLE never starts over the newest unlatched image).

rm -rf "$M"
[ "$CHECK" = 1 ] && [ "$survivors" -eq 0 ] && { echo "every mutant pattern applies"; exit 0; }
if [ "$survivors" -eq 0 ]; then echo "NEGATIVE CONTROLS PASS: every mutant caught"; else echo "NEGATIVE CONTROLS: see above"; exit 1; fi
