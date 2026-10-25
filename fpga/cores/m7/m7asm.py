"""m7asm.py -- assembler for the mode 7 unit's microcode (hx_m7.v).

    python m7asm.py m7.asm m7_ucode.hex m7_rf.hex

A line is a label ("NAME:"), a directive, or instructions separated by
';' (comments start with '#'). Writes the 512 x 36-bit microcode ROM and the
128 x 32-bit register file's initial contents (the constants).

Directives:
    .sreg NAME word        a register the SNES writes (words 0-15)
    .reg NAME ...          working registers (allocated from word 16)
    .const NAME v [v...]   constants (from word 96); several values = a table
    .equ NAME value        a number for immediates

Instruction word: [35:31] op, [30:24] ra, [23:17] rb, [16:15] source mode
(0 .32, 1 .16, 2 .10, 3 P), [14:0] immediate (bit 14 = indexed by IX, for
LD/ADD/SUB/AND and SHR/SHL). "op ... >R" puts R in rb: the result is also
written to R (rb = 0, the SNES's command word, means no write).

Public domain (CC0). No warranty.
"""
import re, sys

OPS = dict(NOP=0, LD=1, ADD=2, SUB=3, AND=4, LDI=5, ADDI=6, SHR=7, SHL=8, CLAMP=9, SATU=10, NEG=11,
           ABSG=12, SGNEG=13, WR=14, MUL=15, DIVS=16, LDN=17, LDQ=18, BR=19, CALL=20, RET=21, DJNZ=22,
           SETLC=23, IXOP=24, TW=25, TWA=26, LINE=27, PRD=28, PWR=29, PK=30, SYS=31)
CONDS = dict(ALWAYS=0, Z=1, NZ=2, NEG=3, NNEG=4, POS=5, LE=6)
MODES = {'32': 0, '16': 1, '10': 2}

def main(src, rom_out, rf_out):
    regs, consts, equ, labels = {}, {}, {}, {}
    rf_init = [0] * 128
    next_reg, next_const = 16, 96
    prog = []                                  # (line number, text)
    for n, raw in enumerate(open(src, encoding='utf-8'), 1):
        line = raw.split('#', 1)[0].strip()
        if not line:
            continue
        if line.startswith('.'):
            w = line.split()
            if w[0] == '.sreg':
                regs[w[1]] = int(w[2], 0)
            elif w[0] == '.reg':
                for name in w[1:]:
                    regs[name] = next_reg
                    next_reg += 1
            elif w[0] == '.const':
                regs[w[1]] = next_const
                for v in w[2:]:
                    rf_init[next_const] = int(v, 0) & 0xFFFFFFFF
                    next_const += 1
            elif w[0] == '.equ':
                equ[w[1]] = int(w[2], 0)
            else:
                raise SystemExit('%d: unknown directive %s' % (n, w[0]))
            if next_reg > 96 or next_const > 128:
                raise SystemExit('%d: register file full' % n)
            continue
        while True:
            m = re.match(r'^([A-Za-z_][A-Za-z0-9_]*):\s*(.*)$', line)
            if not m:
                break
            labels[m.group(1)] = len(prog)
            line = m.group(2)
        for ins in line.split(';'):
            ins = ins.strip()
            if ins:
                prog.append((n, ins))
    if len(prog) > int(__import__("os").environ.get("M7_ROMW", "512")):
        raise SystemExit('program too long: %d words' % len(prog))

    def num(tok, n):
        tok = tok.strip()
        if tok in equ:
            return equ[tok]
        if tok in labels:
            return labels[tok]
        try:
            return int(eval(tok, {}, dict(equ)))
        except Exception:
            raise SystemExit('%d: bad number %r' % (n, tok))

    def reg(tok, n):
        tok = tok.strip()
        if tok not in regs:
            raise SystemExit('%d: unknown register %r' % (n, tok))
        return regs[tok]

    words = []
    for n, ins in prog:
        dest = None
        if '>' in ins:                         # "op ... >R": write the result to R
            ins, d = ins.split('>', 1)
            ins, dest = ins.strip(), d.strip()
        m = re.match(r'^([A-Z][A-Z0-9]*)(?:\.([A-Z0-9]+))?\s*(.*)$', ins)
        if not m:
            raise SystemExit('%d: bad instruction %r' % (n, ins))
        mn, suf, args = m.group(1), m.group(2), m.group(3).strip()
        a = [x.strip() for x in args.split(',')] if args else []
        ra = rb = mode = imm = 0
        if mn in ('LD', 'ADD', 'SUB', 'AND'):
            op = OPS[mn]
            if a[0] == 'P':
                mode = 3
            else:
                ra = reg(a[0], n)
                if suf == 'X':
                    imm = 1 << 14
                elif suf:
                    mode = MODES[suf]
        elif mn == 'SUBI':
            op, imm = OPS['ADDI'], -num(a[0], n)
        elif mn in ('LDI', 'ADDI'):
            op, imm = OPS[mn], num(a[0], n)
        elif mn in ('SHR', 'SHL'):
            op = OPS[mn]
            imm = (1 << 14) if suf == 'X' else num(a[0], n)
        elif mn in ('CLAMP', 'SATU', 'NEG', 'ABSG', 'SGNEG', 'LDN', 'LDQ', 'RET', 'NOP'):
            op = OPS[mn]
        elif mn == 'WR':
            op, rb = OPS['WR'], reg(a[0], n)
        elif mn == 'MUL':
            op, ra, rb = OPS['MUL'], reg(a[0], n), reg(a[1], n)
        elif mn == 'DIVS':
            op, imm, ra = OPS['DIVS'], num(a[0], n), reg(a[1], n)
        elif mn == 'BR':
            op, rb, imm = OPS['BR'], CONDS[suf or 'ALWAYS'], num(a[0], n)
        elif mn in ('CALL', 'DJNZ', 'SETLC'):
            op, imm = OPS[mn], num(a[0], n)
        elif mn == 'SETIX':
            op, imm = OPS['IXOP'], num(a[0], n)
        elif mn == 'INCIX':
            op, imm = OPS['IXOP'], 1 << 13
        elif mn == 'MOVIX':
            op, imm, ra = OPS['IXOP'], 2 << 13, reg(a[0], n)
        elif mn in ('TW', 'TWA', 'PRD', 'PWR'):
            op, imm = OPS[mn], num(a[0], n)
        elif mn == 'TWW':                      # two bytes, little-endian, at an even address
            op, imm = OPS['TWA'], num(a[0], n) | (1 << 11)
        elif mn in ('LINE0', 'LINEINC', 'LDL'):
            op, imm = OPS['LINE'], ('LINE0', 'LINEINC', 'LDL').index(mn)
        elif mn in ('PK0', 'PKINC', 'LDPK'):
            op, imm = OPS['PK'], ('PK0', 'PKINC', 'LDPK').index(mn)
        elif mn in ('DISPATCH', 'TBSTART', 'TBDONE'):
            op, imm = OPS['SYS'], ('DISPATCH', 'TBSTART', 'TBDONE').index(mn)
        else:
            raise SystemExit('%d: unknown instruction %r' % (n, mn))
        if dest is not None:
            if op in (OPS['MUL'], OPS['BR'], OPS['WR'], OPS['DIVS'], OPS['CALL'], OPS['RET'], OPS['DJNZ'],
                      OPS['SETLC'], OPS['IXOP'], OPS['TW'], OPS['TWA'], OPS['PWR'], OPS['SYS'], OPS['LDN']):
                raise SystemExit('%d: %s has no result to write' % (n, mn))
            rb = reg(dest, n)
            if rb == 0:
                raise SystemExit('%d: word 0 is not writable' % n)
        if op in (OPS['LDI'], OPS['ADDI']) and not -16384 <= imm <= 16383:
            raise SystemExit('%d: immediate %d out of range' % (n, imm))
        imm &= 0x7FFF
        words.append((op << 31) | (ra << 24) | (rb << 17) | (mode << 15) | imm)

    with open(rom_out, 'w') as f:
        for k in range(512):
            f.write('%09x\n' % (words[k] if k < len(words) else 0))
    with open(rf_out, 'w') as f:
        for v in rf_init:
            f.write('%08x\n' % v)
    print('%d microcode words, %d working registers, %d constant words'
          % (len(words), next_reg - 16, next_const - 96))

if __name__ == '__main__':
    main(*sys.argv[1:4])
