#!/usr/bin/env python3
# mcasm.py -- the mixer's control engine (hx_mctl.v, rev 0.53): mctl.asm
# assembled to hx_mctl_ucode.hex. Run it after editing the program:
#   python mcasm.py            writes hx_mctl_ucode.hex
#   python mcasm.py --check    exits 1 if hx_mctl_ucode.hex is stale
#   python mcasm.py --list     prints the listing
#   --src FILE / --out FILE    another source or output (the bench's mutants)
#
# The source, one instruction a line; ";" to the end of a line is a comment:
#   label:
#   .equ NAME expr           a constant (Python expressions, earlier .equ names)
#   add  rd, ra, rb          sub, and, or, xor
#   addi rd, ra, imm         sign-extended; subi, andi, ori: zero-extended
#   lui  rd, imm             rd = imm << 16
#   li   rd, imm32           ori, or lui and ori
#   mov  rd, ra              add rd, ra, r0
#   shli rd, ra, n           shri; shlv rd, ra, rb; shrv
#   mul  rd, ra, rb          rd = the low word, HI the high
#   mfhi rd   mfq rd   sext8 rd, ra   dstep rd, rb
#   b label                  bz bnz bc bnc bn bnn bgt ble: on the last result
#   ldv rd, ra, word         a voice word: ra the voice; stv ra, word, rb
#   ldh rd, ra, word         a sound record's word: ra the handle
#   ldx rd, ra               the 2^(i/256) table
#   lds rd, spr [, ra]       a special register (ra: the voice it is about)
#   sts spr, ra, rb          a special register's action, voice ra, value rb
#   wait                     until there is a job
#   jal [rd,] label          rd (default r31) = the next address
#   jr ra    ret             (ret = jr r31)
#   nop
#
# Public domain (CC0). No warranty.
import sys, os, re

OPS = dict(nop=0, add=1, sub=2, and_=3, or_=4, xor=5, addi=6, subi=7, andi=8, ori=9,
           lui=10, shli=11, shri=12, shlv=13, shrv=14, mul=15, mfhi=16, sext8=17,
           dstep=18, mfq=19, b=20, ldv=21, stv=22, ldh=23, ldx=24, lds=25, sts=26,
           wait=27, jal=28, jr=29)
CONDS = dict(b=0, bz=1, bnz=2, bc=3, bnc=4, bn=5, bnn=6, bgt=7, ble=8)

here = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(here, "mctl.asm")
OUT = os.path.join(here, "hx_mctl_ucode.hex")
DEPTH = 512


def word(op, rd=0, ra=0, rb=0, imm=0):
    return (op << 31) | (rd << 26) | (ra << 21) | (rb << 16) | (imm & 0xFFFF)


def assemble(text):
    equ, labels, items = {}, {}, []
    # pass 1: labels and sizes
    for n, raw in enumerate(text.split("\n"), 1):
        line = raw.split(";")[0].strip()
        if not line:
            continue
        while True:
            m = re.match(r"^([A-Za-z_][\w]*):\s*(.*)$", line)
            if not m:
                break
            if m.group(1) in labels:
                raise SystemExit("mctl.asm line %d: %s twice" % (n, m.group(1)))
            labels[m.group(1)] = sum(len(i[2]) for i in items)
            line = m.group(2).strip()
        if not line:
            continue
        parts = line.split(None, 1)
        mn = parts[0].lower()
        args = [a.strip() for a in parts[1].split(",")] if len(parts) > 1 else []
        if mn == ".equ":
            k, v = parts[1].split(None, 1)
            equ[k] = eval(v, {}, dict(equ))
            continue
        items.append((n, mn, [None] * size_of(mn, args, equ), args))
    # pass 2: encode
    out = []
    for n, mn, slots, args in items:
        try:
            out.extend(encode(mn, args, equ, labels))
        except SystemExit:
            raise
        except Exception as e:
            raise SystemExit("mctl.asm line %d: %s: %s" % (n, mn, e))
    if len(out) > DEPTH:
        raise SystemExit("mctl.asm: %d words, the ROM holds %d" % (len(out), DEPTH))
    return out, labels


def val(s, equ, labels=None):
    env = dict(equ)
    if labels:
        env.update(labels)
    return int(eval(s, {}, env))


def size_of(mn, args, equ):
    if mn == "li":
        try:
            v = val(args[1], equ) & 0xFFFFFFFF
        except Exception:
            return 2
        return 1 if v < 0x10000 else (1 if v & 0xFFFF == 0 else 2)
    return 1


def reg(s):
    m = re.match(r"^r(\d+)$", s.strip().lower())
    if not m or int(m.group(1)) > 31:
        raise ValueError("not a register: %s" % s)
    return int(m.group(1))


def encode(mn, a, equ, labels):
    if mn in ("add", "sub", "and", "or", "xor"):
        return [word(OPS[mn if mn in OPS else mn + "_"], reg(a[0]), reg(a[1]), reg(a[2]))]
    if mn in ("addi", "subi", "andi", "ori"):
        v = val(a[2], equ)
        if mn == "addi" and not -32768 <= v <= 32767:
            raise ValueError("addi's immediate is 16 bits, signed: %d" % v)
        if mn != "addi" and not 0 <= v <= 0xFFFF:
            raise ValueError("%s's immediate is 16 bits, unsigned: %d" % (mn, v))
        return [word(OPS[mn], reg(a[0]), reg(a[1]), 0, v)]
    if mn == "lui":
        return [word(OPS["lui"], reg(a[0]), 0, 0, val(a[1], equ))]
    if mn == "li":
        v = val(a[1], equ) & 0xFFFFFFFF
        rd = reg(a[0])
        if v < 0x10000:
            return [word(OPS["ori"], rd, 0, 0, v)]
        if v & 0xFFFF == 0:
            return [word(OPS["lui"], rd, 0, 0, v >> 16)]
        return [word(OPS["lui"], rd, 0, 0, v >> 16), word(OPS["ori"], rd, rd, 0, v & 0xFFFF)]
    if mn == "mov":
        return [word(OPS["add"], reg(a[0]), reg(a[1]), 0)]
    if mn in ("shli", "shri"):
        n = val(a[2], equ)
        if not 0 <= n <= 31:
            raise ValueError("a shift is 0-31")
        return [word(OPS[mn], reg(a[0]), reg(a[1]), 0, n)]
    if mn in ("shlv", "shrv", "mul"):
        return [word(OPS[mn], reg(a[0]), reg(a[1]), reg(a[2]))]
    if mn in ("mfhi", "mfq"):
        return [word(OPS[mn], reg(a[0]))]
    if mn == "sext8":
        return [word(OPS[mn], reg(a[0]), reg(a[1]))]
    if mn == "dstep":
        return [word(OPS[mn], reg(a[0]), reg(a[0]), reg(a[1]))]
    if mn in CONDS:
        return [word(OPS["b"], CONDS[mn], 0, 0, labels[a[0]])]
    if mn in ("ldv", "ldh"):
        return [word(OPS[mn], reg(a[0]), reg(a[1]), 0, val(a[2], equ))]
    if mn == "stv":
        return [word(OPS[mn], 0, reg(a[0]), reg(a[2]), val(a[1], equ))]
    if mn == "ldx":
        return [word(OPS[mn], reg(a[0]), reg(a[1]))]
    if mn == "lds":
        return [word(OPS[mn], reg(a[0]), reg(a[2]) if len(a) > 2 else 0, 0, val(a[1], equ))]
    if mn == "sts":
        return [word(OPS[mn], 0, reg(a[1]), reg(a[2]), val(a[0], equ))]
    if mn in ("wait", "nop"):
        return [word(OPS[mn])]
    if mn == "jal":
        rd, tgt = (reg(a[0]), a[1]) if len(a) == 2 else (31, a[0])
        return [word(OPS["jal"], rd, 0, 0, labels[tgt])]
    if mn == "jr":
        return [word(OPS["jr"], 0, reg(a[0]))]
    if mn == "ret":
        return [word(OPS["jr"], 0, 31)]
    raise ValueError("unknown instruction")


def main():
    global SRC, OUT
    if "--src" in sys.argv: SRC = sys.argv[sys.argv.index("--src") + 1]
    if "--out" in sys.argv: OUT = sys.argv[sys.argv.index("--out") + 1]
    text = open(SRC).read()
    code, labels = assemble(text)
    words = code + [0] * (DEPTH - len(code))
    hexed = "".join("%09X\n" % w for w in words)
    if "--list" in sys.argv:
        inv = {}
        for k, v in labels.items():
            inv.setdefault(v, []).append(k)
        for i, w in enumerate(code):
            print("%03d %09X %s" % (i, w, " ".join(inv.get(i, []))))
    if "--check" in sys.argv:
        old = open(OUT).read() if os.path.exists(OUT) else ""
        if old.replace("\r", "") != hexed:
            print("hx_mctl_ucode.hex is stale: run python mcasm.py")
            sys.exit(1)
        return
    open(OUT, "w", newline="\n").write(hexed)
    print("mcasm: %d of %d words" % (len(code), DEPTH))


if __name__ == "__main__":
    main()
