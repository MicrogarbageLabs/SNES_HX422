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

srcs_for() {
  case $1 in
    eng_psram)  echo "../hx_engine.v ../hx_eng_psram.v" ;;
    stream_cmd) echo "../hx_stream_cmd.v ../hx_stream_buf.v" ;;
    audio)     echo "../hx_audio.v ../hx_stream_buf.v ../hx_psram_arb.v ../hx_eng_psram.v ../../cores/mixer/hx_mixer_bram.v ../../cores/mixer/hx_produce.v ../../cores/mixer/hx_cubic.v ../../cores/mixer/hx_lerp.v ../../cores/mixer/hx_scale.v ../../cores/mixer/hx_finalize.v" ;;
    *)         echo "../hx_$1.v" ;;
  esac
}

#  --mutants-only skips the directed benches. They are six minutes and they
#  do not change between slices, so re-running them once per slice is the
#  bulk of what a sliced sweep wastes. Use it only straight after a run that
#  DID execute them: a slice on its own proves nothing about the RTL.
FILTER=""; SLICE=""; SKIP_DIRECTED=0
while [ $# -gt 0 ]; do
  case "$1" in
    --slice)        SLICE=$2; shift 2 ;;
    --mutants-only) SKIP_DIRECTED=1; shift ;;
    *)              FILTER=$1; shift ;;
  esac
done
if [ "$SKIP_DIRECTED" -eq 0 ]; then
  for m in sys engine eng_psram; do
    iverilog -g2012 -Wall -o "hx_${m}_sim" "hx_${m}_tb.v" $(srcs_for $m)
    vvp -n "hx_${m}_sim" | grep -E "^(PASS|FAIL)"
    vvp -n "hx_${m}_sim" | grep -q "^PASS" || { echo "TB FAIL: hx_$m"; exit 1; }
  done

  # the stream lanes (T9 step 2). Seconds, so they go before the slow ones:
  # a break here is cheaper to find than after a minute of audio bench.
  for m in stream_buf stream_cmd; do
    iverilog -g2012 -Wall -o "hx_${m}_sim" "hx_${m}_tb.v" $(srcs_for $m)
    vvp -n "hx_${m}_sim" > "hx_${m}.out"
    grep -E "^STREAM (BUF|CMD) TB" "hx_${m}.out"
    grep -q " TB PASS" "hx_${m}.out" || { echo "TB FAIL: hx_$m"; sed -n 1,20p "hx_${m}.out"; exit 1; }
  done

  # the DAC stage: quiet until audio is enabled, then a fade rather than a step
  iverilog -g2012 -o hx_dac_sim hx_dac_tb.v ../hx_dac.v
  vvp -n hx_dac_sim > hx_dac.out
  grep -E "^DAC TB" hx_dac.out
  grep -q "^DAC TB PASS" hx_dac.out || { echo "TB FAIL: hx_dac"; sed -n 1,10p hx_dac.out; exit 1; }

  # the audio bench reports its own line and takes a minute
  iverilog -g2012 -o hx_audio_sim hx_audio_tb.v $(srcs_for audio)
  vvp -n hx_audio_sim > hx_audio.out
  grep -E "^AUDIO TB" hx_audio.out
  grep -q "^AUDIO TB PASS" hx_audio.out || { echo "TB FAIL: hx_audio"; sed -n 1,20p hx_audio.out; exit 1; }
else
  echo "(directed benches skipped: --mutants-only)"
fi

# mktemp -d gives an MSYS path the native tools cannot open, so keep the
# mutants in the working directory instead.
T=./mutants

#  The whole sweep outgrew a fifteen-minute run: the directed benches are
#  minutes on their own and every mutant that is CAUGHT still costs a build.
#  So the mutants can be run in slices. With no argument everything runs, as
#  before; with one, only the controls whose description contains it.
#
#      ./run-tb.sh              every control
#      ./run-tb.sh ring         just the ones with "ring" in the name
#      ./run-tb.sh --slice 1/3  the first of three equal slices
#
#  A slice still runs the directed benches first, so a slice that passes is
#  a real statement about the RTL and not only about its own mutants.
MUTN=0
want_mutant() {
  MUTN=$((MUTN + 1))
  if [ -n "$FILTER" ]; then
    case "$1" in *"$FILTER"*) return 0 ;; *) return 1 ;; esac
  fi
  if [ -n "$SLICE" ]; then
    n=${SLICE%%/*}; d=${SLICE##*/}
    [ $(( (MUTN - 1) % d + 1 )) -eq "$n" ] && return 0 || return 1
  fi
  return 0
}

#  Identical-file test. NOT cmp: that ships in diffutils, which is not
#  installed in this MSYS2, so `cmp -s` returned "command not found" --
#  non-zero, i.e. "the files differ" -- and every mutant was reported as
#  having applied whether it had or not. Silently disabling the one check
#  that catches a mutant which never applied, which is the failure this
#  whole three-way check exists to prevent. md5sum is present; reading from
#  stdin keeps the filename out of the digest.
same_file() { [ "$(md5sum < "$1")" = "$(md5sum < "$2")" ]; }

rm -rf "$T"; mkdir -p "$T"
bad=0
mutant() {
  mod=$1; what=$2; edit=$3
  want_mutant "$what" || return 0
  sed "$edit" "../hx_$mod.v" > "$T/hx_$mod.v"
  if same_file "../hx_$mod.v" "$T/hx_$mod.v"; then
    echo "MUTANT DID NOT APPLY: $what"; bad=1; return
  fi
  others=$(srcs_for "$mod" | tr ' ' '\n' | grep -v "hx_$mod.v" | tr '\n' ' ')
  if ! iverilog -g2012 -o "$T/sim" "hx_${mod}_tb.v" "$T/hx_$mod.v" $others 2>"$T/log"; then
    echo "MUTANT DID NOT BUILD: $what"; sed -n 1,3p "$T/log"; bad=1; return
  fi
  if vvp -n "$T/sim" +failfast | grep -qE "^PASS|^AUDIO TB PASS"; then
    echo "NEGATIVE CONTROL MISSED: $what"; bad=1
  else
    echo "negative control caught: $what"
  fi
}

mutant_dac() {
  what=$1; edit=$2
  sed "$edit" ../hx_dac.v > "$T/hx_dac.v"
  if same_file ../hx_dac.v "$T/hx_dac.v"; then
    echo "MUTANT DID NOT APPLY: $what"; bad=1; return
  fi
  if ! iverilog -g2012 -o "$T/sim" hx_dac_tb.v "$T/hx_dac.v" 2>"$T/log"; then
    echo "MUTANT DID NOT BUILD: $what"; sed -n 1,3p "$T/log"; bad=1; return
  fi
  if vvp -n "$T/sim" +failfast | grep -q "^DAC TB PASS"; then
    echo "NEGATIVE CONTROL MISSED: $what"; bad=1
  else
    echo "negative control caught: $what"
  fi
}

# The audio bench spans several files, so its mutants name the file to edit.
# Same three checks: the edit must change it, it must build, it must fail.
AUD_SRC="../hx_audio.v ../hx_stream_buf.v ../hx_psram_arb.v ../hx_eng_psram.v ../../cores/mixer/hx_mixer_bram.v ../../cores/mixer/hx_produce.v ../../cores/mixer/hx_cubic.v ../../cores/mixer/hx_lerp.v ../../cores/mixer/hx_scale.v ../../cores/mixer/hx_finalize.v"
mutant_audio() {
  file=$1; what=$2; edit=$3
  want_mutant "$what" || return 0
  base=$(basename "$file")
  sed "$edit" "$file" > "$T/$base"
  if same_file "$file" "$T/$base"; then
    echo "MUTANT DID NOT APPLY: $what"; bad=1; return
  fi
  others=$(echo $AUD_SRC | tr ' ' '
' | grep -v "/$base\$" | tr '
' ' ')
  if ! iverilog -g2012 -o "$T/sim" hx_audio_tb.v "$T/$base" $others 2>"$T/log"; then
    echo "MUTANT DID NOT BUILD: $what"; sed -n 1,3p "$T/log"; bad=1; return
  fi
  if vvp -n "$T/sim" +failfast | grep -q "^AUDIO TB PASS"; then
    echo "NEGATIVE CONTROL MISSED: $what"; bad=1
  else
    echo "negative control caught: $what"
  fi
}

mutant sys "RESET vector served"        's/& ~vec_rst;/;/'
mutant sys "prescaler off by one"       "s/presc == 7'd95/presc == 7'd94/"
mutant sys "tick bytes read live"       's/dout = snap\[/dout = ticks[/'
mutant sys "reset does not disarm"      "s/      armed <= 1'b0;\$/      armed <= armed;/"
mutant sys "a held reset condition swallows register writes (the T8 cart bug)" "s/    if (reset_ev) begin\$/    if (reset_cond) begin/"
mutant sys "the yield bit never sets (audio would never refill)" "s/      yield <= din\[0\];/      yield <= 1'b0;/"
mutant sys "a reset leaves the yield set"  "s/      yield <= 1'b0;                     \/\/ a reset revokes/      yield <= yield;   \/\/ a reset revokes/"
mutant sys "flag lost if the clock died first (the rev 0.3 cart bug)" "s/if (armed) armed_at_reset <= 1'b1;/armed_at_reset <= armed;/"
mutant engine "the job walker never starts the engine"        "s/              q_start <= 1'b1;/              q_start <= 1'b0;/"
mutant engine "the job walker does not wait for the engine"   "s/      Q_WAIT: if (~q_start & (st == ST_IDLE)) begin/      Q_WAIT: if (1'b1) begin/"
mutant engine "the job walker stops after one entry"          "s/                qst     <= ((q_index + 8'd1) >= q_count) ? Q_DONE : Q_ENT;/                qst     <= Q_DONE;/"
mutant engine "the queue status bits are in the wrong order"  "s/        4'hB: dout = {5'd0, q_done, (qst != Q_IDLE), busy};/        4'hB: dout = {4'd0, q_done, (qst != Q_IDLE), 1'b0, busy};/"
mutant engine "engine steps one byte, not two"  "s#cur_src <= cur_src + 24.d2;#cur_src <= cur_src + 24'd1;#"
mutant engine "engine stops one word early"     "s#if (rem <= 17.d2)#if (rem <= 17'd4)#"
mutant engine "scratch offset ignores the half" "s#{~addr_low\[10\], addr_low\[9:0\]}#{addr_low\[10\], addr_low\[9:0\]}#"
mutant engine "fill writes only the low byte"   "s#word    <= {r_fill, r_fill};#word    <= {8'd0, r_fill};#"
mutant engine "staging ignores which bank the address is in" "s#{addr_q\[16\], addr_low\[12:0\]}#{1'b0, addr_low[12:0]}#"
mutant eng_psram "write strobe covers the whole access (the T5 cart bug)" "s#(delay != CYCLE_LEN) & (delay != 4.d0)#1'b1#"
mutant eng_psram "write lanes not swapped" "s#assign rom_data_out = {wdata\[7:0\], wdata\[15:8\]};#assign rom_data_out = wdata;#"
mutant eng_psram "read lanes not swapped"  "s#{rom_data_in\[7:0\], rom_data_in\[15:8\]}#rom_data_in#"
# T6: the arbiter
mutant eng_psram "starts without waiting for a free slot"  "s#req & slot & ~blocked#req \& ~blocked#"
mutant eng_psram "ignores the SD DMA seizing the bus"      "s#E_RUN:  if (blocked)#E_RUN:  if (1'b0)#"
mutant eng_psram "acks an access the SD DMA interrupted"   "s#aborts_o <= ~aborts_o;#ack <= 1'b1;#"

# ---- T8: the mixer, its queues and the filler ----
mutant_audio ../hx_audio.v "channel 0's queue sized like the others"   "s/qmask = (ch < 2) ? 14'd1023 : 14'd511;/qmask = 14'd511;/"
mutant_audio ../hx_audio.v "a sample not yet fetched counts as present"   "s/if (rd_idx_s1 < fp_dout)/if (rd_idx_s1 <= fp_dout)/"
mutant_audio ../hx_audio.v "the fill position is not published per sample"   "s/fp_ram\[fch\] <= f_pos + 24'd1;/fp_ram[fch] <= f_pos;/"
mutant_audio ../hx_audio.v "no catch-up after the mixer outruns the filler"   "s/if (f_started\[fch\] \&\& f_drain > f_pos) begin/if (1'b0) begin/"
mutant_audio ../hx_audio.v "a voice starts before its queue has samples"   "s/f_lead\[si\] >= 3'd4/f_lead[si] >= 3'd0/"
mutant_audio ../hx_audio.v "the filler fetches one sample per visit"   "s/f_burst    <= 6'd32;/f_burst    <= 6'd1;/"
mutant_audio ../hx_audio.v "unity volume is not unity"   "s/q15 = (v == 8'hFF) ? 32'd32767/q15 = (v == 8'hFF) ? 32'd16384/"
mutant_audio ../hx_audio.v "the queue is read at the wrong channel's base"   "s/q_dout    <= q_ram\[qbase(mx_rd_ch)/q_dout    <= q_ram[qbase(4'd0)/"
mutant_audio ../hx_audio.v "catch-up runs before the mixer is inside the span"   "s/        if (f_started\[fch\] \&\& f_drain > f_pos) begin/        if (!pend_start[fch] \&\& f_drain > f_pos) begin/"
mutant_audio ../hx_audio.v "a skipped-past span is never marked finished"   "s/                        \& (f_off >= f_len_q)) begin/                        \& (1'b0)) begin/"
mutant_audio ../hx_audio.v "release does not wait for the mixer to enter the span"   "s/        if (f_play\[fch\] \& f_started\[fch\] \& f_done\[fch\]/        if (f_play[fch] \& f_done[fch]/"
mutant_audio ../hx_audio.v "a finished voice is never released"   "s/\& (f_drain >= f_end + 24'd4)) begin/\& (1'b0)) begin/"
mutant_audio ../hx_audio.v "a voice is released before its last samples play"   "s/(f_drain >= f_end + 24'd4)/(f_drain >= f_end)/"
mutant_audio ../hx_audio.v "a console reset never reaches the audio block"   "s/aud_rst  = snes_dead | (soft_rst != 0);/aud_rst  = (soft_rst != 0);/"
mutant_audio ../hx_psram_arb.v "a withdrawn request wedges the port for ever"   "s/    if (held \& ~p_ack \& ~p_active \& ~(owner ? r1_req : r0_req)) begin/    if (1'b0) begin/"
mutant_audio ../hx_psram_arb.v "the arbiter always prefers the same client"   "s/prefer <= ~owner;/prefer <= 1'b0;/"
#  Anchored on the ternary arm alone, not on the whole assignment: this
#  pattern went stale when the f_bram branch split f_src_left over two lines,
#  and matching the distinctive arm survives the next branch being added.
mutant_audio ../hx_audio.v "the filler reads past the underrun guard"   "s/: f_ring ? (~f_guarded | f_gahead)/: f_ring ? (1'b1)/"
mutant_audio ../hx_audio.v "the guard is a comparison, not a distance"   "s/wire        f_gahead = (f_gdist != 24'd0) \& ~f_gdist\[23\];/wire        f_gahead = (f_guard > f_off);/"
mutant_audio ../hx_audio.v "the read position ignores the segment base"   "s/r_rdpos     <= f_pos - f_del;/r_rdpos     <= f_pos;/"
mutant_audio ../hx_audio.v "a resident loop plays once and stops"   "s/                 if (f_loop) begin/                 if (1'b0) begin/"
mutant_audio ../hx_audio.v "a chain stops at its first segment"   "s/end else if (f_more) begin/end else if (1'b0) begin/"
mutant_audio ../hx_audio.v "the seam does not move the segment base"   "s/                   fd_ram\[fch\] <= f_pos + 24'd1;/                   fd_ram[fch] <= fd_ram[fch];/"
mutant_audio ../hx_audio.v "a ring reads straight through instead of wrapping"   "s/wire \[23:0\] f_rdoff = f_ring ? (f_off \& f_ringmask) : f_off;/wire [23:0] f_rdoff = f_off;/"
mutant_audio ../hx_audio.v "the end point is the fill position, not the segment end"   "s/        f_endcand  <= f_pos - f_off + f_len_q;/        f_endcand  <= f_pos;/"
mutant_audio ../hx_audio.v "every segment reads as segment zero"   "s/fs_q       <= fs_ram\[{fch, f_seg}\];/fs_q       <= fs_ram[{fch, 2'd0}];/"
#  ---- the stream lanes in the filler (T9 step 3) ----
#  One per change, and each one targets a DIFFERENT mistake rather than
#  three ways of spelling the same one.

#  The source select itself. Without it a streamed voice reads PSRAM at
#  whatever its src happens to be -- which for a lane is 0, 1, 2 or 3, so
#  it would read the very start of PSRAM and sound like something.
mutant_audio ../hx_audio.v "a lane segment is read from PSRAM instead"   "s/wire \[15:0\] fetch_data = f_bram ? str_data   : psram_rdata;/wire [15:0] fetch_data = psram_rdata;/"

#  The source is chosen PER SEGMENT, which is what makes the head-to-lane
#  seam free. Per CHANNEL instead would read the head out of the lane.
mutant_audio ../hx_audio.v "the lane is read at the wrong offset"   "s/assign str_off  = f_rdoff\[9:0\];/assign str_off  = f_off[9:0];/"

#  The lane number comes from the segment's src. Hard-wiring it to lane 0
#  passes anything that only ever uses lane 0, which is why section 3h
#  puts its body in lane 3.
mutant_audio ../hx_audio.v "every lane segment reads lane zero"   "s/assign str_lane = f_lane_q;/assign str_lane = 1'b0;/"

#  And the same selector on the LIMIT side, which is a different failure: the
#  data would come from the right lane while the write-pointer bound came from
#  the other one, so a lane would read as empty whenever its neighbour was
#  behind it. That was a live hypothesis for the cart deadlock and nothing
#  covered it.
mutant_audio ../hx_audio.v "a lane's write limit comes from the other lane"   "s/wire \[23:0\] f_wrpos = f_lane_q ? str_wrpos1 : str_wrpos0;/wire [23:0] f_wrpos = f_lane_q ? str_wrpos0 : str_wrpos1;/"

#  The write-pointer limit, replacing the guard. Without it the filler runs
#  past what the ARM has written -- the fault the old unarmed guard had,
#  where no limit read as no limit rather than as empty.
mutant_audio ../hx_audio.v "a lane has no write-pointer limit"   "s/  wire        f_src_left = f_bram ? f_wahead/  wire        f_src_left = f_bram ? 1'b1/"

#  NOT A CONTROL, deliberately. The lane limit must be a DISTANCE and not a
#  comparison -- both counters wrap at 24 bits, so a plain < reads backwards
#  the moment the writer wraps and the reader has not. It is the same
#  mistake the guard documents one register along, and the same one I made
#  in YDUTY on the ROM side.
#
#  But it is not reachable from here. The guard's equivalent wrap test works
#  because the guard is software-set ($3C5A-5C) and can simply be written
#  near 2^23. A lane's write pointer is hardware: getting f_off there means
#  8.4 million fetches. Shipping it anyway would add a seventh control that
#  passes without testing anything, and this suite has already been caught
#  by two of those.
#
#  Left here as the reason the code is written the way it is. If a way to
#  preset the pointer ever exists, this is the mutation to use:
#    s/f_wahead = (f_wdist != 24'd0) & ~f_wdist[23];/f_wahead = (f_wrpos > f_off);/

#  A BRAM fetch must not raise a PSRAM request: the arbiter would serve it,
#  the 65816 would be held up for it, and the whole point of the rework is
#  that a streamed voice costs PSRAM nothing.
mutant_audio ../hx_audio.v "a lane fetch still asks PSRAM"   "s/assign psram_req   = (fst == F_REQ) \& yield \& ~f_bram;/assign psram_req   = (fst == F_REQ) \& yield;/"

mutant_audio ../hx_audio.v "the voice cap never refuses anything"   "s/(play_count >= r_maxvoices)/(1'b0)/"
mutant_audio ../hx_audio.v "a retrigger at the cap is refused as a new voice"   "s/trig_on \& ~f_play\[trig_ch\] \&/trig_on \&/"
mutant_audio ../hx_audio.v "refused starts are not counted"   "s/      drops <= drops + 16'd1;/      drops <= drops;/"
mutant_audio ../hx_audio.v "an out-of-range cap is taken literally"   "s/(din == 8'd0 || din > 8'd16) ? 5'd16 : din\[4:0\]/din[4:0]/"
mutant_audio ../hx_audio.v "the cap survives a soft reset"   "s/    if (aud_rst) r_maxvoices <= 5'd16;//"
mutant_audio ../../cores/mixer/hx_mixer_bram.v "a primed channel never clears its request"   "s/if (prime_now) f_prime\[cur\] <= 1'b0;/if (1'b0) f_prime[cur] <= 1'b0;/"
mutant_audio ../../cores/mixer/hx_mixer_bram.v "the prime flag is taken from the wrong bit"   "s/f_prime\[cfg_ch\]  <= cfg_data\[4\];/f_prime[cfg_ch]  <= cfg_data[3];/"

mutant_dac "the DAC drives its pins before audio is enabled"   "s/  assign mclk_out = audio_live ? ~mclk_sreg\[2\] : 1'b0;/  assign mclk_out = ~mclk_sreg[2];/"
mutant_dac "full gain arrives as a step instead of a fade"   "s/  reg  \[7:0\] fade = 8'd0;/  reg  [7:0] fade = 8'hFF;/"

rm -rf "$T"
if [ -n "$FILTER$SLICE" ]; then
  [ "$bad" -eq 0 ] && echo "TB PASS (subset: ${FILTER:-slice $SLICE})" || { echo "TB FAIL"; exit 1; }
else
  [ "$bad" -eq 0 ] && echo "TB PASS: directed tests + negative controls" || { echo "TB FAIL"; exit 1; }
fi
