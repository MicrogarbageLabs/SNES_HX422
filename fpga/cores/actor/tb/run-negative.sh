#!/bin/sh
# run-negative.sh -- negative controls for the actor engine co-sim.
#
# Builds deliberately broken copies of the RTL and checks that the co-sim
# FAILS on each. A mutant that passes means the scenes don't exercise that
# logic, and the co-sim's PASS is worth less than it looks. Every mutant is
# checked three ways: the edit must change the file, it must build, and a
# case must then fail.
#
# Needs the vectors from run-cosim.sh ("run-cosim.sh build" makes them). The
# mutants come in sections, which can be run one at a time:
#   sort placement leaveout stamps buffers collide coarse modes lean
# The lean section builds the lean engine (-DLEAN: COLLIDE 0, MODES 0) and runs
# it on vlean/ ("run-cosim.sh lean build" makes them).
# e.g. "run-negative.sh sort placement". The argument "check" only checks that
# every pattern applies; ONLY="name" runs one mutant. Same PowerShell/TMP
# invocation:
#   $env:TMP=$env:TEMP='C:\mgtmp'; & C:\msys64\usr\bin\bash.exe fpga/cores/actor/tb/run-negative.sh
export PATH=/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH
export TMP=C:/mgtmp TEMP=C:/mgtmp TMPDIR=C:/mgtmp
cd "$(cd "$(dirname "$0")" && pwd)"
[ -f vec/ncases.txt ] || { echo "run run-cosim.sh first (no vectors)"; exit 1; }
ncases=$(cat vec/ncases.txt)
# quick, varied cases first: most mutants die early
order="51 48 49 50 0 1 11 12 13 14 16 17 21 22 26 31 32 47 5 6 2 4 3 10 18 19 20 23 24 25 27 28 29 30 33 34 35 36 37 38 39 40 41 42 43 44 45 46 15 7 9 8"
survivors=0
CHECK=0
[ "$1" = "check" ] && { CHECK=1; shift; }
SECTIONS=" $* "                          # empty: every section
for s in $SECTIONS; do
  case " sort placement leaveout stamps buffers collide coarse modes lean " in
    *" $s "*) ;;
    *) echo "no section \"$s\" (sections: sort placement leaveout stamps buffers collide coarse modes lean)"; exit 1 ;;
  esac
done
M=./mutant.$$                            # per run, so sections can run side by side
rm -rf "$M"; mkdir -p "$M"

mutant() {
  f=$1; name=$2; expr=$3
  [ -n "$ONLY" ] && [ "$ONLY" != "$name" ] && return     # ONLY="name": run just that one
  [ "$SECTIONS" != "  " ] && case "$SECTIONS" in *" $sec "*) ;; *) return ;; esac
  cp ../hx_actor.v ../hx_ae_sweep.v ../hx_ae_ram.v "$M/"
  if ! sed "$expr" "../$f" > "$M/$f"; then
    echo "mutant $name: SED FAILED (fix the pattern)"; survivors=1; return
  fi
  if [ "$(cksum < "../$f")" = "$(cksum < "$M/$f")" ]; then
    echo "mutant $name: SED DID NOT CHANGE THE RTL (fix the pattern)"; survivors=1; return
  fi
  [ "$CHECK" = 1 ] && return              # "check": only that every pattern applies
  defs=; vd=vec
  [ "$sec" = lean ] && { defs=-DLEAN; vd=vlean; }
  if ! iverilog -g2012 $defs -o "$M/sim" hx_actor_tb.v "$M/hx_actor.v" "$M/hx_ae_sweep.v" "$M/hx_ae_ram.v" 2>"$M/log"; then
    echo "mutant $name: DOES NOT BUILD"; sed -n 1,3p "$M/log"; survivors=1; return
  fi
  for c in $order; do
    [ "$c" -lt "$ncases" ] || continue
    if vvp -n "$M/sim" +case=$c +dir=$vd | grep -q "FAIL"; then
      echo "mutant $name: caught (case $c)"; return
    fi
  done
  echo "mutant $name: SURVIVED all $ncases cases"
  survivors=1
}

A=hx_actor.v
S=hx_ae_sweep.v
# ---- draw: sort --------------------------------------------------------------
sec=sort
mutant $A "sorted higher on screen first"     's/: ~xq_key;/: xq_key;/'
mutant $A "high digit sorted first"           's/xp ? xq_skey\[17:9\] : xq_skey\[8:0\]/xp ? xq_skey[8:0] : xq_skey[17:9]/'
mutant $A "draw group ignored"                 's/el_wd <= {i, tfl\[1:0\], m_shuf/el_wd <= {i, 2'"'"'b00, m_shuf/'
mutant $A "sorted by sprite top, not feet"     's/(gy ^ 16.h8000)};/(sy ^ 16'"'"'h8000)};/'
mutant $A "colliders sorted unsigned"          's/{2.b00, xq_key\[15:0\] ^ 16.h8000}/{2'"'"'b00, xq_key[15:0]}/'
mutant $A "one pass only"                      's/else if (!xp) begin xp <= 1.b1;/else if (1'"'"'b0) begin xp <= 1'"'"'b1;/'
mutant $A "counts not cleared for pass two"    's/begin xp <= 1.b1; xb <= 10.d0; state <= S_XC; end/begin xp <= 1'"'"'b1; xe <= 8'"'"'d0; xs <= 1'"'"'b0; state <= S_X0; end/'
# ("clear stops a bucket short" is an equivalent mutant: bucket 511's count is never read,
#  since its start is the sum of buckets 0-510 and nothing follows it.)
mutant $A "pass two skips clearing bucket 0"    's/begin xp <= 1.b1; xb <= 10.d0; state <= S_XC; end/begin xp <= 1'"'"'b1; xb <= 10'"'"'d1; state <= S_XC; end/'
mutant $A "start positions inclusive"          's/bk_wd <= xsum;/bk_wd <= xsum + bk_q;/'
mutant $A "last bucket never given a start"    's/if (xb == 10.d512) begin xe/if (xb == 10'"'"'d511) begin xe/'
mutant $A "scatter reuses a position"          's/bk_wd <= bk_q + 8.d1;/bk_wd <= bk_q + {7'"'"'d0, ~xs};/'
mutant $A "middle pass drops the key top"      's/od_wd <= {xkey\[17:16\], xslot/od_wd <= {2'"'"'b00, xslot/'
# ---- draw: placement ----------------------------------------------------------
sec=placement
mutant $A "camera applied to screen-fixed"     's/gx <= tx - (tfl\[4\] ? 16.d0 : cx_l);/gx <= tx - cx_l;/'
mutant $A "z ignored"                          's/sy <= gy - tz + /sy <= gy + /'
mutant $A "OAM y without the -1"               's/ob_y <= q_s - 8.d1;/ob_y <= q_s;/'
mutant $A "high table x bit dropped"           's/{6.d0, q_lg, q_sx\[8\]}/{6'"'"'d0, q_lg, 1'"'"'b0}/'
mutant $A "sprite just off the left drawn"     's/(\$signed(sx) > -\$signed({9.d0, sw}))/($signed(sx) >= -$signed({9'"'"'d0, sw}))/'
mutant $A "hidden actors drawn"                's/elig <= t_act \& ~tfl\[6\]/elig <= t_act/'
mutant $A "on-screen sliver option ignored"    's/sliv <= ~opts_l\[0\] ? n8 :/sliv <= 1'"'"'b1 ? n8 :/'
mutant $A "hide entries at y 224"              "s/ob_y <= 8'd223;/ob_y <= 8'd224;/"
# ---- draw: line counts and leave-out ---------------------------------------------
sec=leaveout
mutant $A "wrapping sprites not counted at the top" 's/end else if (esum != 9.d256) begin *\/\/ wraps.*/end else if (1'"'"'b0) begin/'
mutant $A "sliver limit 42"                    's/cur_sl > 12.d34/cur_sl > 12'"'"'d42/'
mutant $A "sprite limit 33"                    's/cur_spr > 10.d32/cur_spr > 10'"'"'d33/'
mutant $A "ties to the one further in front"   's/sage3 >= bage/sage3 > bage/'
mutant $A "coarse stamps (no counter step)"    's/drops <= drops + 16.d1;//'
mutant $A "flicker group not left out together" 's/if (q_kept \&\& q_fg == bfg) begin/if (q_kept \&\& rk == best) begin/'
mutant $A "a group with a pinned member left out" 's/ \&\& !((sfg3 != 6.d0) \&\& gp_q)//'
mutant $A "a left-out actor stays kept"          's/kf_we <= 1.b1; kf_wa <= rk; kf_wd <= 2.b00;//'
mutant $A "a frame's pinned groups carry over"  's/if (ca < 11.d64) begin gp_we/if (1'"'"'b0) begin gp_we/'
mutant $A "pinned actors left out"             's/ \& ~q_pin;/;/'
mutant $A "start entry not undone"             's/S_RA: if (es < 8.d224 \&\& es > L) begin/S_RA: if (1'"'"'b0) begin/'
mutant $A "end entry not undone"               's/if (esum\[7:0\] < 8.d224 \&\& esum\[7:0\] > L) begin/if (1'"'"'b0) begin/'
mutant $A "leaving out ignores the row it covers" 's/      if (e_cov) begin/      if (1'"'"'b0) begin/'
mutant $A "pinned overload not flagged"        's/pinned_over <= 1.b1; *\/\/ only pinned/pinned_over <= 1'"'"'b0; \/\/ only pinned/'
# ---- draw: stamps -----------------------------------------------------------------
sec=stamps
mutant $A "inactive slots keep their stamp"    's/if (!st_act) begin/if (1'"'"'b0) begin/'
mutant $A "stamps never clamped"               's/end else if (st_back > 16.d32768) begin/end else if (1'"'"'b0) begin/'
# ---- buffers --------------------------------------------------------------------
sec=buffers
mutant $A "a run writes the buffer being read" 's/oam_wb  <= ~oam_rsel;/oam_wb  <= oam_rsel;/'
mutant $A "no fallback when the newest is overwritten" 's/^wire oam_new_nx = .*/wire oam_new_nx = oam_new;/'
mutant $A "results buffer being read written"  's/res_wb  <= ~res_rsel;/res_wb  <= res_rsel;/'
mutant $A "taken before the copy"              's/taken   <= 1.b0;/taken   <= 1'"'"'b1;/'
mutant $A "copy stops halfway"                 's/if (ca == 11.d1024) begin/if (ca == 11'"'"'d512) begin/'
mutant $A "copy a word out of place"           's/\.wa(ca\[9:0\] - 10.d1)/.wa(ca[9:0])/'
# ---- collide --------------------------------------------------------------------
sec=collide
mutant $S "pair bit ignored"                   's/ \& ~ht_q\[j2\[3:0\]\];/;/'
mutant $S "one-sided layer filter"             's/ok3 <= ci\[pp_lay\] \& pp_cm\[li\] \& /ok3 <= ci[pp_lay] \& /'
mutant $S "mask padding bits kept"             's/rb_wd <= frow \& wmask(fw);/rb_wd <= frow;/'
mutant $S "box retired one row late"           's/if (f_rq >= \$signed({10.d0, pf_hq})) fst <= F_RF;/if (f_rq > $signed({10'"'"'d0, pf_hq})) fst <= F_RF;/'
mutant $S "contact x off by one"               's/hcx <= xi + {10.d0, lm5};/hcx <= xi + {10'"'"'d0, lm5} + 16'"'"'d1;/'
mutant $S "shift the wrong way"                's/sh_amt = 7.d64 + dx3\[6:0\];/sh_amt = 7'"'"'d64 - dx3[6:0];/'
mutant $S "x overlap checked on one side"      's/ \&\& (dx3 > -\$signed({10.d0, wj3}));/;/'
mutant $S "the pair after a hit skipped"       's/qj  <= q5 + 8.d1;/qj  <= q5 + 8'"'"'d2;/'
mutant $S "deferred first row never fetched"   's/pend0 <= (fpos == 8.d1);/pend0 <= 1'"'"'b0;/'
mutant $S "merge out of slot order"            's/old_slot < adm_slot/old_slot > adm_slot/'
mutant $S "touched only on one side"           's/res_wd <= res_rd | (8.d1 << li);/res_wd <= res_rd;/'
mutant $S "row stride ignored"                 's/fa   <= fbase + {9.d0, {4.d0, fr} \* {6.d0, fsst}};/fa   <= fbase + {13'"'"'d0, fr};/'
mutant $S "box-only rows empty"                's/if (fbox) frow <= ~64.d0;//'
mutant $S "contact list capped at 255"         's/if (listed\[8\]) begin/if (listed == 9'"'"'d255) begin/'
mutant $S "touched bytes not cleared"          's/if (cc < 10.d128) begin res_we <= 1.b1;/if (1'"'"'b0) begin res_we <= 1'"'"'b1;/'
mutant $A "no-collision option ignored"        's/ \& (tcm != 8.d0) \& ~opts_l\[2\];/ \& (tcm != 8'"'"'d0);/'
mutant $S "pair bits not cleared"              's/ht_we <= 1.b1; ht_wa <= cc;/ht_we <= 1'"'"'b0; ht_wa <= cc;/'
# Not here: flipping RESULTS READY on the clock the last header byte is
# written rather than the clock after. Equivalent: that byte is reserved and
# always 0, in both buffers.
# Not here: inclusive x edges in the overlap test, and colliders whose mask
# is 0 swept anyway. Both are equivalent mutants (boxes that only touch share
# no pixels; a 0 mask fails the layer filter), as in ref/run-negative.py.

# ---- collide: 2x2 cells --------------------------------------------------------
sec=coarse
mutant $A "coarse bit ignored"                 's/(n_c), \.coarse(opts_l\[1\])/(n_c), .coarse(1'"'"'b0)/'
mutant $A "box x not halved"                   's/bx <= opts_l\[1\] ? {bx_px\[15\], bx_px\[15:1\]} : bx_px;/bx <= bx_px;/'
mutant $A "box y not halved"                   's/by <= opts_l\[1\] ? {by_px\[15\], by_px\[15:1\]} : by_px;/by <= by_px;/'
mutant $A "box x halved unsigned"              's/{bx_px\[15\], bx_px\[15:1\]}/{1'"'"'b0, bx_px[15:1]}/'
mutant $A "box y halved unsigned"              's/{by_px\[15\], by_px\[15:1\]}/{1'"'"'b0, by_px[15:1]}/'
mutant $A "box halved before the offset"       's/{bx_px\[15\], bx_px\[15:1\]}/{tx[15], tx[15:1]} + {{8{d3[7]}}, d3}/'
mutant $S "contact x not doubled"              's/coarse ? {hcx\[6:0\], 1.b0} : hcx\[7:0\]/hcx[7:0]/'
mutant $S "contact x high byte not doubled"    's/coarse ? hcx\[14:7\] : hcx\[15:8\]/hcx[15:8]/'
mutant $S "contact y not doubled"              's/coarse ? {pL\[6:0\], 1.b0} : pL\[7:0\]/pL[7:0]/'
mutant $S "contact y high byte not doubled"    's/coarse ? pL\[14:7\] : pL\[15:8\]/pL[15:8]/'

# ---- the sort modes and locked actors --------------------------------------------
sec=modes
mutant $A "shuffle sorts by depth"             's/m_shuf ? rng_nx : (gy ^ 16.h8000)/(gy ^ 16'"'"'h8000)/'
mutant $A "random numbers only for drawn slots" 's/      rng      <= rng_nx;  /      if (elig) rng <= rng_nx;  /'
mutant $A "xorshift's first shift wrong"       's/rng ^ {rng\[8:0\], 7.d0}/rng ^ {rng[9:0], 6'"'"'d0}/'
mutant $A "shuffle leaves out by stamps"       's/sage3  <= m_shuf ? skey2 : drops - st_q;/sage3  <= drops - st_q;/'
mutant $A "shuffle's key a stage early"        's/sage3  <= m_shuf ? skey2 :/sage3  <= m_shuf ? od_q[15:0] :/'
mutant $A "locked ignored"                     's/kf_wd <= {elig, tfl\[2\] | m_dir};/kf_wd <= {elig, m_dir};/'
mutant $A "direct mode packs the entries"      's/kf_wd <= {elig, tfl\[2\] | m_dir};/kf_wd <= {elig, tfl[2]};/'
mutant $A "direct mode sorts and leaves out"   's/state <= m_dir ? S_ST0 : S_XC;/state <= S_XC;/'
mutant $A "mode 3 not direct"                  's/wire       m_dir  = (MODES != 0) \&\& opts_l\[4\];/wire       m_dir  = (MODES != 0) \&\& (opts_l[4:3] == 2'"'"'b10);/'
mutant $A "a locked actor not drawn keeps its entry" 's/.wd(kf_wd\[1\] \& kf_wd\[0\])/.wd(kf_wd[0])/'
mutant $A "a locked actor placed twice"        's/(q_kept \&\& !q_lkd)/q_kept/'
mutant $A "the OAM build looks at the slot it's on" 's/(state == S_OBW) ? pos\[6:0\] + 7.d1 : pos\[6:0\]/pos[6:0]/'
mutant $A "the order skips past a locked entry" 's/if (!ob_lkd) p <= p + 8.d1;/p <= p + 8'"'"'d1;/'
# Not here: the shuffle unseeded at CLEAR or at reset (each alone is
# equivalent: the bench resets then clears before the first GO), and
# shuffle decoded from bit 3 alone (mode 3 is then shuffle and direct,
# and direct neither sorts nor leaves out, so it can't show).

# ---- the lean engine (COLLIDE 0, MODES 0), against vlean/ -------------------------
sec=lean
[ -f vlean/ncases.txt ] || { [ "$SECTIONS" = "  " ] || case "$SECTIONS" in *" lean "*) echo "run run-cosim.sh lean build first (no vlean vectors)"; exit 1 ;; esac; }
mutant $A "lean: the shuffle bits obeyed"      's/wire       m_shuf = (MODES != 0) \&\& /wire       m_shuf = /'
mutant $A "lean: the direct bit obeyed"        's/wire       m_dir  = (MODES != 0) \&\& opts_l\[4\];/wire       m_dir  = opts_l[4];/'
mutant $A "lean: header read from the run's buffer" 's/.ra({res_rsel, res_raddr\[2:0\]})/.ra({res_wb, res_raddr[2:0]})/'
mutant $A "lean: bytes past the header not 0"  's/hz <= (res_raddr\[10:3\] != 8.d0);/hz <= 1'"'"'b0;/'
mutant $A "lean: the header never written"     's/u_hd (.clk(clk), .we(hd_we),/u_hd (.clk(clk), .we(1'"'"'b0),/'
mutant $A "lean: the header's drawn count"     's/3.d5: hd_d <= n_e - ndrop;/3'"'"'d5: hd_d <= n_e;/'

rm -rf "$M"
[ "$CHECK" = 1 ] && [ "$survivors" -eq 0 ] && { echo "every mutant pattern applies"; exit 0; }
if [ "$survivors" -eq 0 ]; then echo "NEGATIVE CONTROLS PASS: every mutant caught$(echo $SECTIONS | sed "s/..*/ in: &/")"; else echo "NEGATIVE CONTROLS: see above"; exit 1; fi
