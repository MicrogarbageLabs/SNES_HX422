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

file_for() {
  case $1 in
    mcu) echo "mcu_cmd.v" ;;
    *)   echo "hx_$1.v" ;;
  esac
}

srcs_for() {
  case $1 in
    eng_psram) echo "../hx_engine.v ../hx_eng_psram.v" ;;
    sram2)     echo "../hx_sram2.v sram_model.v" ;;
    mix)       echo "../hx_mix.v ../hx_sram2.v sram_model.v" ;;
    mcu)       echo "../mcu_cmd.v ../clk_test.v" ;;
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

for m in sys engine eng_psram sram2 mix dac mcu; do
  iverilog -g2012 -Wall -o "hx_${m}_sim" "hx_${m}_tb.v" $(srcs_for $m)
  vvp -n "hx_${m}_sim" | grep -E "^(PASS|FAIL)"
  vvp -n "hx_${m}_sim" | grep -q "^PASS" || { echo "TB FAIL: hx_$m"; exit 1; }
done
vvp -n hx_mix_sim +dir=mix_s1 +frames=200 | grep -E "^(PASS|FAIL)"
vvp -n hx_mix_sim +dir=mix_s1 +frames=200 | grep -q "^PASS" || { echo "TB FAIL: hx_mix scene 1"; exit 1; }
vvp -n hx_mix_sim +dir=mix_s3 +frames=420 | grep -E "^(PASS|FAIL)"
vvp -n hx_mix_sim +dir=mix_s3 +frames=420 | grep -q "^PASS" || { echo "TB FAIL: hx_mix scene 3"; exit 1; }

# mktemp -d gives an MSYS path the native tools cannot open, so keep the
# mutants in the working directory instead.
T=./mutants
rm -rf "$T"; mkdir -p "$T"
bad=0
MARGS=""
mutant() {
  mod=$1; what=$2; edit=$3; mf=$(file_for "$mod")
  sed "$edit" "../$mf" > "$T/$mf"
  if cmp -s "../$mf" "$T/$mf"; then
    echo "MUTANT DID NOT APPLY: $what"; bad=1; return
  fi
  others=$(srcs_for "$mod" | tr ' ' '\n' | grep -v "/$mf" | tr '\n' ' ')
  if ! iverilog -g2012 -o "$T/sim" "hx_${mod}_tb.v" "$T/$mf" $others 2>"$T/log"; then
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
mutant engine "engine steps one byte, not two"  "s#cur_src <= cur_src + 24.d2;#cur_src <= cur_src + 24'd1;#"
mutant engine "engine stops one word early"     "s#if (rem <= 17.d2)#if (rem <= 17'd4)#"
mutant engine "scratch offset ignores the half" "s#{~addr_low\[10\], addr_low\[9:0\]}#{addr_low\[10\], addr_low\[9:0\]}#"
mutant engine "fill writes only the low byte"   "s#word    <= {r_fill, r_fill};#word    <= {8'd0, r_fill};#"
mutant engine "staging decode ignores the bank" "s#(addr_q\[21:16\] == 6.h30) & ##"
mutant eng_psram "write strobe covers the whole access (the T5 cart bug)" "s#(delay != CYCLE_LEN) & (delay != 4.d0)#1'b1#"
mutant eng_psram "write lanes not swapped" "s#assign rom_data_out = {wdata\[7:0\], wdata\[15:8\]};#assign rom_data_out = wdata;#"
mutant eng_psram "read lanes not swapped"  "s#{rom_data_in\[7:0\], rom_data_in\[15:8\]}#rom_data_in#"
# T6: the arbiter
mutant eng_psram "starts without waiting for a free slot"  "s#req & slot & ~blocked#req \& ~blocked#"
mutant eng_psram "ignores the SD DMA seizing the bus"      "s#E_RUN:  if (blocked)#E_RUN:  if (1'b0)#"
mutant eng_psram "acks an access the SD DMA interrupted"   "s#aborts_o <= ~aborts_o;#ack <= 1'b1;#"
# G0: the second bus
mutant sram2 "hash ignores A15-A8, so a stuck A9 aliases unseen"  's#a19\[7:0\] ^ a19\[15:8\] ^#a19[7:0] ^#'
mutant sram2 "WE falls with the address (no setup)"               "s#we_n_r <= 1'b1;                       // clock 0#we_n_r <= 1'b0;                       // clock 0#"
mutant sram2 "WE held through the last clock (no hold)"           "s#(c < r_len - 4'd2)#(c < r_len - 4'd1)#"
mutant sram2 "every access one clock short"                       "s#wire       last = (c == r_len - 4'd1);#wire       last = (c == r_len - 4'd2);#"
mutant sram2 "later mismatches overwrite the first"              "s#if (!f_fail) begin#if (1'b1) begin#"
mutant sram2 "verify-only still writes"                           "s#st   <= r_mode\[3\] ? S_READ : S_WRITE;#st   <= S_WRITE;#"
mutant sram2 "LFSR not restarted for the read pass"               "/st   <= S_READ;/{n;s#lfsr <= seed_ok;#lfsr <= lfsr;#}"
mutant sram2 "window ignores the page register"                   "s#{r_page, addr_q\[12:0\]}#{6'd0, addr_q[12:0]}#"
mutant sram2 "window decode ignores the bank"                     "s#(addr_q\[21:16\] == 6'h3F) \& ##"
mutant sram2 "SD FIFO stores the window address"                  "s#push_word = sd_byte ? {sd_addr, sd_data}#push_word = sd_byte ? {r_page, addr_q[12:0], sd_data}#"
mutant sram2 "an SD grant reads instead of writing"               "s#x_we   <= 1'b1;#x_we   <= 1'b0;#"
mutant sram2 "SD byte caught as the strobe falls, before its low nibble" "s#sd_active \& sd_we_n \& ~sd_we_q#sd_active \& ~sd_we_n \& sd_we_q#"
mutant sram2 "a window write is never queued"                     "s#wire       sw_push = sw_pend \& ~(sd_byte | mw_we);#wire       sw_push = 1'b0;#"
mutant sram2 "mixer ack carries a stale byte"                    "s#mx_ack <= 1'b1; mx_rdata <= ram_din;#mx_ack <= 1'b1;#"

# G2: the serial mixer, co-simulated against ref/mix_ref.c (scene 2)
mutant mix "mirror weights not zeroed at t = 0"        "s#tz <= (frac\[15:8\] == 8'd0);#tz <= 1'b0;#"
mutant mix "a loop goes back to 0, not the loop start"  "s#nf <= {1'b0, lstart};#nf <= 20'd0;#"
mutant mix "8-bit sample lands in the low byte"         "s#p3 <= {mx_rdata, 8'd0};#p3 <= {8'd0, mx_rdata};#"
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
mutant mix "the ring offset ignores the mask"            "s#(nf\[18:0\] \& rmask\[18:0\])#nf[18:0]#"
mutant mix "the past-head bit is never set"              "s#if (ph | past_end) ph <= 1'b1;#ph <= 1'b0;#"
mutant mix "a stream ends like a one-shot"               "s#wire        ended = ~stream \& ~loop \&#wire        ended = ~loop \&#"
mutant mix "the guard reads lane 0 for every voice"      "s#(lane ? wr1 : wr0) - nf;#wr0 - nf;#"
mutant mix "an SPI publish always lands on lane 0"       "s#if (mcu_wr_lane) wr1 <= mcu_wr_val; else wr0 <= mcu_wr_val;#wr0 <= mcu_wr_val;#"
mutant mix "the read index is published to lane 0 only"  "s#if (lane) rd1 <= nf; else rd0 <= nf;#rd0 <= nf;#"
mutant mix "lane 0 underruns are not counted"            "s#if (und0 != 8'hFF) und0 <= und0 + 8'd1;##"
MARGS=""

# G3: the ARM's side of the lanes, the SPI commands in mcu_cmd.v
mutant mcu "a publish ignores which lane it named"       "s#str_wr_lane <= cmd_data\[0\];#str_wr_lane <= 1'b0;#"
mutant mcu "the read-back tears: middle byte read live"  "s#MCU_DATA_IN_BUF <= STR_RD_BUF\[15:8\];#MCU_DATA_IN_BUF <= str_rd0[15:8];#"

# G3: SPI $CC bursts -- the ARM's buffered stream writes
mutant mcu   "a burst writes every byte to the same address"   "s#MW_NEXT <= MW_NEXT + 19'd1;##"
mutant sram2 "an MCU burst byte is never queued"               "s#wire       sd_push = sd_byte | mw_we | sw_push;#wire       sd_push = sd_byte | sw_push;#"

rm -rf "$T"
[ "$bad" -eq 0 ] && echo "TB PASS: directed tests + negative controls" || { echo "TB FAIL"; exit 1; }
