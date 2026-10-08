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
    eng_psram) echo "../hx_engine.v ../hx_eng_psram.v" ;;
    *)         echo "../hx_$1.v" ;;
  esac
}

for m in sys engine eng_psram sram2; do
  iverilog -g2012 -Wall -o "hx_${m}_sim" "hx_${m}_tb.v" $(srcs_for $m)
  vvp -n "hx_${m}_sim" | grep -E "^(PASS|FAIL)"
  vvp -n "hx_${m}_sim" | grep -q "^PASS" || { echo "TB FAIL: hx_$m"; exit 1; }
done

# mktemp -d gives an MSYS path the native tools cannot open, so keep the
# mutants in the working directory instead.
T=./mutants
rm -rf "$T"; mkdir -p "$T"
bad=0
mutant() {
  mod=$1; what=$2; edit=$3
  sed "$edit" "../hx_$mod.v" > "$T/hx_$mod.v"
  if cmp -s "../hx_$mod.v" "$T/hx_$mod.v"; then
    echo "MUTANT DID NOT APPLY: $what"; bad=1; return
  fi
  others=$(srcs_for "$mod" | tr ' ' '\n' | grep -v "hx_$mod.v" | tr '\n' ' ')
  if ! iverilog -g2012 -o "$T/sim" "hx_${mod}_tb.v" "$T/hx_$mod.v" $others 2>"$T/log"; then
    echo "MUTANT DID NOT BUILD: $what"; sed -n 1,3p "$T/log"; bad=1; return
  fi
  if vvp -n "$T/sim" | grep -q "^PASS"; then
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
mutant sram2 "WE falls with the address (no setup)"               "s#(c != 4'd0) \& ~last#~last#"
mutant sram2 "WE held through the last clock (no hold)"           "s#(c != 4'd0) \& ~last#(c != 4'd0)#"
mutant sram2 "every access one clock short"                       "s#wire last = (c == r_len - 4'd1);#wire last = (c == r_len - 4'd2);#"
mutant sram2 "later mismatches overwrite the first"              "s#if (!f_fail) begin#if (1'b1) begin#"
mutant sram2 "verify-only still writes"                           "s#st   <= r_mode\[3\] ? S_READ : S_WRITE;#st   <= S_WRITE;#"
mutant sram2 "LFSR not restarted for the read pass"               "/st   <= S_READ;/{n;s#lfsr <= seed_ok;#lfsr <= lfsr;#}"
mutant sram2 "window ignores the page register"                   "s#{r_page, addr_q\[12:0\]}#{6'd0, addr_q[12:0]}#"
mutant sram2 "window decode ignores the bank"                     "s#(addr_q\[21:16\] == 6'h3F) \& ##"
mutant sram2 "SD DMA writes at the window's address"             "s#sd_active ? sd_addr :#sd_active ? {r_page, addr_q[12:0]} :#"
mutant sram2 "SD DMA has no say over WE"                          "s#assign ram_we_n  = sd_active ? sd_we_n#assign ram_we_n  = 1'b0 ? sd_we_n#"
mutant sram2 "SD byte counter counts every clock of the strobe"   "s#sd_active \& ~sd_we_n \& sd_we_q#sd_active \& ~sd_we_n#"
mutant sram2 "the window takes the pins mid-run"                  "s#: run ?#: (run \\& ~win_hit) ?#g"

rm -rf "$T"
[ "$bad" -eq 0 ] && echo "TB PASS: directed tests + negative controls" || { echo "TB FAIL"; exit 1; }
