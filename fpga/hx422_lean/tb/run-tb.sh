#!/bin/sh
# run-tb.sh -- the lean core's directed tests, plus negative controls that
# must fail (so a passing run means the checks can actually catch bugs).
#   $env:TMP=$env:TEMP='C:\mgtmp'; & C:\msys64\usr\bin\bash.exe fpga/hx422_lean/tb/run-tb.sh
set -e
export PATH=/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH
# MSYS2 bash hands native tools TMP=C:\TEMP, which may not exist
export TMP=C:/mgtmp TEMP=C:/mgtmp TMPDIR=C:/mgtmp
cd "$(cd "$(dirname "$0")" && pwd)"

for m in sys engine; do
  iverilog -g2012 -Wall -o hx_${m}_sim hx_${m}_tb.v ../hx_${m}.v
  vvp -n hx_${m}_sim | grep -E "^(PASS|FAIL)"
  vvp -n hx_${m}_sim | grep -q "^PASS" || { echo "TB FAIL"; exit 1; }
done

# negative controls: each mutant of the module must FAIL its own test
T=$(mktemp -d)
bad=0
mutant() {
  sed "$3" "../hx_$1.v" > "$T/m.v"
  iverilog -g2012 -o "$T/s" "hx_$1_tb.v" "$T/m.v"
  if vvp -n "$T/s" | grep -q "^PASS"; then
    echo "NEGATIVE CONTROL MISSED: $2"; bad=1
  else
    echo "negative control caught: $2"
  fi
}
sysmutant() { mutant sys "$1" "$2"; }
sysmutant "RESET vector served"       's/& ~vec_rst;/;/'
sysmutant "prescaler off by one"      "s/presc == 7'd95/presc == 7'd94/"
sysmutant "tick bytes read live"      's/dout = snap\[/dout = ticks[/'
sysmutant "reset doesn't disarm"      "s/      armed <= 1'b0;\$/      armed <= armed;/"
sysmutant "flag lost if clock died first (the rev 0.3 bug seen on the cart)" \
       "s/if (armed) armed_at_reset <= 1'b1;/armed_at_reset <= armed;/"
mutant engine "engine steps one byte, not two"     "s#cur_src <= cur_src + 24.d2;#cur_src <= cur_src + 24'd1;#"
mutant engine "engine stops one word early"          "s#if (rem <= 17.d2)#if (rem <= 17'd4)#"
mutant engine "scratch offset ignores the half"     "s#{~addr_low\[10\], addr_low\[9:0\]}#{addr_low\[10\], addr_low\[9:0\]}#"
mutant engine "fill writes only the low byte"        "s#word    <= {r_fill, r_fill};#word    <= {8'd0, r_fill};#"
mutant engine "staging decode ignores the bank"     "s#(addr_q\[21:16\] == 6.h30) & ##"

rm -rf "$T"
[ "$bad" -eq 0 ] && echo "TB PASS: directed test + negative controls" || { echo "TB FAIL"; exit 1; }
