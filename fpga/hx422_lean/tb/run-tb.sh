#!/bin/sh
# run-tb.sh -- the lean core's directed tests, plus negative controls that
# must fail (so a passing run means the checks can actually catch bugs).
#   $env:TMP=$env:TEMP='C:\mgtmp'; & C:\msys64\usr\bin\bash.exe fpga/hx422_lean/tb/run-tb.sh
set -e
export PATH=/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH
# MSYS2 bash hands native tools TMP=C:\TEMP, which may not exist
export TMP=C:/mgtmp TEMP=C:/mgtmp TMPDIR=C:/mgtmp
cd "$(cd "$(dirname "$0")" && pwd)"

iverilog -g2012 -Wall -o hx_sys_sim hx_sys_tb.v ../hx_sys.v
vvp -n hx_sys_sim | grep -E "^(PASS|FAIL)"
vvp -n hx_sys_sim | grep -q "^PASS" || { echo "TB FAIL"; exit 1; }

# negative controls: each mutant of hx_sys.v must FAIL the same test
T=$(mktemp -d)
bad=0
mutant() {
  sed "$2" ../hx_sys.v > "$T/m.v"
  iverilog -g2012 -o "$T/s" hx_sys_tb.v "$T/m.v"
  if vvp -n "$T/s" | grep -q "^PASS"; then
    echo "NEGATIVE CONTROL MISSED: $1"; bad=1
  else
    echo "negative control caught: $1"
  fi
}
mutant "RESET vector served"       's/& ~vec_rst;/;/'
mutant "prescaler off by one"      "s/presc == 7'd95/presc == 7'd94/"
mutant "tick bytes read live"      's/dout = snap\[/dout = ticks[/'
mutant "reset doesn't disarm"      "s/      armed <= 1'b0;\$/      armed <= armed;/"
mutant "flag lost if clock died first (the rev 0.3 bug seen on the cart)" \
       "s/if (armed) armed_at_reset <= 1'b1;/armed_at_reset <= armed;/"
rm -rf "$T"
[ "$bad" -eq 0 ] && echo "TB PASS: directed test + negative controls" || { echo "TB FAIL"; exit 1; }
