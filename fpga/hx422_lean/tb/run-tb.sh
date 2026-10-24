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
    *)   echo "hx_$1.v" ;;
  esac
}

tb_for() {
  case $1 in
    ae2)    echo "hx_ae_if_tb.v" ;;
    fs2)    echo "hx_fstream_tb.v" ;;
    mv2)    echo "hx_mover_tb.v" ;;
    *)      echo "hx_$1_tb.v" ;;
  esac
}

srcs_for() {
  case $1 in
    sram2)     echo "../hx_sram2.v sram_model.v" ;;
    fstream|fs2) echo "../hx_fstream.v ../hx_sram2.v sram_model.v" ;;
    mover|mv2) echo "../hx_mover.v ../hx_sram2.v sram_model.v" ;;
    mix)       echo "../hx_mix.v ../hx_sram2.v sram_model.v" ;;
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
mkdir -p mix_s1 mix_s2
./mix_ref scene 1 mix_s1
./mix_ref scene 2 mix_s2
mkdir -p mix_s3
./mix_ref scene 3 mix_s3
mkdir -p mix_s4
./mix_ref scene 4 mix_s4
mkdir -p mix_s5
./mix_ref scene 5 mix_s5
mkdir -p mix_s6
./mix_ref scene 6 mix_s6

for m in sys sram2 mix dac mcu mul fstream mover; do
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
vvp -n hx_mix_sim +dir=mix_s5 +frames=720 | grep -E "^(PASS|FAIL)"
vvp -n hx_mix_sim +dir=mix_s5 +frames=720 | grep -q "^PASS" || { echo "TB FAIL: hx_mix scene 5"; exit 1; }
vvp -n hx_mix_sim +dir=mix_s6 +frames=1400 | grep -E "^(PASS|FAIL)"
vvp -n hx_mix_sim +dir=mix_s6 +frames=1400 | grep -q "^PASS" || { echo "TB FAIL: hx_mix scene 6"; exit 1; }

# T14: the actor engine on the SNES bus, replaying the engine's co-sim
# vectors (sort, pins, chaos with bus wraps, dense collisions, the pile)
sh $ACTOR/tb/run-cosim.sh build > /dev/null
iverilog -g2012 -Wall -o hx_ae_if_sim hx_ae_if_tb.v $(srcs_for ae_if)
for c in 0 5 10 16 31; do
  vvp -n hx_ae_if_sim +case=$c | grep -E "^(PASS|FAIL)"
  vvp -n hx_ae_if_sim +case=$c | grep -q "^PASS" || { echo "TB FAIL: hx_ae_if case $c"; exit 1; }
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
  if [ "$(cksum < "../$mf")" = "$(cksum < "$T/$mf")" ]; then    # MSYS2 has no cmp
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

mutant sys "RESET vector served"        's/& ~vec_rst;/;/'
mutant sys "prescaler off by one"       "s/presc == 7'd95/presc == 7'd94/"
mutant sys "tick bytes read live"       's/dout = snap\[/dout = ticks[/'
mutant sys "reset does not disarm"      "s/      armed <= 1'b0;\$/      armed <= armed;/"
mutant sys "flag lost if the clock died first (the rev 0.3 cart bug)" "s/if (armed) armed_at_reset <= 1'b1;/armed_at_reset <= armed;/"
# T6: the arbiter
# (F1-F2: the staging copier and its arbiter client had mutants here until rev
# 0.37 removed the copier; both FMV modes read the stream port, below)
# rev 0.38: the PSRAM -> second-bus mover
mutant mover "length's bit 0 kept (writes one byte too many)" "s#wleft  <= {s_len\[15:1\], 1'b0};#wleft  <= s_len;#"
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
mutant mover "the job port never starts a job"           "s#wire start   = r_start | j_start;#wire start   = r_start;#"
mutant mover "a port job uses the registers' source"     "s#wire \[23:0\] s_src = j_start ? j_src : r_src;#wire [23:0] s_src = r_src;#"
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
mutant mix "mix not cleared between passes"             "s#if (st == S_IDLE \&\& tick) begin mixl <= 24'sd0; mixr <= 24'sd0; end##"

# G2: the lean DAC stage
mutant dac "the first quarter step is a half"            "s#2'd1:    quarter = d >>> 2;#2'd1:    quarter = d >>> 1;#"
mutant dac "left and right swapped on the wire"          "s#smpshift <= lrck ? ip_l#smpshift <= lrck ? ip_r#"
mutant dac "the DAC's clocks run before audio is enabled" "s#always @(posedge clk) if (mix_en) audio_live <= 1'b1;#always @(posedge clk) audio_live <= 1'b1;#"

# G3: stream voices, against scene 3 (head -> ring, a stall, both publish paths)
MARGS="+dir=mix_s3 +frames=420"
mutant mix "an underrun still advances the index"       "s#if (!und) nf <= nf + 20'd1;#nf <= nf + 20'd1;#"
mutant mix "the ring position never wraps"                  "s#rp <= (rp_inc == rsize) ? 19'd0 : rp_inc;#rp <= rp_inc;#"
mutant mix "the ring position moves on an underrun"        "s#\& ~is_head \& ~und \& ~own_end) rp#\& ~is_head \& ~own_end) rp#"
mutant mix "the ring position moves on head frames"        "s#if (stream \& ~is_head \& ~und \& ~own_end) rp#if (stream \& ~und \& ~own_end) rp#"
mutant mix "keyon leaves the ring position"                 "s#ph <= 1'b0; rp <= 19'd0;#ph <= 1'b0;#"
mutant mix "the past-head bit is never set"              "s#if (ph | past_end) ph <= 1'b1;#ph <= 1'b0;#"
mutant mix "a stream ends like a one-shot"                 "s#ended = (~stream \& ~loop \&#ended = (~loop \&#"
mutant mix "the guard reads lane 0 for every voice"        "s#(own ? wrv : lane ? wr1 : wr0) - nf;#(own ? wrv : wr0) - nf;#"
mutant mix "an SPI publish always lands on lane 0"       "s#if (mcu_wr_lane) wr1 <= mcu_wr_val; else wr0 <= mcu_wr_val;#wr0 <= mcu_wr_val;#"
mutant mix "the read index is published to lane 0 only"  "s#if (lane) rd1 <= nf; else rd0 <= nf;#rd0 <= nf;#"
mutant mix "lane 0 underruns are not counted"            "s#if (und0 != 8'hFF) und0 <= und0 + 8'd1;##"
# lean-audio rev 0.30: IMA ADPCM and unsigned 8-bit, against scene 4
MARGS="+dir=mix_s4 +frames=420"
mutant mix "8-bit samples read as signed"                "s#{mx_rdata ^ 8'h80, 8'd0}#{mx_rdata, 8'd0}#"
mutant mix "a header's index is not clamped"             "s#(mx_rdata > 8'd88) ? 7'd88 : mx_rdata\[6:0\]#mx_rdata[6:0]#"
mutant mix "nibbles taken high one first"                "s#a_j\[0\] ? mx_rdata\[7:4\] : mx_rdata\[3:0\]#a_j[0] ? mx_rdata[3:0] : mx_rdata[7:4]#"
mutant mix "the loop jump keeps the decoder state"       "s#pred <= spred; aidx <= sidx; apos <= spos; ablk <= sblk;##"
mutant mix "the loop start is never remembered"          "s#spred <= pred; sidx <= aidx; spos <= apos; sblk <= ablk;##"
mutant mix "the step index never clamps at 0"            "s#a_idx_sum\[7\] ? 7'd0 :#1'b0 ? 7'd0 :#"
mutant mix "the step index never clamps at 88"           "s#(a_idx_sum > 8'd88) ? 7'd88 :#1'b0 ? 7'd88 :#"
mutant mix "the predictor wraps instead of clamping"     "s#(a_sum > 18'sd32767) ? 16'sh7FFF#1'b0 ? 16'sh7FFF#"
mutant mix "the block address never steps"               "s#if (a_wrap) ablk <= ablk + {6'd0, ab_len};##"
mutant mix "keyon keeps the old decoder state"           "s#pred <= 16'sd0; aidx <= 7'd0; apos <= 13'd0; ablk <= base;##"
mutant mix "the step/2 term is dropped"                  "s#(nib\[1\] ? {3'd0, stp_q\[14:1\]} : 17'd0)#17'd0#"
mutant mix "a block is one sample short"                 "s#- 14'd7;#- 14'd8;#"
# rev 0.40: own-guard voices, PSRAM sound effects (scene 5)
MARGS="+dir=mix_s5 +frames=720"
mutant mix "own guard reads the lane's write index"      "s#(own ? wrv : lane ? wr1 : wr0) - nf;#(lane ? wr1 : wr0) - nf;#"
mutant mix "a reader that is ahead is not refused"       "s#(own ? gdist\[19\] :#(own ? 1'b0 :#"
mutant mix "own guard bounded by the ring, as a lane's"   "s#(own ? gdist\[19\] : (gdist > {1'b0, rsize}))#(gdist > {1'b0, rsize})#"
mutant mix "an own-guard voice never ends"               "s#| (own \& (nf >= ({1'b0, lstart} + 20'd3)));#| 1'b0;#"
mutant mix "past the end the guard still applies"        "s#if (own_end) begin #if (1'b0) begin #"
mutant mix "a write does not clear the own-guard count"  "s#if (str_wr \&\& addr_q\[3:0\] == 4'h7) und2 <= 8'd0;##"
mutant mix "own-guard underruns not counted"             "s#if (und2 != 8'hFF) und2 <= und2 + 8'd1;##"
mutant mix "W7 never loaded"                               "s#if (stream) wrv <= qb\[19:0\];#if (stream) wrv <= 20'd0;#"
mutant mix "a stream voice loads W15, not W7"            "s#default: ld_word = stream ? 4'd7 : 4'd15;#default: ld_word = 4'd15;#"
mutant mix "an own-guard voice publishes the lane's rd"  "s#if (stream \& ~own) begin if (lane)#if (stream) begin if (lane)#"
# rev 0.41: the handles, a play in one write (scene 6)
MARGS="+dir=mix_s6 +frames=1400"
mutant mix "a fed play may take voice 3"                 "s#(t_fed ? 16'hFFF0 : 16'hFFF8)#16'hFFF8#"
mutant mix "a play takes a voice already keyed on"       "s#wire \[15:0\] t_busy = active | pend_on;#wire [15:0] t_busy = active;#"
mutant mix "the highest free voice, not the lowest"      "s#for (pj = 15; pj >= 0; pj = pj - 1)#for (pj = 0; pj <= 15; pj = pj + 1)#"
mutant mix "a play with no voice free is not counted"    "s#if (dropped != 8'hFF) dropped <= dropped + 8'd1;   // none free##"
mutant mix "the volume override ignored"                 "s#wire \[8:0\] t_vol = u_vol ? u_volv : h2\[28:20\];#wire [8:0] t_vol = h2[28:20];#"
mutant mix "the pan override ignored"                    "s#= u_pan ? u_panv : h3\[27:20\];#= h3[27:20];#"
mutant mix "the overrides stay armed after a play"       "s#volo_on <= 1'b0; pano_on <= 1'b0;##"
mutant mix "panning left leaves the right side alone"    "s#g_r <= t_pan\[7\] ? t_far\[15:7\] : t_vol;#g_r <= t_vol;#"
mutant mix "the far side scaled by pan, not 128 - pan"   "s#(7'd0 - t_pan\[6:0\])#t_pan[6:0]#"
mutant mix "every voice's ring at the first one's place" "s#(7'h2D + {3'd0, tv} - 7'd4)#7'h2D#"
mutant mix "a 16-bit ring sized in bytes"                "s#(h0\[24\] ? 32'd2048 : 32'd4096)#32'd4096#"
mutant mix "the record's word pointer doesn't step"      "s#4'hD: begin tw <= tw + 3'd1; if (tw == 3'd7) th <= th + 8'd1; end#4'hD: ;#"
mutant mix "a resident play is made a stream"            "s#: {2'd0, h0\[29\], 4'd0, h0\[24\], 5'd0, h0\[18:0\]};#: {1'b0, 1'b1, h0[29], 1'b0, 1'b1, 2'd0, h0[24], 5'd0, h0[18:0]};#"
# rev 0.42: the feeder in the core (scene 6: feed passes, a stop, an off)
mutant mix "a stopped voice is still fed"                "s#else if (fstop\[fv\] | ~t_busy\[fv\]) begin#else if (~t_busy[fv]) begin#"
mutant mix "a voice no longer playing is still fed"      "s#else if (fstop\[fv\] | ~t_busy\[fv\]) begin#else if (fstop[fv]) begin#"
mutant mix "a voice counts as past its head at once"     "s#wire \[19:0\] e_rs   = (e_ph | (e_nf >= {1'b0, e_head})) ? e_nf : {1'b0, e_head};#wire [19:0] e_rs = e_nf;#"
mutant mix "the cap ignored"                             "s#wire \[12:0\] e_m    = (e_roomr < e_cap) ? e_roomr : e_cap;#wire [12:0] e_m = e_roomr;#"
mutant mix "the last piece not rounded up"               "s#((e_left\[12:0\] + 13'd1) \& 13'h1FFE)#e_left[12:0]#"
mutant mix "the ring's end not split"                    "s#e_two <= (e_n > e_toend);#e_two <= 1'b0;#"
mutant mix "the second piece from the first's source"    "s#j_src_r <= e_src + {11'd0, e_p1};#j_src_r <= e_src;#"
mutant mix "W7 never published"                          "s#fd_we = (fst == F_W7);#fd_we = 1'b0;#"
mutant mix "a 16-bit sound's frames counted in bytes"    "s#e_wr   <= e_wr + (e_fsh ? {8'd0, e_n\[12:1\]} : {7'd0, e_n});#e_wr <= e_wr + {7'd0, e_n};#"
mutant mix "feeding stays on once the sound is all in"   "s#if (e_left <= {11'd0, e_n}) begin e_on <= 1'b0; fon\[fv\] <= 1'b0; end##"
mutant mix "a play doesn't set up its feed state"        "s#f_we = t_fed \& ~we_a \& (tk < 4'd4);#f_we = 1'b0;#"
mutant mix "a play clears W8, not W9"                    "s#tg_va = {tv, (tk == 4'd8) ? 4'd9 : tk};#tg_va = {tv, (tk == 4'd8) ? 4'd8 : tk};#"
mutant mix "the feed pass stops before voice 15"         "s#if (fv == 4'd15) begin fed_last#if (fv == 4'd14) begin fed_last#"
# Not here: the active mask read back without the pending key-ons, and a
# 65816 voice-word write colliding with the machine's: the scenes never read
# the mask, and writes are never closer than the machine's 20 clocks (nor
# are a real 65816's). Nor W2 of a resident play (never looped: unread).
# Nor W7 = 0 instead of the head length: equivalent, as a reader past the
# head is at or past either, so the guard refuses until the feeder writes.
# Not here: storing W15 back for a stream voice (we_b = ~stream). Equivalent:
# a stream voice never reads W15 (it loads W7 in that step).
# Nor the ring position moving on past the sound's end: equivalent, as the
# voice never reads the ring again once it is there.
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
mutant ae_if "status TAKEN is not busy"                  "s#{4'd0, res_rdy, oam_rdy, taken, busy}#{4'd0, res_rdy, oam_rdy, ~busy, busy}#"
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

rm -rf "$T"
[ "$bad" -eq 0 ] && echo "TB PASS: directed tests + negative controls" || { echo "TB FAIL"; exit 1; }
