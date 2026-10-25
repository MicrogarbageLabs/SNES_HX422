#!/usr/bin/env python3
# fxasm.py -- the effects engine's program (hx_fx.v, rev 0.49), assembled to
# hx_fx_ucode.hex. Run it after editing the program below:
#   python fxasm.py            writes hx_fx_ucode.hex
#   python fxasm.py --check    exits 1 if hx_fx_ucode.hex is stale
#
# The engine issues one instruction a clock into a 4-stage pipeline: I (the
# instruction; the data and coefficient RAMs are read), 1 (the operands
# land), 2 (the multiply), 3 (the accumulator, and every data-RAM write).
# So a value written by an instruction is readable 4 instructions later;
# this assembler pads with NOPs where the program reads too soon, and before
# each branch back (a forward branch's target inherits what is in flight).
# Second-bus operations stall in stage I while the pipeline behind them
# drains; they count as one instruction here, which is the conservative case
# (an access skipped because the line isn't live yet doesn't stall).
#
# Instruction word, 36 bits; op [35:32]:
#   MUL/MAC  [31:24] a, [23:20] c, [19:18] B select (0 lo, 1 hi, 2 a byte
#            << 8), [17:16] the byte, [15] negate B, [14] H, [13] T, [12] P
#   RES/EXT/ZERO   [31:24] a (+ H T P); EXT [1:0] 0 echo L, 1 echo R, 2 reverb
#            (EXT writes the send saturated to 16 bits)
#   EMIT     [0] side (1 = R), [1] shift 12 (else 15)
#   SRDE/SWRE  [31:24] a (+ H T P), [0] side
#   SRDR/SWRR  [31:26] a (0-63), [25:13] tank 1's offset, [12:0] tank 0's
#   BR       [31:29] condition (0 always, 1 echo off, 2 reverb off, 3 echo
#            restart -- taken clears it, 4 reverb restart, likewise), [8:0] target
# Address modifiers: H adds the history pointer to a[2:0]; T sets a[3] for
# the right tank; P flips a[0] in ping-pong.
#
# Public domain (CC0). No warranty.
import sys, os

NOP, MUL, MAC, RES, EXT, ZERO, EMIT, SRDE, SWRE, SRDR, SWRR, BR, ESTEP, RSTEP, DONE = range(15)

# ---- the data RAM (18-bit words) ---------------------------------------------
HL, HR = 0, 8              # the echo's history rings, 8 a side
F = 16                     # the comb filters' states: 16 + 8t + i
FL, FR = 32, 33            # the echo's FIR outputs (P flips them)
WL, WR = 34, 35
EL, ER = 36, 37            # the echo's sends, saturated
RIN, RPREV, X, IN = 39, 40, 41, 42
W, A, B = 43, 44, 45
W2, A2, B2 = 46, 47, 56
Y = 48                     # the comb outputs, 48-55
WET = 64                   # 64 left tank, 72 right (T)
# ---- the coefficient RAM (two 18-bit halves) ----------------------------------
C_FB, C_VOL, C_FIR0, C_FIR1, C_RM, C_GAIN, C_WVOL, C_K, C_K2 = 2, 3, 4, 5, 7, 8, 9, 10, 11
LO, HI, BY = 0, 1, 2       # C_K: lo 2^15, hi 2^14; C_K2: lo 2^13

COMB = [593, 631, 678, 720, 755, 792, 827, 859]
AP = [295, 234, 181, 119]

prog = []          # (op, fields) or ("label", name)
def L(name): prog.append(("label", name))
def mac(op, a, c, bsel=LO, byte=0, neg=0, H=0, T=0, P=0):
    prog.append((op, dict(a=a, c=c, bsel=bsel, byte=byte, neg=neg, H=H, T=T, P=P)))
def MULi(*a, **k): mac(MUL, *a, **k)
def MACi(*a, **k): mac(MAC, *a, **k)
def wr(op, a, x=0, H=0, T=0, P=0): prog.append((op, dict(a=a, x=x, H=H, T=T, P=P)))
def emit(side, sh12): prog.append((EMIT, dict(x=side | (sh12 << 1))))
def srde(op, a, side, H=0): prog.append((op, dict(a=a, x=side, H=H, T=0, P=0)))
def srdr(op, a, off0, off1): prog.append((op, dict(a=a, off0=off0 & 8191, off1=off1 & 8191)))
def br(cond, target): prog.append((BR, dict(cond=cond, target=target)))
def op0(op): prog.append((op, {}))

# the reverb's lines: write offsets o_i, read offsets o_i + n_i, a tank each
offs = [[], []]
for t in range(2):
    o = 0
    for n in COMB + AP:
        n += 12 * t
        offs[t].append((o, o + n))
        o += n + 1
def line(i, rd): return offs[0][i][rd], offs[1][i][rd]

# ---- the program ---------------------------------------------------------------
# the sends, saturated to 16 bits, first: the reverb's input is ready by the time
# either path gets to it
wr(EXT, EL, 0)
wr(EXT, ER, 1)
wr(EXT, RIN, 2)
br(3, "clr_e")
L("r1"); br(4, "clr_r")
L("r2"); br(1, "rev")
# ECHO: this frame's slot in at h[0] (the history pointer: h[k] at k - 1),
# the FIRs (h[0]'s tap last, so the read has landed), the outputs, feedback
srde(SRDE, HL + 7, 0, H=1)
srde(SRDE, HR + 7, 1, H=1)
for side, base in ((0, HL), (1, HR)):
    for n, k in enumerate(list(range(1, 8)) + [0]):
        (MULi if n == 0 else MACi)(base + ((k - 1) & 7), C_FIR0 + (k >> 2), BY, k & 3, H=1)
    wr(RES, FL + side)
MULi(FL, C_VOL, LO); emit(0, 0)
MULi(EL, C_K, LO); MACi(FL, C_FB, LO, P=1); wr(RES, WL)
MULi(FR, C_VOL, HI); emit(1, 0)
MULi(ER, C_K, LO); MACi(FR, C_FB, LO, P=1); wr(RES, WR)
srde(SWRE, WL, 0)
srde(SWRE, WR, 1)
op0(ESTEP)
L("rev")
# REVERB: x = the average of this pass's input and the last's; rprev always
MULi(RIN, C_K, HI); MACi(RPREV, C_K, HI); wr(RES, X)
MULi(RIN, C_K, LO); wr(RES, RPREV)
br(2, "out")
MULi(X, C_GAIN, LO); wr(RES, IN)
# the combs, two in flight: comb i's filter, comb i-1's write
srdr(SRDR, Y + 0, *line(0, 1))
Ws = [W, W2]
for i in range(9):
    if i < 7: srdr(SRDR, Y + i + 1, *line(i + 1, 1))
    if i < 8:   # f = y + ((f - y) d >> 15), as (y 2^15 + f d - y d) >> 15
        MULi(Y + i, C_K, LO); MACi(F + i, C_RM, HI, T=1); MACi(Y + i, C_RM, HI, neg=1); wr(RES, F + i, T=1)
    if i >= 2: srdr(SWRR, Ws[(i - 2) & 1], *line(i - 2, 0))
    if i >= 1:  # its write: in + (f room >> 15)
        MULi(IN, C_K, LO); MACi(F + i - 1, C_RM, LO, T=1); wr(RES, Ws[(i - 1) & 1])
    if i == 8: srdr(SRDR, B, *line(8, 1))
# the combs' sum >> 2, then the allpasses, a and b ping-ponged
for i in range(8):
    (MULi if i == 0 else MACi)(Y + i, C_K2, LO)
wr(RES, A)
srdr(SWRR, Ws[1], *line(7, 0))
As, Bs = [A, A2], [B, B2]
for j in range(4):
    a_, an, b_, bn = As[j & 1], As[(j + 1) & 1], Bs[j & 1], Bs[(j + 1) & 1]
    w = Ws[j & 1]
    if j < 3: srdr(SRDR, bn, *line(9 + j, 1))
    MULi(b_, C_K, LO); MACi(a_, C_K, LO, neg=1); wr(RES, an)     # a' = b - a
    if j >= 1: srdr(SWRR, Ws[(j - 1) & 1], *line(8 + j - 1, 0))
    MULi(a_, C_K, LO); MACi(b_, C_K, HI); wr(RES, w)            # write a + (b >> 1)
MULi(As[0], C_K, LO); wr(RES, WET, T=1)
srdr(SWRR, Ws[1], *line(11, 0))
op0(RSTEP)
L("out")
MULi(WET, C_WVOL, LO); emit(0, 1)
MULi(WET + 8, C_WVOL, HI); emit(1, 1)
op0(DONE)
# restarts: the state in the data RAM back to 0
L("clr_e")
for a in range(16): wr(ZERO, a)
br(0, "r1")
L("clr_r")
for a in list(range(16, 32)) + [WET, WET + 8, RPREV]: wr(ZERO, a)
br(0, "r2")

# ---- assembly: hazards, labels, words ---------------------------------------------
# A write at index i is readable from index i + 4. Hazards follow branches: a
# taken branch at b starts its target at cycle b + 1, so the target inherits
# what was in flight; a branch back to a placed label drains first.
def writes(op, f):
    return op in (RES, EXT, ZERO, SRDE, SRDR)

def addr_key(op, f):
    # the slots an access can touch; history slots (H) by their offset, since
    # the pointer is the same for every access in a pass's echo
    a = f["a"]
    if op in (SRDR, SWRR): return {a}
    if f.get("H"): return {("H", a)}
    s = set()
    for p in ([0, 1] if f.get("P") else [0]):
        for t in ([0, 1] if f.get("T") else [0]):
            s.add((a ^ p) | (t << 3))
    return s

out = []           # (op, fields)
labels = {}
ready = {}         # slot -> the first index that may read it
inherit = {}       # label -> [{slot: offset from the label}]
for item in prog:
    if item[0] == "label":
        labels[item[1]] = len(out)
        for st in inherit.get(item[1], []):
            for k, off in st.items():
                ready[k] = max(ready.get(k, 0), len(out) + off)
        continue
    op, f = item
    need = len(out)
    if op in (MUL, MAC, SWRE, SWRR):
        for k in addr_key(op, f):
            need = max(need, ready.get(k, 0))
    if op == BR and f["target"] in labels:
        need = max([need] + list(ready.values()))
    while len(out) < need: out.append((NOP, {}))
    if op == BR and f["target"] not in labels:
        b = len(out)
        inherit.setdefault(f["target"], []).append({k: r - (b + 1) for k, r in ready.items() if r > b + 1})
    if writes(op, f):
        for k in addr_key(op, f): ready[k] = len(out) + 4
    out.append((op, f))

def enc(op, f):
    w = op << 32
    if op in (MUL, MAC):
        w |= f["a"] << 24 | f["c"] << 20 | f["bsel"] << 18 | f["byte"] << 16 | f["neg"] << 15
        w |= f["H"] << 14 | f["T"] << 13 | f["P"] << 12
    elif op in (RES, EXT, ZERO, SRDE, SWRE):
        w |= f["a"] << 24 | f.get("H", 0) << 14 | f.get("T", 0) << 13 | f.get("P", 0) << 12 | f.get("x", 0)
    elif op == EMIT:
        w |= f["x"]
    elif op in (SRDR, SWRR):
        assert f["a"] < 64
        w |= f["a"] << 26 | f["off1"] << 13 | f["off0"]
    elif op == BR:
        w |= f["cond"] << 29 | labels[f["target"]]
    return w

DEPTH = 256
assert len(out) <= DEPTH, len(out)
words = [enc(op, f) for (op, f) in out] + [DONE << 32] * (DEPTH - len(out))
text = "".join("%09X\n" % w for w in words)
here = os.path.dirname(os.path.abspath(__file__))
path = os.path.join(here, "hx_fx_ucode.hex")
nops = sum(1 for (op, f) in out if op == NOP)
if "--check" in sys.argv:
    old = open(path).read() if os.path.exists(path) else ""
    if old != text:
        print("hx_fx_ucode.hex is stale: run python fxasm.py"); sys.exit(1)
    sys.exit(0)
open(path, "w", newline="\n").write(text)
print("hx_fx_ucode.hex: %d of %d words (%d NOPs)" % (len(out), DEPTH, nops))
