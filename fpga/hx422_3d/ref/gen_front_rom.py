# gen_front_rom.py -- the front end's built-in test frame (fpga/hx422_lean/hx_3d_front.v's ROM) from a walk vector
# (r3d_walkdump's: the frame's S, W, C, O and M lines). The bytes, little-endian:
#   0..2 alt8 (24 signed)   3..14 R0 R1 R2 W0 W1 W2 (16 each)   15..17 ux8, 18..20 uz8 (24 signed each)
#   21..30 gx gz far cx cz (16 signed each)   31..32 loop16   33 d16   34..35 h1 (16 signed)   36..38 img_base (24)
#   44..187 the frame's 24 constants (48 each)   188..189 the expected map checksum (16)
# The checksum: over the map bytes in order, ck = rotl16(ck, 1) ^ byte (the front computes the same).
#   python gen_front_rom.py walk.vec front_rom.hex [img_base=0]
# Public domain (CC0). No warranty.
import sys


def le(v, n):
    v &= (1 << (8 * n)) - 1
    return [(v >> (8 * i)) & 255 for i in range(n)]


def main():
    vec, out = sys.argv[1], sys.argv[2]
    img_base = int(sys.argv[3]) if len(sys.argv) > 3 else 0
    S = W = O = None
    C = []
    M = []
    for line in open(vec):
        t = line.split()
        if not t:
            continue
        if t[0] == 'C':
            C = [int(x) for x in t[1:25]]
        elif t[0] == 'S':
            S = [int(x) for x in t[1:10]]
        elif t[0] == 'W':
            W = [int(x) for x in t[1:9]]
        elif t[0] == 'O':
            O = [int(x) for x in t[1:5]]
        elif t[0] == 'M':
            M.append(int(t[1]))
    assert S and W and O and len(C) == 24 and len(M) == O[2] * O[3], 'the vector is incomplete'
    alt8, r0, r1, r2, w0, w1, w2, ux8, uz8 = S
    gx, gz, far, cx, cz, loop16, d16, h1 = W
    ck = 0
    for m in M:
        ck = ((ck << 1) | (ck >> 15)) & 0xFFFF
        ck ^= m
    b = []
    b += le(alt8, 3)
    for v in (r0, r1, r2, w0, w1, w2):
        b += le(v, 2)
    b += le(ux8, 3) + le(uz8, 3)
    for v in (gx, gz, far, cx, cz):
        b += le(v, 2)
    b += le(loop16, 2) + le(d16, 1) + le(h1, 2) + le(img_base, 3)
    assert len(b) == 39
    b += [0] * (44 - len(b))
    for c in C:
        b += le(c, 6)
    assert len(b) == 188
    b += le(ck, 2)
    assert len(b) == 190
    b += [0] * (256 - len(b))
    with open(out, 'w') as f:
        for x in b:
            f.write('%02x\n' % x)
    print('front ROM: %d bytes of the frame, checksum %04x over %d map bytes (vw %d vh %d)' % (190, ck, len(M), O[2], O[3]))


if __name__ == '__main__':
    main()
