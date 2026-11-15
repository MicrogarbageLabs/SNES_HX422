# gen_sph.py -- the tree walk's sphere (the second engine's program, emu/r3d_ge2.h, checked by r3d_ge2sph) written for
# the first geometry engine (emu/r3d_geo.h, an accumulator machine).
#
# Each operation becomes loads, ops and stores. A product is MUL then a load from P (shifts only on LD: a shift of
# 24 is two, 8 then 16, which floors the same); a sum of two products is MULN, then MAD (ACC = 0 - a, then P - ACC b)
# or MSU, then the store from P. One product is in flight at a time, and a read of P waits five clocks after its
# MUL: so the scheduler starts a product, fills the wait with operations that don't depend on it, and only then
# stores. The operations are ordered by their dependencies (read after write, write after read, write after write,
# all in the second engine's order), and the jumps last. NOPs go wherever the simulator's hazard rules need them.
# Writes the C lines for g_prog: python gen_sph.py out.txt
import sys

NODES = ['nX0','nX1','nZ0','nZ1','nLO','nHI','nMRG','nST','nDX0','nDX1','nDZ0','nDZ1','nNX','nNZ','nS0','nS1','nS2','nS3',
         'nQX','nQZ','nD2F','nD2N','nTF','nTN','nYLO','nYHI','nT1','nT2','nT3','nT4','nT5','nT6','nT7','nMX','nMZ','nMY',
         'nEX','nEZ','nE','nEH','nRA','nBIG','nSM','nR','nVX','nZ1R','nVY','nVZ','nA','nB','nC','nD','nR1','nR2','nU','nW',
         'nP','nQ','nO0','nO1','nO2','nO3','nO4','nI0','nI1','nI2','nI3','nI4']
CONSTS = ['cCX','cCZ','cCY','cHS','cSY','cCYAW','cSP','cCP','cCURV','cFALL','cFR2','cF','c121','c97','cS121','cS97',
          'cK1','cNK1','cK2','cNK2','cZN','c92682','c27146','cTWO']
NB, CB = 128, 448          # the node words (XA) and the frame's constants (XB) in the register file
SHC = {0: 'SH0', 8: 'SH8', 14: 'SH14', 16: 'SH16'}

# the operations, in the second engine's order
OPS = [
 ('sub','nDX0','nX0','cCX'), ('sub','nDX1','nX1','cCX'), ('sub','nDZ0','nZ0','cCZ'), ('sub','nDZ1','nZ1','cCZ'),
 ('mul','nYLO','nLO','cHS',0), ('mul','nYHI','nHI','cHS',0),
 ('min','nT1','nDX1','K0'), ('min','nT2','nDZ1','K0'),
 ('mul','nS0','nDX0','nDX0',0), ('mul','nS1','nDX1','nDX1',0), ('mul','nS2','nDZ0','nDZ0',0), ('mul','nS3','nDZ1','nDZ1',0),
 ('max','nNX','nDX0','nT1'), ('max','nNZ','nDZ0','nT2'),
 ('add','nMX','nDX0','nDX1'), ('add','nMZ','nDZ0','nDZ1'), ('sub','nEX','nDX1','nDX0'), ('sub','nEZ','nDZ1','nDZ0'),
 ('sub','nYLO','nYLO','cCY'), ('sub','nYHI','nYHI','cCY'),
 ('muln','nNX','nNX'), ('mad','nD2N','nNZ','nNZ',0),
 ('max','nQX','nS0','nS1'), ('max','nQZ','nS2','nS3'), ('max','nE','nEX','nEZ'),
 ('muln','nMX','cCYAW'), ('msu','nVX','nMZ','cSY',14), ('add','nD2F','nQX','nQZ'),
 ('muln','nMX','cSY'), ('mad','nZ1R','nMZ','cCYAW',14),
 ('subc','nTN','nD2N','cFR2'), ('mul','nRA','nE','c92682',16), ('mul','nT5','nD2N','cCURV',24),
 ('subc','nTF','nD2F','cFR2'), ('mul','nT3','nD2F','cCURV',24), ('mul','nT6','nTN','cFALL',24), ('mul','nT4','nTF','cFALL',24),
 ('add','nRA','nRA','cTWO'),
 ('sub','nYHI','nYHI','nT5'), ('sub','nYLO','nYLO','nT3'), ('sub','nYHI','nYHI','nT6'), ('sub','nYLO','nYLO','nT4'),
 ('add','nMY','nYLO','nYHI'), ('sub','nEH','nYHI','nYLO'),
 ('min','nSM','nRA','nEH'), ('max','nBIG','nRA','nEH'),
 ('muln','nMY','cCP'), ('mad','nVY','nZ1R','cSP',14), ('add','nBIG','nBIG','nMRG'),
 ('muln','nZ1R','cCP'), ('msu','nVZ','nMY','cSP',14),
 ('mul','nT7','nSM','c27146',16), ('mul','nA','nVX','cF',0), ('add','nR','nBIG','nT7'), ('mul','nC','nVY','cF',0),
 ('mul','nB','nVZ','c121',0), ('mul','nD','nVZ','c97',0), ('mul','nR1','nR','cS121',0), ('mul','nR2','nR','cS97',0),
 ('add','nO0','nVZ','nR'), ('sub','nI0','nVZ','nR'), ('sub','nU','nA','nB'), ('add','nW','nA','nB'),
 ('sub','nP','nC','nD'), ('add','nQ','nC','nD'), ('sub','nO1','nU','nR1'), ('add','nO2','nW','nR1'),
 ('sub','nO3','nP','nR2'), ('add','nO4','nQ','nR2'), ('add','nI1','nU','nR1'), ('sub','nI2','nW','nR1'),
 ('add','nI3','nP','nR2'), ('sub','nI4','nQ','nR2'),
 ('jlt','nO0','cZN','sph_o'), ('jlt','cK1','nO1','sph_o'), ('jlt','nO2','cNK1','sph_o'), ('jlt','cK2','nO3','sph_o'),
 ('jlt','nO4','cNK2','sph_o'),
 ('jlt','nI0','cZN','sph_a'), ('jlt','cK1','nI1','sph_a'), ('jlt','nI2','cNK1','sph_a'), ('jlt','cK2','nI3','sph_a'),
 ('jlt','nI4','cNK2','sph_a'),
]


def build(ops):
    """the operations as nodes: 'alu' (one op and its store), 'chain' (a product: MUL or MULN with its consumer,
    then the store from P), 'jlt' (a compare and jump)"""
    nodes = []
    i = 0
    while i < len(ops):
        o = ops[i]
        if o[0] == 'muln':
            c = ops[i + 1]
            assert c[0] in ('mad', 'msu'), c
            nodes.append(dict(kind='chain', start=(o[1], o[2]), cons=(c[0], c[2], c[3]), dst=c[1], sh=c[4],
                              reads=[o[1], o[2], c[2], c[3]], writes=[c[1]]))
            i += 2
        elif o[0] == 'mul':
            nodes.append(dict(kind='chain', start=(o[2], o[3]), cons=None, dst=o[1], sh=o[4],
                              reads=[o[2], o[3]], writes=[o[1]]))
            i += 1
        elif o[0] == 'jlt':
            nodes.append(dict(kind='jlt', a=o[1], b=o[2], label=o[3], reads=[o[1], o[2]], writes=[]))
            i += 1
        else:
            clamp = o[0] == 'subc'
            nodes.append(dict(kind='alu', op=('SUB' if clamp else o[0].upper()), clamp=clamp, dst=o[1], a=o[2], b=o[3],
                              reads=[o[2], o[3]], writes=[o[1]]))
            i += 1
    return nodes


def deps(nodes):
    preds = [set() for _ in nodes]
    last_w, readers = {}, {}
    for k, n in enumerate(nodes):
        for r in n['reads']:
            if r in last_w:
                preds[k].add(last_w[r])
            readers.setdefault(r, []).append(k)
        for w in n['writes']:
            for rd in readers.get(w, []):
                if rd != k:
                    preds[k].add(rd)
            if w in last_w:
                preds[k].add(last_w[w])
            last_w[w] = k
            readers[w] = []
    jl = [k for k, n in enumerate(nodes) if n['kind'] == 'jlt']
    for j in jl:
        for k, n in enumerate(nodes):
            if n['kind'] != 'jlt':
                preds[j].add(k)
    for a, b in zip(jl, jl[1:]):
        preds[b].add(a)
    return preds


class Gen:
    def __init__(self):
        self.lines = []
        self.pos = 0            # the index of the next instruction
        self.wrote = {}         # physical RF word -> index of its last write
        self.setx = {0: -10, 1: -10}
        self.acc = None         # the name whose value ACC holds (None: unknown or a computed value)
        self.nops = 0

    def operand(self, name):
        """(smode, sa, physical word, index use or None)"""
        if name == 'K0':
            return 'S_RF', 0, 0, None
        if name == 'K1':
            return 'S_RF', 1, 1, None
        if name in NODES:
            i = NODES.index(name)
            return 'S_XA', i, NB + i, 0
        if name in CONSTS:
            i = CONSTS.index(name)
            return 'S_XB', i, CB + i, 1
        raise SystemExit('no operand ' + name)

    def phys(self, name):
        return self.operand(name)[2]

    def safe(self, names):
        return all(self.wrote.get(self.phys(n), -10) <= self.pos - 4 for n in names)

    def check(self, reads, uses):
        # the simulator's rules: no RF word read within three instructions after its write; no index used
        # within two after its SETX (uses: which index, 0 XA or 1 XB)
        while True:
            bad = any(p in self.wrote and self.pos - self.wrote[p] < 4 for p in reads)
            bad = bad or any(self.pos - self.setx[u] < 3 for u in uses)
            if not bad:
                return
            self.lines.append('    NOP,')
            self.pos += 1
            self.nops += 1

    def emit(self, text, reads=(), uses=(), write=None):
        self.check(list(reads), list(uses))
        self.lines.append('    ' + text + ',')
        if write is not None:
            self.wrote[write] = self.pos
        self.pos += 1

    def use_of(self, iu):
        return [] if iu is None else [iu]

    def ensure_acc(self, name):
        if self.acc == name:
            return
        sm, sa, ph, iu = self.operand(name)
        self.emit('LD(%s, %d)' % (sm, sa), reads=[ph], uses=self.use_of(iu))
        self.acc = name

    def store_p(self, dst, sh):
        d = NODES.index(dst)
        ph = NB + d
        if sh == 24:
            self.emit('W(G_LD, S_P, 0, SH8, D_XA, %d)' % d, write=ph)
            self.emit('W(G_LD, S_XA, %d, SH16, D_XA, %d)' % (d, d), reads=[ph], uses=[0], write=ph)
        else:
            self.emit('W(G_LD, S_P, 0, %s, D_XA, %d)' % (SHC[sh], d), write=ph)
        self.acc = dst

    def alu(self, op, dst, a, b, clamp=False):
        self.ensure_acc(a)
        sm, sa, ph, iu = self.operand(b)
        d = NODES.index(dst)
        if clamp:
            self.emit('I(G_SUB, %s, %d, 0)' % (sm, sa), reads=[ph], uses=self.use_of(iu))
            self.emit('W(G_MAX, S_RF, K0, 0, D_XA, %d)' % d, reads=[0], write=NB + d)
        else:
            self.emit('W(G_%s, %s, %d, 0, D_XA, %d)' % (op, sm, sa, d), reads=[ph], uses=self.use_of(iu), write=NB + d)
        self.acc = dst

    def mul(self, a, b):
        self.ensure_acc(a)
        sm, sa, ph, iu = self.operand(b)
        self.emit('I(G_MUL, %s, %d, 0)' % (sm, sa), reads=[ph], uses=self.use_of(iu))

    def consumer(self, kind, a, b):
        if kind == 'mad':
            # P + a b: ACC = 0 - a, then P - ACC b
            self.emit('LD(S_RF, K0)', reads=[0])
            sm, sa, ph, iu = self.operand(a)
            self.emit('I(G_SUB, %s, %d, 0)' % (sm, sa), reads=[ph], uses=self.use_of(iu))
            self.acc = None
            sm, sa, ph, iu = self.operand(b)
            self.emit('I(G_MSU, %s, %d, 0)' % (sm, sa), reads=[ph], uses=self.use_of(iu))
        else:
            self.ensure_acc(a)
            sm, sa, ph, iu = self.operand(b)
            self.emit('I(G_MSU, %s, %d, 0)' % (sm, sa), reads=[ph], uses=self.use_of(iu))

    def jlt(self, a, b, label):
        self.ensure_acc(a)
        sm, sa, ph, iu = self.operand(b)
        self.emit('I(G_SUB, %s, %d, 0)' % (sm, sa), reads=[ph], uses=self.use_of(iu))
        self.emit('JMP(C_LT, 0, "%s")' % label)
        self.acc = None


def generate():
    g = Gen()
    nodes = build(OPS)
    preds = deps(nodes)
    g.lines.append('    L("sph"),')
    g.emit('SETX(0, %d)' % NB)
    g.setx[0] = g.pos - 1
    g.emit('SETX(1, %d)' % CB)
    g.setx[1] = g.pos - 1
    remaining = set(range(len(nodes)))
    done = set()

    def ready(k):
        return preds[k] <= done

    # the height of each node: the longest chain of operations after it (the critical ones first)
    succ = [set() for _ in nodes]
    for k in range(len(nodes)):
        for p2 in preds[k]:
            succ[p2].add(k)
    height = [0] * len(nodes)
    for k in reversed(range(len(nodes))):
        height[k] = 1 + max([height[s2] for s2 in succ[k]] or [0])

    def pick_alu(cands):
        # the tallest whose RF words are all settled (no NOP), else the tallest
        cands = sorted(cands, key=lambda k: (-height[k], k))
        for k in cands:
            if g.safe(nodes[k]['reads']):
                return k
        return cands[0]

    def emit_alu(k):
        n = nodes[k]
        g.lines.append('    /* %s %s %s %s */' % (n['dst'], '=', n['a'], n['op'] + ' ' + n['b']))
        g.alu(n['op'], n['dst'], n['a'], n['b'], clamp=n['clamp'])
        done.add(k); remaining.discard(k)

    def fill(until):
        while g.pos < until:
            cands = [k for k in sorted(remaining) if nodes[k]['kind'] == 'alu' and ready(k)]
            if not cands:
                return
            emit_alu(pick_alu(cands))

    def do_chain(k):
        n = nodes[k]
        g.lines.append('    /* product %s = %s */' % (n['dst'], ' '.join(n['reads'])))
        a1, b1 = n['start']
        g.mul(a1, b1)
        t_mul = g.pos - 1
        fill(t_mul + 5)
        if n['cons'] is not None:
            kind, a2, b2 = n['cons']
            g.consumer(kind, a2, b2)
            t_c = g.pos - 1
            fill(max(t_mul + 5, t_c + 6))
        g.store_p(n['dst'], n['sh'])
        done.add(k); remaining.discard(k)

    while remaining:
        rdy = [k for k in sorted(remaining) if ready(k)]
        chains = [k for k in rdy if nodes[k]['kind'] == 'chain']
        if chains:
            do_chain(max(chains, key=lambda k: (height[k], -k)))
            continue
        alus = [k for k in rdy if nodes[k]['kind'] == 'alu']
        if alus:
            emit_alu(pick_alu(alus))
            continue
        jls = [k for k in rdy if nodes[k]['kind'] == 'jlt']
        if jls:
            k = jls[0]
            n = nodes[k]
            g.lines.append('    /* jump if %s < %s to %s */' % (n['a'], n['b'], n['label']))
            g.jlt(n['a'], n['b'], n['label'])
            done.add(k); remaining.discard(k)
            continue
        raise SystemExit('the schedule is stuck with %d operations left' % len(remaining))
    # fall through: wholly on it (2); the jumps land on the two others (1 across, 0 off)
    g.emit('OUT(O_F, S_XB, %d)' % CONSTS.index('cTWO'), reads=[CB + CONSTS.index('cTWO')], uses=[1])
    g.emit('I(G_DONE, 0, 0, 0)')
    g.lines.append('    L("sph_a"),')
    g.emit('OUT(O_F, S_RF, K1)', reads=[1])
    g.emit('I(G_DONE, 0, 0, 0)')
    g.lines.append('    L("sph_o"),')
    g.emit('OUT(O_F, S_RF, K0)', reads=[0])
    g.emit('I(G_DONE, 0, 0, 0)')
    return g


if __name__ == '__main__':
    g = generate()
    open(sys.argv[1], 'w').write('\n'.join(g.lines) + '\n')
    print('instructions %d (NOPs %d)' % (g.pos, g.nops))
