#!/bin/sh
# run-tb.sh -- the lean core's directed tests, plus negative controls that
# must fail (so a passing run means the checks can actually catch bugs).
#   $env:TMP=$env:TEMP='C:\mgtmp'; & C:\msys64\usr\bin\bash.exe fpga/hx422_lean/tb/run-tb.sh
#
# Every mutant is checked three ways: the edit must change the file, the
# build must succeed, and the test must then FAIL. A mutant that silently
# fails to apply or to compile otherwise looks exactly like one the tests
# caught -- which happened here twice, once from an unescaped bracket in a
# sed pattern and once from a stray \n splitting the argument.
set -e
export PATH=/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH
# MSYS2 bash hands native tools TMP=C:\TEMP, which may not exist
export TMP=C:/mgtmp TEMP=C:/mgtmp TMPDIR=C:/mgtmp
cd "$(cd "$(dirname "$0")" && pwd)"
ACTOR=../../cores/actor

file_for() {
  case $1 in
    mcu) echo "mcu_cmd.v" ;;
    ae2)    echo "hx_sram2.v" ;;   # the arbiter, under the actor engine's bench
    fs2)    echo "hx_sram2.v" ;;   # the arbiter, under the stream port's bench
    mv2)    echo "hx_sram2.v" ;;   # the arbiter, under the mover's bench
    mx2)    echo "hx_sram2.v" ;;   # the arbiter, under the mixer's effects (rev 0.49)
    mctl)   echo "hx_mctl.v" ;;    # the mixer's control engine (rev 0.53), under the mixer's bench
    *)   echo "hx_$1.v" ;;
  esac
}

tb_for() {
  case $1 in
    ae2)    echo "hx_ae_if_tb.v" ;;
    fs2)    echo "hx_fstream_tb.v" ;;
    mv2)    echo "hx_mover_tb.v" ;;
    fx|mx2|mctl) echo "hx_mix_tb.v" ;;
    *)      echo "hx_$1_tb.v" ;;
  esac
}

srcs_for() {
  case $1 in
    sram2)     echo "../hx_sram2.v sram_model.v" ;;
    fstream|fs2) echo "../hx_fstream.v ../hx_sram2.v sram_model.v" ;;
    mover|mv2) echo "../hx_mover.v ../hx_sram2.v sram_model.v" ;;
    mix|fx|mx2|mctl) echo "../hx_mix.v ../hx_fx.v ../hx_mctl.v ../hx_sram2.v sram_model.v" ;;
    mcu)       echo "../mcu_cmd.v ../clk_test.v" ;;
    ae_if|ae2) echo "../hx_ae_if.v $ACTOR/hx_actor.v $ACTOR/hx_ae_sweep.v $ACTOR/hx_ae_ram.v ../hx_sram2.v sram_model.v" ;;
    *)         echo "../hx_$1.v" ;;
  esac
}

# the mixer's golden model makes its weight table and the co-sim scenes
gcc -O2 -Wall -o mix_ref ../ref/mix_ref.c -lm
./mix_ref rom ../hx_mix_rom.hex.chk
diff -q --strip-trailing-cr ../hx_mix_rom.hex ../hx_mix_rom.hex.chk > /dev/null || { echo "TB FAIL: hx_mix_rom.hex is stale -- run: mix_ref rom ../hx_mix_rom.hex"; exit 1; }
rm -f ../hx_mix_rom.hex.chk
./mix_ref exp ../hx_mix_exp.hex.chk
diff -q --strip-trailing-cr ../hx_mix_exp.hex ../hx_mix_exp.hex.chk > /dev/null || { echo "TB FAIL: hx_mix_exp.hex is stale -- run: mix_ref exp ../hx_mix_exp.hex"; exit 1; }
rm -f ../hx_mix_exp.hex.chk
python ../fxasm.py --check || { echo "TB FAIL: hx_fx_ucode.hex is stale -- run: python fxasm.py"; exit 1; }
python ../mcasm.py --check || { echo "TB FAIL: hx_mctl_ucode.hex is stale -- run: python mcasm.py"; exit 1; }
mkdir -p mix_s1 mix_s2
./mix_ref scene 1 mix_s1
./mix_ref scene 2 mix_s2
mkdir -p mix_s3
./mix_ref scene 3 mix_s3
mkdir -p mix_s4
./mix_ref scene 4 mix_s4
mkdir -p mix_s6
./mix_ref scene 6 mix_s6
mkdir -p mix_s7
./mix_ref scene 7 mix_s7
mkdir -p mix_s8
./mix_ref scene 8 mix_s8
mkdir -p mix_s10
./mix_ref scene 10 mix_s10
mkdir -p mix_s11
./mix_ref scene 11 mix_s11
mkdir -p mix_s12
./mix_ref scene 12 mix_s12

for m in sys sram2 mix dac mcu mul win fstream mover; do
  iverilog -g2012 -Wall -o "hx_${m}_sim" "hx_${m}_tb.v" $(srcs_for $m)
  vvp -n "hx_${m}_sim" | grep -E "^(PASS|FAIL)"
  vvp -n "hx_${m}_sim" | grep -q "^PASS" || { echo "TB FAIL: hx_$m"; exit 1; }
done
vvp -n hx_mix_sim +dir=mix_s1 +frames=200 | grep -E "^(PASS|FAIL)"
vvp -n hx_mix_sim +dir=mix_s1 +frames=200 | grep -q "^PASS" || { echo "TB FAIL: hx_mix scene 1"; exit 1; }
vvp -n hx_mix_sim +dir=mix_s3 +frames=420 | grep -E "^(PASS|FAIL)"
vvp -n hx_mix_sim +dir=mix_s3 +frames=420 | grep -q "^PASS" || { echo "TB FAIL: hx_mix scene 3"; exit 1; }
vvp -n hx_mix_sim +dir=mix_s4 +frames=420 | grep -E "^(PASS|FAIL)"
vvp -n hx_mix_sim +dir=mix_s4 +frames=420 | grep -q "^PASS" || { echo "TB FAIL: hx_mix scene 4"; exit 1; }
vvp -n hx_mix_sim +dir=mix_s6 +frames=1400 | grep -E "^(PASS|FAIL)"
vvp -n hx_mix_sim +dir=mix_s6 +frames=1400 | grep -q "^PASS" || { echo "TB FAIL: hx_mix scene 6"; exit 1; }
vvp -n hx_mix_sim +dir=mix_s7 +frames=3000 | grep -E "^(PASS|FAIL)"
vvp -n hx_mix_sim +dir=mix_s7 +frames=3000 | grep -q "^PASS" || { echo "TB FAIL: hx_mix scene 7"; exit 1; }
vvp -n hx_mix_sim +dir=mix_s8 +frames=1900 > mix_s8/run.txt
grep -E "^(PASS|FAIL)" mix_s8/run.txt
grep -q "^PASS" mix_s8/run.txt || { echo "TB FAIL: hx_mix scene 8 (effects)"; exit 1; }
vvp -n hx_mix_sim +dir=mix_s10 +frames=19000 > mix_s10/run.txt
grep -E "^(PASS|FAIL)" mix_s10/run.txt
grep -q "^PASS" mix_s10/run.txt || { echo "TB FAIL: hx_mix scene 10 (the reverb's fill)"; exit 1; }
vvp -n hx_mix_sim +dir=mix_s11 +frames=1000 > mix_s11/run.txt
grep -E "^(PASS|FAIL)" mix_s11/run.txt
grep -q "^PASS" mix_s11/run.txt || { echo "TB FAIL: hx_mix scene 11 (steering)"; exit 1; }
# rev 0.53: every voice with envelopes at once, the control engine's worst
# case: bit-exact, and no pass past its frame
vvp -n hx_mix_sim +dir=mix_s12 +frames=900 > mix_s12/run.txt
grep -E "^(PASS|FAIL)|envelope job" mix_s12/run.txt
grep -q "^PASS" mix_s12/run.txt || { echo "TB FAIL: hx_mix scene 12 (every voice's envelopes)"; exit 1; }
# rev 0.59: the same, and the effects (scene 8), with record words written at
# the 65816's fastest all through every pass: the records share the mixer's
# second-bus port, so this is their writes against its fetches
for sc in "12 900" "8 1900"; do
  set -- $sc
  vvp -n hx_mix_sim +dir=mix_s$1 +frames=$2 +hstress > mix_s$1/stress.txt
  grep -E "^(PASS|FAIL)" mix_s$1/stress.txt | sed "s/^/(record stress) /"
  grep -q "^PASS" mix_s$1/stress.txt || { echo "TB FAIL: hx_mix scene $1 under record writes"; exit 1; }
done

# T14: the actor engine on the SNES bus, replaying the engine's co-sim
# vectors (sort, pins, chaos with bus wraps, dense collisions, the pile)
sh $ACTOR/tb/run-cosim.sh build > /dev/null
iverilog -g2012 -Wall -o hx_ae_if_sim hx_ae_if_tb.v $(srcs_for ae_if)
for c in 0 5 10 16 31; do
  vvp -n hx_ae_if_sim +case=$c | grep -E "^(PASS|FAIL)"
  vvp -n hx_ae_if_sim +case=$c | grep -q "^PASS" || { echo "TB FAIL: hx_ae_if case $c"; exit 1; }
done
# and the core's default engine (rev 0.52): no collider, the depth sort only,
# given scenes with collisions and the other sort modes asked for
sh $ACTOR/tb/run-cosim.sh lean build > /dev/null
iverilog -g2012 -Wall -DLEAN -o hx_ae_if_lean_sim hx_ae_if_tb.v $(srcs_for ae_if)
for c in 0 5 10 16 31 49 50; do
  vvp -n hx_ae_if_lean_sim +case=$c | grep -E "^(PASS|FAIL)"
  vvp -n hx_ae_if_lean_sim +case=$c | grep -q "^PASS" || { echo "TB FAIL: hx_ae_if lean case $c"; exit 1; }
done

# mktemp -d gives an MSYS path the native tools cannot open, so keep the
# mutants in the working directory instead.
T=./mutants
rm -rf "$T"; mkdir -p "$T"
bad=0
MARGS=""
mutant() {
  mod=$1; what=$2; edit=$3; mf=$(file_for "$mod")
  sed "$edit" "../$mf" > "$T/$mf"
  # (compared without CRs: sed drops a CRLF file's CRs, which once made every
  # pattern look as if it applied)
  if [ "$(tr -d '\r' < "../$mf" | cksum)" = "$(tr -d '\r' < "$T/$mf" | cksum)" ]; then    # MSYS2 has no cmp
    echo "MUTANT DID NOT APPLY: $what"; bad=1; return
  fi
  others=$(srcs_for "$mod" | tr ' ' '\n' | grep -v "/$mf" | tr '\n' ' ')
  if ! iverilog -g2012 -o "$T/sim" "$(tb_for $mod)" "$T/$mf" $others 2>"$T/log"; then
    echo "MUTANT DID NOT BUILD: $what"; sed -n 1,3p "$T/log"; bad=1; return
  fi
  if vvp -n "$T/sim" $MARGS | grep -q "^PASS"; then
    echo "NEGATIVE CONTROL MISSED: $what"; bad=1
  else
    echo "negative control caught: $what"
  fi
}

# a mutant of the control engine's program (rev 0.53): mctl.asm edited, then
# assembled into the sim instead of hx_mctl_ucode.hex
amutant() {
  what=$1; edit=$2
  sed "$edit" ../mctl.asm > "$T/mctl.asm"
  if [ "$(tr -d '\r' < ../mctl.asm | cksum)" = "$(tr -d '\r' < "$T/mctl.asm" | cksum)" ]; then
    echo "MUTANT DID NOT APPLY: $what"; bad=1; return
  fi
  if ! python ../mcasm.py --src "$T/mctl.asm" --out "$T/u.hex" > "$T/log" 2>&1; then
    echo "MUTANT DID NOT ASSEMBLE: $what"; sed -n 1,3p "$T/log"; bad=1; return
  fi
  if ! iverilog -g2012 -DCTL_HEX=\"$T/u.hex\" -o "$T/sim" hx_mix_tb.v $(srcs_for mix) 2>"$T/log"; then
    echo "MUTANT DID NOT BUILD: $what"; sed -n 1,3p "$T/log"; bad=1; return
  fi
  if vvp -n "$T/sim" $MARGS | grep -q "^PASS"; then
    echo "NEGATIVE CONTROL MISSED: $what"; bad=1
  else
    echo "negative control caught: $what"
  fi
}

mutant sys "RESET vector served"        's/& ~vec_rst;/;/'
mutant sys "prescaler off by one"       "s/presc == 7'd95/presc == 7'd94/"
mutant sys "tick bytes read live"       's/dout = snap\[/dout = ticks[/'
mutant sys "reset does not disarm"      "s/      armed <= 1'b0;\$/      armed <= armed;/"
mutant sys "flag lost if the clock died first (the rev 0.3 cart bug)" "s/if (armed) armed_at_reset <= 1'b1;/armed_at_reset <= armed;/"
# T6: the arbiter
# (F1-F2: the staging copier and its arbiter client had mutants here until rev
# 0.37 removed the copier; both FMV modes read the stream port, below)
# rev 0.38: the PSRAM -> second-bus mover
mutant mover "length's bit 0 kept (writes one byte too many)" "s#wleft  <= {r_len\[15:1\], 1'b0};#wleft  <= r_len;#"
mutant mover "the word's bytes swapped"                  "s#assign b2_data    = half ? fb0\[7:0\] : fb0\[15:8\];#assign b2_data    = half ? fb0[15:8] : fb0[7:0];#"
mutant mover "destination not stepped"                   "s#dcur  <= dcur + 19'd1;##"
mutant mover "source not stepped"                        "s#cur    <= cur + 23'd1;##"
mutant mover "ignores the SD DMA seizing the bus"        "s#end else if (blocked) begin#end else if (1'b0) begin#"
mutant mover "starts outside a slot"                     "s#\& slot \& ~blocked) begin#\& ~blocked) begin#"
mutant mover "a start while busy restarts"               "s#din\[0\] \& ~busy_r \&#din[0] \&#"
mutant mover "reads ahead past its buffer"               "s#(fcnt != 2'd2 | pop)#(1'b1)#"
mutant mover "pops a word on its even byte"              "s#wire pop   = b2_ack \& half;#wire pop   = b2_ack;#"
mutant mover "push and pop together loses a word"        "s#if (fcnt == 2'd1) fb0 <= rom_data_in;#if (fcnt == 2'd1) ;#"
mutant mover "a zero length goes busy"                   "s#\& (r_len\[15:1\] != 15'd0)##"
mutant mover "source high byte ignored"                  "s#4'h2: r_src\[23:16\] <= din;#4'h2: ;#"
mutant mover "retries not counted"                       "s#retries <= retries + 8'd1;##"
mutant mover "decode ignores A22"                        "s#assign reg_hit = sysbank \& #assign reg_hit = #"
mutant mv2   "mover granted over the mixer"              "s#wire g_mx = ~x_busy \& ~g_sd \& mx_want;#wire g_mx = ~x_busy \& ~g_sd \& mx_want \& ~mv_want;#"
mutant mv2   "mover's byte not taken at the grant"       "s#        x_data <= mv_data;##"
# rev 0.36: the FMV stream port
mutant fstream "a read pops as it starts, not as it ends"   "s#wire pop    = rd_end \& armed \& head_v;#wire pop    = rd_start \& data_hit \& head_v;#"
mutant fstream "every read pops, not just the port's"       "s#if (rd_start \& data_hit) armed <= 1'b1;#if (rd_start) armed <= 1'b1;#"
mutant fstream "padding fetched as payload"                 "s#left    <= r_len;#left    <= r_stride;#"
mutant fstream "the ring never wraps"                       "s#(rec + {3'd0, r_stride} >= r_end) ? r_base : ##"
mutant fstream "fetching ignores GRANT"                     "s#if ((started != r_grant) \& (r_len != 16'd0)) begin#if (r_len != 16'd0) begin#"
mutant fstream "a seek doesn't wait for the fetch in flight" "s#wire flush  = seek_pend \& ~req;#wire flush  = seek_pend;#"
mutant fstream "the FIFO can overfill"                      "s#(mcnt < DEPTH - 2)#(1'b1)#"
mutant fstream "an empty read returns the stale head"       "s#if (data_hit) dout = head_v ? head : 8'h00;#if (data_hit) dout = head;#"
mutant fstream "underruns not counted"                      "s#if (und_n != 16'hFFFF) und_n <= und_n + 16'd1;##"
mutant fstream "the port is only \$6000-\$6FFF"               "s#(addr_q\[15:13\] == 3'b011);#(addr_q[15:12] == 4'h6);#"
mutant fstream "the port ignores the bank number"           "s#(addr_q\[21:16\] == 6'h33) \& ##"
mutant fstream "pops not counted"                           "s#pops <= pops + 24'd1;##"
mutant fs2 "stream port granted over an access in flight"   "s#wire g_fs = ~x_busy \& #wire g_fs = #"
mutant fs2 "stream port ack carries a stale byte"           "s#fs_ack <= 1'b1; fs_rdata <= ram_din;#fs_ack <= 1'b1;#"
# G0: the second bus
mutant sram2 "hash ignores A15-A8, so a stuck A9 aliases unseen"  's#a19\[7:0\] ^ a19\[15:8\] ^#a19[7:0] ^#'
mutant sram2 "WE falls with the address (no setup)"               "s#we_n_r <= 1'b1;                       // clock 0#we_n_r <= 1'b0;                       // clock 0#"
mutant sram2 "WE held through the last clock (no hold)"           "s#(c < r_len - 4'd2)#(c < r_len - 4'd1)#"
mutant sram2 "every access one clock short"                       "s#wire       last = (c == r_len - 4'd1);#wire       last = (c == r_len - 4'd2);#"
mutant sram2 "later mismatches overwrite the first"              "s#if (!f_fail) begin#if (1'b1) begin#"
mutant sram2 "verify-only still writes"                           "s#st   <= r_mode\[3\] ? S_READ : S_WRITE;#st   <= S_WRITE;#"
mutant sram2 "LFSR not restarted for the read pass"               "/st   <= S_READ;/{n;s#lfsr <= seed_ok;#lfsr <= lfsr;#}"
mutant sram2 "SD bytes queued with the MCU burst address"      "s#push_word = sd_byte ? {sd_addr, sd_data}#push_word = sd_byte ? {mw_addr, sd_data}#"
mutant sram2 "checksum s2 adds the old s1"                      "s#ck_s2   <= ck_s2 + ck_s1n;#ck_s2   <= ck_s2 + ck_s1;#"
mutant sram2 "checksum stops one byte early"                    "s#if (ck_left == 24'd1) ck_run <= 1'b0;#if (ck_left == 24'd2) ck_run <= 1'b0;#"
mutant sram2 "checksum reads one address over and over"         "s#ck_a    <= ck_a + 19'd1;##"
mutant sram2 "an SD grant reads instead of writing"               "s#x_we   <= 1'b1;#x_we   <= 1'b0;#"
mutant sram2 "SD byte caught as the strobe falls, before its low nibble" "s#sd_active \& sd_we_n \& ~sd_we_q#sd_active \& ~sd_we_n \& sd_we_q#"
mutant sram2 "mixer ack carries a stale byte"                    "s#mx_ack <= 1'b1; mx_rdata <= ram_din;#mx_ack <= 1'b1;#"

# G2: the serial mixer, co-simulated against ref/mix_ref.c (scene 2)
mutant mix "mirror weights not zeroed at t = 0"        "s#tz <= (frac\[15:8\] == 8'd0);#tz <= 1'b0;#"
mutant mix "a loop goes back to 0, not the loop start"  "s#nf <= {1'b0, lstart};#nf <= 20'd0;#"
mutant mix "8-bit sample lands in the low byte"         "s#p3 <= {mx_rdata ^ 8'h80, 8'd0};#p3 <= {8'd0, mx_rdata ^ 8'h80};#"
mutant mix "stereo frame stride ignored"                "s#wire \[1:0\] sh = {1'b0, w16} + {1'b0, st2};#wire [1:0] sh = {1'b0, w16};#"
mutant mix "keyoff wins over keyon"                     "s#on_l     <= pend_on;#on_l     <= pend_on \& ~pend_off;#"
mutant mix "left gain used for both sides"              "s#opb = {9'd0, gr}; tag_i = T_MR;#opb = {9'd0, gl}; tag_i = T_MR;#"
mutant mix "master jumps instead of ramping"            "s#if (master < r_mtgt) master <= master + 9'd1;#if (master < r_mtgt) master <= r_mtgt;#"
mutant mix "a voice ends three frames early"            "s#({1'b0, len} + 20'd3)#{1'b0, len}#"
mutant mix "interpolation sum carries over between voices" "s#T_ACC0: acc  <= mp\[31:0\];#T_ACC0: acc  <= acc + mp[31:0];#"
mutant mix "16-bit sample bytes swapped"                "s#p3 <= {mx_rdata, lo};#p3 <= {lo, mx_rdata};#"
mutant mix "phase carry dropped"                        "s#n    <= t_sum\[2:0\] + {2'd0, frac_sum\[16\]};#n    <= t_sum[2:0];#"
mutant mix "mix not cleared between passes"             "s#mixl <= 24'sd0; mixr <= 24'sd0;##"

# G2: the lean DAC stage
mutant dac "the first quarter step is a half"            "s#2'd1:    quarter = d >>> 2;#2'd1:    quarter = d >>> 1;#"
mutant dac "left and right swapped on the wire"          "s#smpshift <= lrck ? ip_l#smpshift <= lrck ? ip_r#"
mutant dac "the DAC's clocks run before audio is enabled" "s#always @(posedge clk) if (mix_en) audio_live <= 1'b1;#always @(posedge clk) audio_live <= 1'b1;#"

# G3: stream voices, against scene 3 (head -> ring, a stall, both publish paths)
MARGS="+dir=mix_s3 +frames=420"
mutant mix "an underrun still advances the index"       "s#if (!und) nf <= nf + 20'd1;#nf <= nf + 20'd1;#"
mutant mix "the ring position never wraps"                  "s#rp <= (rp_inc == rsize) ? 19'd0 : rp_inc;#rp <= rp_inc;#"
mutant mix "the ring position moves on an underrun"         "s#if (stream \& ~is_head \& ~und) rp#if (stream \& ~is_head) rp#"
mutant mix "the ring position moves on head frames"         "s#if (stream \& ~is_head \& ~und) rp#if (stream \& ~und) rp#"
mutant mix "keyon leaves the ring position"                 "s#ph <= 1'b0; rp <= 19'd0;#ph <= 1'b0;#"
mutant mix "the past-head bit is never set"              "s#if (ph | past_end) ph <= 1'b1;#ph <= 1'b0;#"
mutant mix "a stream ends like a one-shot"               "s#ended = ~stream \& (~loop#ended = (~loop#"
mutant mix "the guard reads lane 0 for every voice"      "s#(lane ? wr1 : wr0) - nf;#wr0 - nf;#"
mutant mix "an SPI publish always lands on lane 0"       "s#if (mcu_wr_lane) wr1 <= mcu_wr_val; else wr0 <= mcu_wr_val;#wr0 <= mcu_wr_val;#"
mutant mix "the read index is published to lane 0 only"  "s#if (lane) rd1 <= nf; else rd0 <= nf;#rd0 <= nf;#"
mutant mix "lane 0 underruns are not counted"            "s#if (und0 != 8'hFF) und0 <= und0 + 8'd1;##"
# lean-audio rev 0.30: IMA ADPCM and unsigned 8-bit, against scene 4
MARGS="+dir=mix_s4 +frames=420"
mutant mix "8-bit samples read as signed"                "s#{mx_rdata ^ 8'h80, 8'd0}#{mx_rdata, 8'd0}#"
mutant mix "a header's index is not clamped"             "s#(mx_rdata > 8'd88) ? 7'd88 : mx_rdata\[6:0\]#mx_rdata[6:0]#"
mutant mix "nibbles taken high one first"                "s#a_j\[0\] ? mx_rdata\[7:4\] : mx_rdata\[3:0\]#a_j[0] ? mx_rdata[3:0] : mx_rdata[7:4]#"
mutant mix "the loop jump keeps the decoder state"       "s#st <= (~stream \& adpcm \& loop \& (nf >= {1'b0, lend}) \& rep_ok) ? S_RS1 : S_FB;#st <= S_FB;#"
mutant mix "the loop start is never remembered"          "s#\& adpcm \& loop \& (nf == {1'b0, lstart});#\& 1'b0;#"
mutant mix "the loop start's position not remembered"    "s#S_FLO: if (snap) begin ab = {v, 5'd15}; we_b = 1'b1;#S_FLO: if (snap) begin ab = {v, 5'd15}; we_b = 1'b0;#"
mutant mix "the step index never clamps at 0"            "s#a_idx_sum\[7\] ? 7'd0 :#1'b0 ? 7'd0 :#"
mutant mix "the step index never clamps at 88"           "s#(a_idx_sum > 8'd88) ? 7'd88 :#1'b0 ? 7'd88 :#"
mutant mix "the predictor wraps instead of clamping"     "s#(a_sum > 18'sd32767) ? 16'sh7FFF#1'b0 ? 16'sh7FFF#"
mutant mix "the block address never steps"               "s#if (a_wrap) ablk <= ablk + {6'd0, ab_len};##"
mutant mix "keyon keeps the old decoder state"           "s#pred <= 16'sd0; aidx <= 7'd0; apos <= 13'd0; ablk <= base;##"
mutant mix "the step/2 term is dropped"                  "s#(nib\[1\] ? {3'd0, stp_q\[14:1\]} : 17'd0)#17'd0#"
mutant mix "a block is one sample short"                 "s#- 14'd7;#- 14'd8;#"
# rev 0.41-0.45: the handles, a play in one write (scene 6). Rev 0.53: what the
# 65816 sees at once is hardware (the voice, the reservation, the queue); the
# rest is the control engine's program (amutant) and its engine (mctl)
MARGS="+dir=mix_s6 +frames=1400"
mutant mix "a play may take voice 2"                     "s#~t_busy \& 16'hFFF8;#~t_busy \& 16'hFFFC;#"
mutant mix "a play takes a voice already keyed on"       "s#wire \[15:0\] t_busy = active | pend_on | resv;#wire [15:0] t_busy = active | resv;#"
mutant mix "the highest free voice, not the lowest"      "s#for (pj = 15; pj >= 0; pj = pj - 1)#for (pj = 0; pj <= 15; pj = pj + 1)#"
mutant mix "a play with no voice free is not counted"    "s#if (dropped != 8'hFF) dropped <= dropped + 8'd1;##"
mutant mix "the overrides stay armed after a play"       "s#volo_on <= 1'b0; pano_on <= 1'b0;##"
mutant mix "the record's word pointer doesn't step"      "s#4'hD: begin tw <= tw + 3'd1; if (tw == 3'd7) th <= th + 8'd1; end#4'hD: ;#"
# rev 0.59: the records on the second bus
mutant mix "a record's bytes read in the wrong order"     "s#hq   <= {mx_rdata, hq\[31:8\]};#hq   <= {hq[23:0], mx_rdata};#"
mutant mix "a record word written over word 0"         "s#hb_a <= {th, tw};#hb_a <= {th, 3'd0};#"
mutant mix "a record word's byte 3 not written"         "s#if (hb_k == 2'd3) hw_p <= 1'b0;#if (hb_k == 2'd2) hw_p <= 1'b0;#"
mutant mix "a record word read from its byte 1"        "s#hr_k <= 2'd0; hr_a <= h_ra;#hr_k <= 2'd1; hr_a <= h_ra;#"
mutant mix "a play's key-on never reaches the masks"     "s#: 16'd0) | tg_key;#: 16'd0);#"
mutant mix "a reservation never ends"                    "s#resv   <= resv \& ~tg_key;#resv   <= resv;#"
mutant mix "the queue's head never moves"                "s#if (c_pop) rq_r <= rq_r + 4'd1;##"
mutant mix "a request queued with the voice's bits wrong" "s#2'b00, t_pick\[3:0\], din,#2'b00, 4'd3, din,#"
mutant mix "the volume override's value not queued"      "s#din, volo, volo_on, pano};#din, 9'd0, volo_on, pano};#"
amutant "the volume override ignored"                    "s#andi r14, r1, 0x100 #andi r14, r0, 0x100 #"
amutant "the pan override ignored"                       "s#shri r15, r2, 31 #shri r15, r0, 31 #"
amutant "panning left leaves the right side alone"       "s#shri r24, r25, 7#shri r24, r14, 0#"
amutant "the far side scaled by pan, not 128 - pan"      "s#sub  r25, r25, r15#mov  r25, r15#"
amutant "the gains' sides swapped"                       "s#shli r24, r24, 16#shli r24, r24, 15#"
amutant "a resident play is made a stream"               "s#lui  r19, 0x2500#lui  r19, 0x2D00#"
amutant "the ADPCM bit dropped"                          "s#lui  r19, 0x2500#lui  r19, 0x0500#"
amutant "the record's loop bit dropped"                  "s#lui  r19, 0x2500#lui  r19, 0x2100#"
amutant "the block align not written"                    "s#stv  r4, 5, r19#stv  r4, 5, r0#"
amutant "the record's loop start not written"            "s#stv  r4, 2, r18#stv  r4, 2, r0#"
amutant "the record's loop end and repeats not written"  "s#stv  r4, 6, r19#stv  r4, 6, r0#"
amutant "a play never keys on"                           "s#sts  W_KEYON, r4, r0#nop#"
# rev 0.44: loop end, repeat count (the pass, in hardware), stop by handle
mutant mix "the repeats never count down"                "s#if (rrep != 8'd0) rcnt <= rcnt - 8'd1;##"
mutant mix "the loop end ignored"                        "s#wire \[18:0\] lend   = (rsize == 19'd0) ? len : rsize;#wire [18:0] lend   = len;#"
mutant mix "a 0 loop end is not the length"              "s#wire \[18:0\] lend   = (rsize == 19'd0) ? len : rsize;#wire [18:0] lend   = rsize;#"
mutant mix "a spent loop never ends"                     "s#ended = ~stream \& (~loop | ~rep_ok) \&#ended = ~stream \& ~loop \&#"
mutant mix "keyon doesn't load the repeats"              "s#rp <= 19'd0; rcnt <= rrep;#rp <= 19'd0;#"
mutant mix "the repeats left not stored"                 "s#wd_b = {rcnt, 7'd0, ph, frac};#wd_b = {15'd0, ph, frac};#"
mutant mix "the repeat count not loaded"                 "s#rsize <= qb\[18:0\]; rrep <= qb\[31:24\];#rsize <= qb[18:0]; rrep <= 8'd0;#"
mutant mix "a stop is never queued"                      "s#end else if (tg_wr \&\& addr_q\[3:0\] == 4'h4 \&\& rq_n != 5'd16) begin#end else if (1'b0) begin#"
mutant mix "the stop's key-off never reaches the masks"  "s#: 16'd0) | tg_off;#: 16'd0);#"
amutant "stop by handle keys off nothing"                "s#st_off: sts  W_KEYOFF, r7, r0#st_off: nop#"
amutant "stop by handle ignores the 65816's key-on"      "s#ori  r9, r5, 0x100 #andi r8, r8, 0xFF \n        ori  r9, r5, 0 #"
# rev 0.45: the pitch override (scene 6)
mutant mix "the pitch's low byte dropped"                "s#4'h5: pito\[7:0\] <= din;##"
mutant mix "the pitch's high write doesn't arm"          "s#pito\[15:8\] <= din; pito_on <= 1'b1;#pito[15:8] <= din;#"
mutant mix "the pitch override never disarms"            "s#pano_on <= 1'b0; pito_on <= 1'b0;#pano_on <= 1'b0;#"
amutant "the pitch override ignored"                     "s#shri r18, r2, 30 #shri r18, r0, 30 #"
amutant "the pitch not clamped"                          "s#bnz  p_sclamp #nop #"
amutant "the pitch ratio off by a bit"                   "/bnz  p_sclamp/{n;s#shri r18, r18, 14#shri r18, r18, 13#}"
# rev 0.50: steering (scene 11)
MARGS="+dir=mix_s11 +frames=1000"
mutant mix "a steer's match ignores the 65816's key-on"  "s#wire       st_ok = vhv\[st_v\] \& (vh_sq == s_h);#wire       st_ok = (vh_sq == s_h);#"
mutant mix "a steer of another handle is made"           "s#wire       st_ok = vhv\[st_v\] \& (vh_sq == s_h);#wire       st_ok = vhv[st_v];#"
mutant mix "a play's handle isn't recorded for steering" "s#if (vh_we) begin vh_s\[vh_wa\] <= vh_wd; vh_e\[vh_wa\] <= vh_wd; end#if (vh_we) vh_e[vh_wa] <= vh_wd;#"
amutant "a steer's pitch not written"                    "s#s_ok:   stv  r4, 3, r18#s_ok:   nop#"
amutant "a steer's gains not written"                    "/s_ok:   stv  r4, 3, r18/{n;s#stv  r4, 4, r16#nop#}"
amutant "a steer's pitch not clamped"                    "s#bnz  s_clamp#nop#"
# rev 0.59: record words written all through every pass (+hstress)
MARGS="+dir=mix_s12 +frames=900 +hstress"
mutant mix "the mixer sees the records' acks"            "s#wire       mx_ack  = mx_ack_in \& ~ho;#wire       mx_ack  = mx_ack_in;#"
# Not here: a record write that waits for the port to go idle instead of
# taking it at the mixer's next ack. Even the effects leave the port idle often
# enough that a word drains in the four writes before the next (no overrun at
# s8 or s12 under +hstress without it); on the cart SD DMA stretches every
# access, and the ack rule is what bounds the wait.
MARGS="+dir=mix_s8 +frames=1900"
mutant mix "a record write drops the mixer's byte"       "s#assign mx_wdata = ho ? hb\[7:0\] : fx_wdata;#assign mx_wdata = hb[7:0];#"
# rev 0.46: envelopes (scene 7)
# plays back to back, and a stop that reaches voice 15: scene 12 (rev 0.55)
MARGS="+dir=mix_s12 +frames=900"
mutant mctl "a handle read a clock early (its RAM's)"     "s#x_done = (xc == (x_slow ? 2'd2 : 2'd1));#x_done = (xc == 2'd1);#"
mutant mctl "a product taken a clock early"               "s#O_MUL, O_SHLI, O_SHRI, O_SHLV, O_SHRV: begin x_done = (xc == 2'd2);#O_MUL, O_SHLI, O_SHRI, O_SHLV, O_SHRV: begin x_done = (xc == 2'd1);#"
mutant mix "a play's handle not written"                 "s#if (vh_we) begin vh_s\[vh_wa\] <= vh_wd; vh_e\[vh_wa\] <= vh_wd; end#if (vh_we) vh_s[vh_wa] <= vh_wd;#"
mutant mix "a play takes a voice another play reserved"  "s#wire \[15:0\] t_busy = active | pend_on | resv;#wire [15:0] t_busy = active | pend_on;#"
amutant "stop by handle stops at voice 15's neighbour"   "s#subi r10, r7, 16#subi r10, r7, 15#"
MARGS="+dir=mix_s7 +frames=3000"
mutant mix "an envelope voice's pass takes W3/W4"        "s#(envv\[v\] \& (k == 4'd3)) ? 5'd21 : (envv\[v\] \& (k == 4'd4)) ? 5'd22 : ##"
mutant mix "the 65816's key-on keeps the envelope"       "s#      envv <= envv \& ~{din, lat_on};##"
mutant mix "the envelope job is never asked"             "s#if (v == {passes\[1:0\], 2'b11}) begin env_req <= 1'b1;#if (1'b0) begin env_req <= 1'b1;#"
mutant mix "the envelope job's group not latched"        "s#env_grp <= passes\[1:0\]; end#env_grp <= 2'd0; end#"
mutant mix "a release ending doesn't end the voice"      "s#wire        c_actclr = c_swe \& (c_sa == W_ACTCLR);#wire        c_actclr = 1'b0;#"
mutant mix "a release asked is never kept"               "s#if (c_swe \&\& c_sa == W_RELSET) r = r | c_bit;##"
amutant "the fill doesn't store the attack's factor"     "s#stv  r4, 27, r20#stv  r4, 27, r0#"
amutant "a play's W22 isn't silent at the start"         "s#bnz  p_z22#nop#"
amutant "a pitch-only play isn't an envelope voice"      "s#or   r22, r19, r21#mov  r22, r19#"
amutant "a stop keys an envelope off at once"            "s#bz   st_off#b    st_off#"
amutant "a release is never asked"                       "s#sts  W_RELSET, r7, r0#nop#"
amutant "the engine updates nothing"                     "s#jal  env_update#nop#"
amutant "the engine's group ignores the pass"            "s#shli r2, r1, 2 #shli r2, r0, 2 #"
amutant "a release never ends the voice"                 "s#sts  W_ACTCLR, r2, r0#nop#"
amutant "the attack never turns to decay"                "/mov  r25, r9/{n;s#ori  r26, r0, 1#ori  r26, r0, 0#}"
amutant "the decay ignores the sustain level"            "s#shli r20, r20, 11#shli r20, r0, 11#"
amutant "the decay steps by the attack's code"           "s#shri r20, r12, 16\$#shri r20, r12, 23#"
amutant "the release steps by the decay's code"          "s#        andi r20, r12, 127#        shri r20, r12, 16\n        andi r20, r20, 127#"
amutant "whole mode steps by time"                       "/bz   e_d1/{n;s#mov  r24, r20#ori  r24, r0, 1#}"
amutant "no release ramp in whole mode"                  "s#andi r10, r23, 2 #andi r10, r0, 2 #"
amutant "the release ramp on a forever loop too"         "s#bnz  e_used#nop#"
amutant "the repeats not in the effect's length"         "s#add  r26, r22, r26#mov  r26, r22#"
amutant "the passes done not counted"                    "s#add  r12, r12, r6#add  r12, r12, r0#"
amutant "a forever loop's length is the sound's"         "s#mov  r26, r24#mov  r26, r22#"
amutant "the divide a bit short"                         "0,/dstep r18, r16/{/dstep r18, r16/d}"
amutant "the last progress not kept"                     "s#stv  r2, 20, r19#stv  r2, 20, r0#"
amutant "the sweep's direction ignored"                  "s#sub  r22, r21, r20#sub  r22, r20, r21#"
amutant "the sweep's end not held"                       "s#ble  e_qok#b    e_qok#"
amutant "the pitch table an entry off"                   "s#shri r26, r25, 6#shri r26, r25, 5#"
amutant "the octave shift off by one"                    "s#ori  r10, r0, 5#ori  r10, r0, 4#"
amutant "the swept step not clamped"                     "s#bnz  e_stc#nop#"
amutant "a pitch-off voice's step not copied"            "s#e_nopm: ldv  r10, r2, 3#e_nopm: add  r10, r0, r0#"
amutant "a volume-off voice's gains not copied"          "s#e_g4:   li   r12, 0x01FF01FF#e_g4:   li   r12, 0#"
amutant "the stage step's shift off by one"              "s#shri r21, r21, 3#shri r21, r21, 2#"
amutant "a stage step past 32 bits not clamped"          "s#bnz  ei_cl #nop #"
# the engine itself (hx_mctl.v), on the same scene
mutant mctl "the carry inverted"                         "s#if (sets_c) cf <= sum\[32\];#if (sets_c) cf <= ~sum[32];#"
mutant mctl "a right shift one short"                    "s#wire \[4:0\]  sx   = sright ? (5'd0 - sn) : sn;#wire [4:0]  sx   = sright ? (5'd31 - sn) : sn;#"
mutant mctl "the divide step ignores its compare"        "s#O_DSTEP: x_res = d_ge ? d_dif\[31:0\] : d_t\[31:0\];#O_DSTEP: x_res = d_dif[31:0];#"
mutant mctl "an LDH doesn't wait for its word"          "s#O_LDH:   begin x_done = h_ok;#O_LDH:   begin x_done = 1'b1;#"
mutant mctl "MFHI reads the low word"                    "s#wire \[31:0\] hi = mp\[63:32\];#wire [31:0] hi = mp[31:0];#"
mutant mctl "a result not forwarded to the next one"     "s#wire \[31:0\] ra_now = (x_we \& (rd == r_ra)) ? x_res : #wire [31:0] ra_now = #"
mutant mctl "a result not forwarded two behind"          "s#: (w_we \& (w_a == r_rb)) ? w_v : qb_raw;#: qb_raw;#"
# Not here: a 65816 voice-word write colliding with the engine's (the engine
# waits; the scenes never write a voice word while it runs), a full queue (16
# requests at once), and the handle a voice started with (+F): the bench never
# reads it.
MARGS=""


# rev 0.49: the effects, against scene 8 (every path: restarts, the fills,
# ping-pong, freezes, negative feedback, a ringing FIR, saturation, both off)
MARGS="+dir=mix_s8 +frames=1900 +stopfail"
mutant fx  "the history pointer never steps"             "s#hp <= hp - 3'd1;##"
mutant fx  "the echo's fill never ends (reads stay muted)" "s#epos <= 16'd0; efull <= 1'b1;#epos <= 16'd0;#"
mutant fx  "the echo reads stale bytes before its fill"  "s#elive = e_known | efull,#elive = 1'b1,#"
mutant fx  "the reverb reads stale bytes before its fill" "s#rlive = r_known | rfull;#rlive = 1'b1;#"
mutant fx  "ping-pong ignored"                           "s#{2'd0, mP \& e_pp}#3'd0#"
mutant fx  "the right tank shares the left's combs"      "s#fa\[3\] | (mT \& tk)#fa[3]#"
mutant fx  "the right tank's lines at the left's offsets" "s#(tk ? off1 : off0)#off0#"
mutant fx  "the tank pointer counts up"                  "s#rp0 <= rp0 - 13'd1;#rp0 <= rp0 + 13'd1;#"
mutant fx  "negate ignored"                              "s#p1_ng ? -\$signed(ob) : \$signed(ob)#\$signed(ob)#"
mutant fx  "the FIR's byte 1 read as byte 0"             "s#2'd1: c_by = c_lo\[15:8\];#2'd1: c_by = c_lo[7:0];#"
mutant fx  "results not saturated"                       "s#(r21 > 21'sd32767) ? 16'sh7FFF : (r21 < -21'sd32768) ? 16'sh8000 : r21\[15:0\]#r21[15:0]#"
mutant fx  "the sends not saturated"                     "s#(xin > 24'sd32767) ? 16'sh7FFF : (xin < -24'sd32768) ? 16'sh8000 : xin\[15:0\]#xin[15:0]#"
mutant fx  "a write's byte taken before the data RAM has it" "s#q_req  <= need \& ~adv \& ~(is_w \& first);#q_req  <= need \& ~adv;#"
mutant fx  "the second byte at the first's address"       "s#{e_slot, I\[0\], mbn}#{e_slot, I[0], mb}#"
mutant fx  "an echo restart keeps the history"           "s#efull <= 1'b0; erst <= 1'b1;#efull <= 1'b0;#"
mutant fx  "a reverb restart keeps the state"            "s#rfull <= 1'b0; rrst <= 1'b1;#rfull <= 1'b0;#"
mutant fx  "the wet mix at the echo's shift"             "s#p3_x\[1\] ? acc\[31:12\] : acc\[34:15\]#acc[34:15]#"
mutant fx  "write-enable ignored (no freeze)"            "s#((op == O_SWRE) \& e_wen)#(op == O_SWRE)#"
mutant mix "the reverb's send is the echo's"             "s#opb = {10'd0, snd\[7:4\], snd\[7:4\]}; tag_i = T_RV; end#opb = {10'd0, snd[3:0], snd[3:0]}; tag_i = T_RV; end#"
mutant mix "the reverb send at the echo's shift"         "s#T_RV:   s_rv <= s_rv + mp\[32:9\];#T_RV:   s_rv <= s_rv + mp[31:8];#"
mutant mix "a voice's sends never read"                  "s#S_IP1: begin snd <= qb\[7:0\];#S_IP1: begin snd <= 8'h00;#"
mutant mix "the history rotated three places, not four"   "s#S_IP4: begin p0 <= p1; p1 <= p2; p2 <= p3; p3 <= p0; st <= S_W1; end#S_IP4: st <= S_W1;#"
mutant mix "the master's right side from the left"        "s#sat18((st == S_M3) ? mixr : mixl)#sat18(mixl)#"
amutant "a play's sends not written"                     "s#p_dok:  stv  r4, 7, r19#p_dok:  stv  r4, 7, r0#"
amutant "the send override ignored"                      "s#shri r19, r2, 29 #shri r19, r0, 29 #"
mutant mix "the sends not cleared between passes"        "s#s_el <= 24'sd0; s_er <= 24'sd0; s_rv <= 24'sd0;##"
mutant mx2 "a mixer write goes out as a read"            "s#x_we   <= mx_we;#x_we   <= 1'b0;#"
mutant mx2 "a mixer write's byte not taken"              "s#x_data <= mx_wdata;##"
# scene 10: the reverb's fill and its feedback, which scene 8 ends before
MARGS="+dir=mix_s10 +frames=19000 +stopfail"
mutant fx  "the reverb's fill ends a tank turn early"    "s#(rp1 == 13'd1)#(rp1 == 13'd2)#"
mutant fx  "damping's bit 31 kept"                       "s#(pn == 4'd7) ? {3'd0, pv\[30:16\]} :#(pn == 4'd7) ? {{2{pv[31]}}, pv[31:16]} :#"
# rev 0.50: steering, against scene 11 (every frame, the ends, the races, the
# ignored: no play on the voice, the wrong handle, a voice the 65816 keyed on)
MARGS="+dir=mix_s11 +frames=1000 +stopfail"
mutant mix "a steer reads another voice's handle"         "s#vh_sq <= vh_s\[(fx_wr \&\& addr_q\[3:0\] == 4'hF) ? din\[3:0\] : vh_sra\];#vh_sq <= vh_s[vh_sra];#"
mutant mix "a steer checks the voice of the write before"  "s#if (fx_wr \&\& addr_q\[3:0\] == 4'hF) st_vr <= din\[3:0\];#if (fx_wr \&\& addr_q[3:0] == 4'hF \&\& 1'b0) st_vr <= din[3:0];#"
amutant "a steer's ratio ignored (the record's step)"    "/^steer:/,/^s_ok:/s#andi r21, r2, 0xFFFF#ori  r21, r0, 0x4000#"
amutant "a steer's pan ignored (centred)"                "/^steer:/,/^s_ok:/s#sext8 r15, r1#add  r15, r0, r0#"
amutant "a steer writes W4 only"                         "s#^s_ok:   stv  r4, 3, r18#s_ok:   nop#"
amutant "a steer stops after W3"                         "/^s_ok:/,/b    idle/s#stv  r4, 4, r16#nop#"
mutant mix "a steer behind a queued play is lost"         "s#end else if (st_pend \&\& st_ok \&\& rq_n != 5'd16) begin#end else if (st_pend \&\& st_ok \&\& rq_n == 5'd0) begin#"
mutant mix "an ignored steer not reported"                "s#if (st_pend) s_last <= (st_ok \&\& rq_n != 5'd16) ? 8'h00 : 8'hFF;#if (st_pend) s_last <= 8'h00;#"
mutant mix "the steer's volume bit 8 dropped"             "s#4'hB: s_vol\[8\] <= din\[0\];##"
mutant mix "the steer's ratio high byte to the low"       "s#4'hD: s_rat\[15:8\] <= din;#4'hD: s_rat[7:0] <= din;#"
MARGS=""

# G3: the ARM's side of the lanes, the SPI commands in mcu_cmd.v
mutant mcu "a publish ignores which lane it named"       "s#str_wr_lane <= cmd_data\[0\];#str_wr_lane <= 1'b0;#"
mutant mcu "the read-back tears: middle byte read live"  "s#MCU_DATA_IN_BUF <= STR_RD_BUF\[15:8\];#MCU_DATA_IN_BUF <= str_rd0[15:8];#"

# G3: SPI $CC bursts -- the ARM's buffered stream writes
mutant mcu   "a burst writes every byte to the same address"   "s#MW_NEXT <= MW_NEXT + 19'd1;##"
mutant sram2 "an MCU burst byte is never queued"               "s#wire       sd_push = sd_byte | mw_we;#wire       sd_push = sd_byte;#"

# T14 (rev 0.34): the actor engine's SNES side and its second-bus port, under
# the chaos case (random camera, OBSEL and options; frames wrapping the bus)
MARGS="+case=10"
mutant ae_if "table window loses A11"                    "s#wire \[10:0\] tbl_wa = {addr_q\[11\], addr_q\[9:0\]};#wire [10:0] tbl_wa = {1'b0, addr_q[9:0]};#"
mutant ae_if "table decode ignores A22"                  "s#wire tbl_hit = sysbank \& #wire tbl_hit = #"
mutant ae_if "windows in every bank"                     "s#wire win     = sysbank \& (addr_q\[21:16\] == 6'h32) \& #wire win     = sysbank \& #"
mutant ae_if "OAM and results windows swapped"           "s#wire oam_hit = win \& ~addr_q\[11\];#wire oam_hit = win \& addr_q[11];#"
mutant ae_if "camera x high byte never written"          "s#4'h5: r_cx\[15:8\]   <= din;##"
mutant ae_if "OBSEL register never written"              "s#4'h2: r_obsel      <= din;##"
mutant ae_if "OAM latch ignored"                         "s#oam_latch <= cmd_wr \& din\[2\];#oam_latch <= 1'b0;#"
mutant ae_if "results latch ignored"                     "s#res_latch <= cmd_wr \& din\[3\];#res_latch <= 1'b0;#"
mutant ae_if "ready flags not cleared at GO"             "s#      oam_rdy <= 1'b0;##"
mutant ae_if "status TAKEN is not busy"                  "s#2'd0, res_rdy, oam_rdy, taken, busy}#2'd0, res_rdy, oam_rdy, ~busy, busy}#"
mutant ae_if "CLEAR ignored"                             "s#clear     <= cmd_wr \& din\[1\];#clear     <= 1'b0;#"
mutant ae2   "actor ack carries a stale byte"            "s#ae_ack <= 1'b1; ae_rdata <= ram_din;#ae_ack <= 1'b1;#"
mutant ae2   "actor granted over an access in flight"    "s#wire g_ae = ~x_busy \& #wire g_ae = #"
mutant ae2   "actor reads the mover's address"           "s#x_addr <= ae_addr;#x_addr <= mv_addr;#"
MARGS=""

# rev 0.35: the hardware multiplier
mutant mul "signed product computed unsigned"           "s#ps <= \$signed(a) \* \$signed(b);#ps <= a * b;#"
mutant mul "A high byte never written"                  "s#4'h1: a\[15:8\] <= din;##"
mutant mul "decode ignores A22"                         "s#assign reg_hit = ~addr_q\[22\] \& #assign reg_hit = #"
mutant mul "unsigned product bytes 0 and 1 swapped"     "s#4'h5:    dout = pu\[15:8\];#4'h5:    dout = pu[7:0];#"
mutant mul "signed top byte read from the unsigned product" "s#4'hB:    dout = ps\[31:24\];#4'hB:    dout = pu[31:24];#"

# rev 0.51: the PSRAM window
mutant win "the default isn't the range's own"          "s#initial top = 3'b001;#initial top = 3'b100;#"
mutant win "0 is taken, showing the ROM writable"       "s#top <= din\[2\] ? din\[2:0\] : 3'b001;#top <= din[2:0];#"
mutant win "decode ignores A22"                         "s#assign reg_hit   = ~addr_q\[22\] \& #assign reg_hit   = #"
mutant win "decode misses the low address bit"          "s#addr_q\[15:0\] == 16'h3CD0#addr_q[15:1] == 15'h1E68#"
mutant win "window covers \$C0-\$FF"                    "s#assign in_window = \&addr_q\[23:21\];#assign in_window = \&addr_q[23:22];#"
mutant win "window misses bank \$FF's neighbour rule"    "s#assign in_window = \&addr_q\[23:21\];#assign in_window = \&addr_q[23:21] \& ~\&addr_q[20:16];#"
mutant win "a read writes"                              "s#if (wr_end \& reg_hit)#if (reg_hit)#"
mutant win "bit 0 reads back as 0"                      "s#assign dout      = {5'b00000, top};#assign dout      = {5'b00000, top[2:1], 1'b0};#"

rm -rf "$T"
[ "$bad" -eq 0 ] && echo "TB PASS: directed tests + negative controls" || { echo "TB FAIL"; exit 1; }
