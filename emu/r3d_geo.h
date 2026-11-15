/* ============================================================
 *  r3d_geo.h -- the 3D core's geometry engine (docs/3d-core.md, step 3b):
 *  a small microcoded machine that does the front end (a triangle() call's
 *  near-plane clip, projection and setup; later the transform and the
 *  terrain) in place of fixed-function logic, which didn't fit. Its
 *  instruction set, a simulator that is the specification for
 *  hx_3d_geo.v, the call reader's part (hx_3d_rast.v: the cache's tags),
 *  and the program. r3d_geocheck runs the program on every call of the
 *  model's frames and of random scenes and requires exactly the triangles
 *  r3v_tris (r3d_back.h) sets up, and writes the microcode and the register
 *  file's constants for the RTL.
 *
 *  The machine: a 48-bit accumulator (ACC), a register file of 512 x 48
 *  (RF: words 0-127 the constants, the frame's, the band's and the call's
 *  values and the program's scratch; 128-511 the cache of projected
 *  corners), a 40 x 28 multiplier with a 70-bit result (P, five clocks),
 *  recip30, and three 9-bit index registers (XA, XB, XQ) for addressing a
 *  vertex or a corner. An instruction (36 bits) reads one operand S (RF,
 *  indexed or not, or P), does one thing with ACC, shifts the result right by
 *  a fixed amount if asked, and may write the new ACC to the RF:
 *    [35:31] op  [30:29] smode (0 RF[sa], 1 RF[sa + XA], 2 RF[sa + XB], 3 P;
 *    0 with imm[11] set, outside jumps and SETX/LDX: RF[sa + XQ], S_XQ)
 *    [28:22] sa  [21] wen  [20:19] dmode (0 da, 1 + XA, 2 + XB, 3 + XQ)
 *    [18:12] da  [11:0] imm (a shift's index, a jump's condition and
 *    target (its tenth bit da's first: 1,024 words), an output field, an
 *    index's choice and value)
 *  ops: NOP, LD (ACC = S), ADD, SUB (ACC - S), RSB (S - ACC), MIN, MAX,
 *  MUL (P = ACC[39:0] x S[27:0], signed), RCP (ACC = recip30(ACC)), J
 *  (cond: always, ACC < 0, >= 0, == 0, != 0, ACC bit sa set, clear), CALL
 *  and RET (one link), OUT (an output field = S), OUTA (= ACC), RAST (the
 *  set-up triangle to the raster; waits), DONE (the call is done), SETX
 *  (an index = imm[8:0]; imm[10:9] which: XA, XB, XQ), INCQ (XQ += 8),
 *  LDX (an index = ACC[8:0]). LD takes imm[2:0] as a right shift of the
 *  result: 0, 4, 6, 8, 14, 16, 30.
 *
 *  The cache (step 3b's second part): a scene's corners are numbered
 *  (R3V2); the reader keeps 64 tags (a vertex number, valid, in front), the
 *  number mod 64. Per call and corner k it writes W_k (the call's w), H_k
 *  (1: a hit, the entry's projection is good), F_k (in front: cz >= ZNEAR)
 *  and B_k, the corner's six words: the cache entry 128 + 6 e (cx, cy, cz,
 *  x, y, iz) or, if an earlier corner of the call has the entry, the
 *  call's own slot P_k. On a miss it reads the vertex (9 bytes) into those
 *  words and takes the tag. The program projects a corner in front only on
 *  a miss, and writes x, y, iz back into its words. A band's tags start
 *  empty (the geometry comes again each band).
 *
 *  Corners in place (2026-11-09): a call with all three corners in front
 *  (no cut) points XQ, XA, XB at their words and setup() reads them there:
 *  a hit costs its flag and a taken jump, nothing copied. A cut call builds
 *  its polygon in the Q slots, each laid out as a corner's words (cz, x, y,
 *  iz at +2..+5, its w at +6), and copies the w of the three set up into
 *  W0, W0 + 3, W0 + 6, where setup() reads w. Forest route: 219 -> 177
 *  engine clocks a call-band (r3d_pipe).
 *
 *  The pipeline (hx_3d_geo.v): the microcode word, the operand's RF word
 *  (registered), execute; the RF write lands a clock after execute; a taken
 *  jump costs two clocks. Rules the program keeps (the simulator checks): an
 *  instruction doesn't read an RF word any of the three before it wrote; nor
 *  index by XA/XB/XQ in its operand within two after the SETX, LDX or INCQ
 *  that set it (a taken jump clears both); only LD shifts; one product in flight (P
 *  read before the next MUL); S isn't P for MUL; a jump doesn't write. (Each
 *  rule bought 96 MHz: the first builds missed by 5.9 ns and 0.26 ns.)
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef R3D_GEO_H
#define R3D_GEO_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "r3d_back.h"

enum { G_NOP, G_LD, G_ADD, G_SUB, G_RSB, G_MIN, G_MAX, G_MUL, G_RCP, G_J, G_CALL, G_RET, G_OUT, G_OUTA,
       G_RAST, G_DONE, G_SETX, G_INCQ, G_LDX, G_MSU };
enum { C_AL, C_LT, C_GE, C_EQ, C_NE, C_BS, C_BC };                 /* jump conditions */
enum { S_RF, S_XA, S_XB, S_P, S_XQ };                              /* operand modes (S_XQ: S_RF with imm[11], RF[sa + XQ]) */
enum { D_RF, D_XA, D_XB, D_XQ };                                   /* write modes */
static const int G_SH[8] = { 0, 4, 6, 8, 14, 16, 30, 0 };         /* imm[2:0]: the result's shift */
enum { SH0, SH4, SH6, SH8, SH14, SH16, SH30 };
/* output fields (the raster's triangle registers) */
/* (planes in the raster, 2026-11-09: the corners' iz and w and rD go out; the raster works out the Z and blend
   planes' slopes on its own multiplier, g_planes below, where the engine used to) */
enum { O_PX0, O_PX1, O_PY0, O_PY1, O_VX0, O_VY0, O_VX1, O_VY1, O_VX2, O_VY2, O_IZ0, O_IZ1, O_IZ2, O_MW0, O_MW1,
       O_MW2, O_S, O_MM2, O_F, O_A, O_PAT, O_FLAGS, O_AP, O_RD, O_NF };

/* ---- the register file ---- */
#define G_RFN   512
#define G_CACHE 128                                 /* the cache's entries: 128 + 6 e, e = 0..63 */
enum {
    K0, K1, K4, K7, K8, K16, K48, K191, K239, K256, K1536, K1920, K4096, K65535, K65536, KG, KGN, KS, KSN,   /* constants */
    F16 = 19, HAZEK, Y0, Y31,                       /* the frame's (the header) and the band's */
    FLAGS = 23, MM2, FF, SS, AA, PAT,               /* the call's (the reader) */
    W0 = 29,                                        /* corner k: W0 + 3 k: w, hit, in front */
    TW = 38,                                        /* a cut's point: w, hit (always 0) */
    B0 = 40, B1, B2,                                /* corner k's words (the reader) */
    WA = 43, WB,                                    /* a cut's ends' w */
    P0 = 45,                                        /* the call's own slots, 6 words a corner (45-62) */
    TV = 63,                                        /* a cut's point (63-68): cx, cy, cz, x, y, iz */
    RT = 69, FR, T16, HOLD, DX1, DY1, DX2, DY2, DZ1, DZ2, DW1, DW2, RD, NA, NB, QA, QB, NQ, MNX, MXX, MNY, MXY,
    TPX0, TPX1, TPY0, TPY1, DD,                     /* (69-95) */
    Q0 = 96,                                        /* the corners, 8 apart: x, y, iz, w, cz */
    /* a scaled stamp's (below): constants and the frame's in the Q slots' unused words; its master's constants
       (the reader, from the masters' table) where a cut's point goes */
    K32768 = Q0, K255 = Q0 + 1, F16X = Q0 + 7, KN32768 = Q0 + 8,
    YLO = Q0 + 9, YHI = Q0 + 15,                    /* the band's (the reader): 16 Y0 + 8, 16 Y31 + 9: a triangle's rows against them */
    SKH = TV, SKW, SACQ, SMW, SROWS
};
static const int64_t G_KVAL[19] = { 0, 1, 4, 7, 8, 16, 48, 191, 239, 256, 1536, 1920, 4096, 65535, 65536,
                                    262144, -262144, 524288, -524288 };

/* ---- the program, as an assembler table: labels by name ---- */
typedef struct { const char *lab; int op, sm, sa, wen, dm, da, imm; const char *to; int cond; } g_src;
#define L(n)                 { n, -1, 0, 0, 0, 0, 0, 0, 0, 0 }
#define I(op, sm, sa, imm)   { 0, op, sm, sa, 0, 0, 0, imm, 0, 0 }
#define W(op, sm, sa, imm, dm, da) { 0, op, sm, sa, 1, dm, da, imm, 0, 0 }
#define JMP(c, sa, to)       { 0, G_J, 0, sa, 0, 0, 0, 0, to, c }
#define CALLL(to)            { 0, G_CALL, 0, 0, 0, 0, 0, 0, to, 0 }
/* (shorthands) */
#define LD(sm, sa)           I(G_LD, sm, sa, 0)
#define OUT(f, sm, sa)       I(G_OUT, sm, sa, f)
#define SETX(which, v)       I(G_SETX, 0, 0, ((which) << 9) | (v))
#define LDX(which)           I(G_LDX, 0, 0, (which) << 9)
#define NOP                  I(G_NOP, 0, 0, 0)

/* ---- the tree walk's sphere (hx_3d_walk.v; emu/r3d_front.h's r3f_sphere): the second engine's program
   (emu/r3d_ge2.h, checked by r3d_ge2sph) in this machine's instructions (fpga/hx422_3d/ref/gen_sph.py): the
   node's seven words at SPH_NB + nX.. (XA), the frame's constants at SPH_CB + cCX.. (XB), its state out as
   the field O_F (18), its temporaries in the register file from SPH_NB (the cache's words, which each band
   clears the tags of). The program is the last of g_prog, "sph" its entry ---- */
#define SPH_NB 128
#define SPH_CB 448
enum { nX0, nX1, nZ0, nZ1, nLO, nHI, nMRG, nST, nDX0, nDX1, nDZ0, nDZ1, nNX, nNZ, nS0, nS1, nS2, nS3, nQX, nQZ, nD2F, nD2N, nTF, nTN, nYLO, nYHI, nT1, nT2, nT3, nT4, nT5, nT6, nT7, nMX, nMZ, nMY, nEX, nEZ, nE, nEH, nRA, nBIG, nSM, nR, nVX, nZ1R, nVY, nVZ, nA, nB, nC, nD, nR1, nR2, nU, nW, nP, nQ, nO0, nO1, nO2, nO3, nO4, nI0, nI1, nI2, nI3, nI4 };
enum { cCX, cCZ, cCY, cHS, cSY, cCYAW, cSP, cCP, cCURV, cFALL, cFR2, cF, c121, c97, cS121, cS97, cK1, cNK1, cK2, cNK2, cZN, c92682, c27146, cTWO };

static const g_src g_prog[] = {
    /* ---- a call: the corners in front counted; all three (no near-plane cut): the fast path, its
       corners addressed where they are (a cache entry or the call's own slot: XQ, XA, XB for setup),
       a miss projected in place; one or two: the slow path, the polygon built in the Q slots (each
       laid out as an entry: cz, x, y, iz at +2..+5, its w at +6) and set up as one or two triangles.
       setup() reads each corner's x, y, iz, cz at +3, +4, +5, +2 from XQ, XA, XB and their w from W0,
       W0 + 3, W0 + 6 (the call's own, or copied there by the slow path) ---- */
    L("entry"),
    SETX(2, Q0),
    LD(S_RF, W0 + 2), I(G_ADD, S_RF, W0 + 5, 0), W(G_ADD, S_RF, W0 + 8, 0, D_RF, NQ),   /* the corners in front */
    JMP(C_EQ, 0, "done"),                                                    /* all behind */
    JMP(C_BC, 0, "slow"), JMP(C_BC, 1, "slow"),                              /* 2 or 1 in front */
    /* (the projection: the corner's words at XA, cx, cy, cz read; x, y, iz written at +3, +4, +5) */
#define PROJXY                                                                                   \
    LD(S_XA, 2),                                                                                 \
    W(G_RCP, 0, 0, 0, D_RF, RT),                                             /* r = recip30(cz) */ \
    I(G_MUL, S_RF, F16, 0),                                                                      \
    W(G_LD, S_P, 0, SH0, D_RF, FR),                                          /* f16 r */         \
    I(G_MUL, S_XA, 0, 0),                                                                        \
    I(G_LD, S_P, 0, SH30), I(G_ADD, S_RF, K1920, 0), I(G_MAX, S_RF, KSN, 0), W(G_MIN, S_RF, KS, 0, D_XA, 3),   \
    LD(S_RF, FR), I(G_MUL, S_XA, 1, 0),                                                          \
    I(G_LD, S_P, 0, SH30), I(G_RSB, S_RF, K1536, 0), I(G_MAX, S_RF, KSN, 0), W(G_MIN, S_RF, KS, 0, D_XA, 4)
#define PROJECT                                                                                  \
    PROJXY,                                                                                      \
    I(G_LD, S_RF, RT, SH6), I(G_MAX, S_RF, K1, 0), W(G_MIN, S_RF, K65535, 0, D_XA, 5)              /* iz */
    /* the fast path's corner u: a hit has its projection already; a miss is projected into its words */
#define FAST(u, h, mlab)                                                                          \
    LD(S_RF, W0 + 3 * (u) + 1), JMP(C_NE, 0, h),                                                 \
    L(mlab),                                                                                     \
    LD(S_RF, B0 + (u)), LDX(0), NOP, NOP,                                                        \
    PROJECT,                                                                                     \
    L(h)
    FAST(0, "f0", "fm0"),
    FAST(1, "f1", "fm1"),
    FAST(2, "f2", "fm2"),
    LD(S_RF, B0), LDX(2), LD(S_RF, B1), LDX(0), LD(S_RF, B2), LDX(1), CALLL("setup"),
    L("done"),
    I(G_DONE, 0, 0, 0),

    /* ---- the slow path: corner u, then the edge u -> w. u in front: projected in place if a miss, then
       its cz, x, y, iz and w into Q slot XQ. The edge across the near plane: cut (a in front: XA, b: XB)
       ---- */
#define QPUT(wsrc_sm, wsrc_sa)                                                                    \
    W(G_LD, S_XA, 2, 0, D_XQ, 2), W(G_LD, S_XA, 3, 0, D_XQ, 3), W(G_LD, S_XA, 4, 0, D_XQ, 4),   \
    W(G_LD, S_XA, 5, 0, D_XQ, 5), W(G_LD, wsrc_sm, wsrc_sa, 0, D_XQ, 6), I(G_INCQ, 0, 0, 0)
#define CORNER(u, w, ub, nx, mu, du)                                                             \
    LD(S_RF, W0 + 3 * (u) + 2), JMP(C_EQ, 0, ub),                                                \
    LD(S_RF, B0 + (u)), LDX(0),                                                                  \
    LD(S_RF, W0 + 3 * (u) + 1), JMP(C_NE, 0, du),                                                \
    L(mu),                                                                                       \
    PROJECT,                                                                                     \
    L(du),                                                                                       \
    QPUT(S_RF, W0 + 3 * (u)),                                                                    \
    LD(S_RF, W0 + 3 * (w) + 2), JMP(C_NE, 0, nx),                                                \
    W(G_LD, S_RF, W0 + 3 * (u), 0, D_RF, WA), W(G_LD, S_RF, W0 + 3 * (w), 0, D_RF, WB),          \
    LD(S_RF, B0 + (w)), LDX(1), CALLL("cut"),                                                    \
    JMP(C_AL, 0, nx),                                                                            \
    L(ub),                                                                                       \
    LD(S_RF, W0 + 3 * (w) + 2), JMP(C_EQ, 0, nx),                                                \
    W(G_LD, S_RF, W0 + 3 * (w), 0, D_RF, WA), W(G_LD, S_RF, W0 + 3 * (u), 0, D_RF, WB),          \
    LD(S_RF, B0 + (w)), LDX(0), LD(S_RF, B0 + (u)), LDX(1), CALLL("cut")
    L("slow"),
    CORNER(0, 1, "c0b", "c1", "m0", "d0"),
    L("c1"),
    CORNER(1, 2, "c1b", "c2", "m1", "d1"),
    L("c2"),
    CORNER(2, 0, "c2b", "c3", "m2", "d2"),
    L("c3"),
    /* the polygon's first three corners, their w where setup reads them */
    W(G_LD, S_RF, Q0 + 6, 0, D_RF, W0), W(G_LD, S_RF, Q0 + 14, 0, D_RF, W0 + 3), W(G_LD, S_RF, Q0 + 22, 0, D_RF, W0 + 6),
    SETX(2, Q0), SETX(0, Q0 + 8), SETX(1, Q0 + 16), CALLL("setup"),
    LD(S_RF, NQ), I(G_SUB, S_RF, K1, 0), I(G_SUB, S_RF, K1, 0), JMP(C_NE, 0, "sdone"),   /* two in front: four corners */
    W(G_LD, S_RF, Q0 + 22, 0, D_RF, W0 + 3), W(G_LD, S_RF, Q0 + 30, 0, D_RF, W0 + 6),
    SETX(0, Q0 + 16), SETX(1, Q0 + 24), CALLL("setup"),
    L("sdone"),
    I(G_DONE, 0, 0, 0),

    /* ---- project() for a cut's point: at XA (TV), its w at XB (TW), into Q slot XQ ---- */
    L("proj"),
    PROJECT,
    QPUT(S_XB, 0),
    I(G_RET, 0, 0, 0),

    /* ---- cut(): the edge from XA (in front) to XB (behind), their w in WA, WB, at ZNEAR, into TV and
       TW, then projected ---- */
    L("cut"),
    LD(S_XA, 2), W(G_SUB, S_RF, K256, 0, D_RF, T16),                         /* a.cz - ZNEAR */
    LD(S_XA, 2), I(G_SUB, S_XB, 2, 0), I(G_RCP, 0, 0, 0),                    /* recip30(a.cz - b.cz) */
    I(G_MUL, S_RF, T16, 0),
    /* (while it multiplies) b - a for x, y, w */
    LD(S_XB, 0), W(G_SUB, S_XA, 0, 0, D_RF, TV + 0),
    LD(S_XB, 1), W(G_SUB, S_XA, 1, 0, D_RF, TV + 1),
    LD(S_RF, WB), W(G_SUB, S_RF, WA, 0, D_RF, TW),
    I(G_LD, S_P, 0, SH14), W(G_MIN, S_RF, K65536, 0, D_RF, T16),             /* t16, kept in ACC */
    I(G_MUL, S_RF, TV + 0, 0),
    I(G_LD, S_P, 0, SH16), W(G_ADD, S_XA, 0, 0, D_RF, TV + 0),
    LD(S_RF, T16), I(G_MUL, S_RF, TV + 1, 0),
    I(G_LD, S_P, 0, SH16), W(G_ADD, S_XA, 1, 0, D_RF, TV + 1),
    LD(S_RF, T16), I(G_MUL, S_RF, TW, 0),
    I(G_LD, S_P, 0, SH16), W(G_ADD, S_RF, WA, 0, D_RF, TW),
    W(G_LD, S_RF, K256, 0, D_RF, TV + 2),
    SETX(0, TV), SETX(1, TW),
    JMP(C_AL, 0, "proj"),                                                    /* (its RET is the cut's) */

    /* ---- setup(): corners XQ, XA, XB (x, y, iz, cz at +3, +4, +5, +2), their w in W0, W0 + 3, W0 + 6;
       culled, or out to the raster ---- */
    L("setup"),
    /* out of the band's rows first (most of a band's calls: its tiles reach further than it): the rows' bounds
       against the band's, in 16ths (the pixel bounds below, (MNY + 7) >> 4 and (MXY - 8) >> 4, against Y31 and Y0) */
    LD(S_XQ, 4), I(G_MIN, S_XA, 4, 0), W(G_MIN, S_XB, 4, 0, D_RF, MNY), I(G_SUB, S_RF, YHI, 0), JMP(C_GE, 0, "pdone"),
    LD(S_XQ, 4), I(G_MAX, S_XA, 4, 0), W(G_MAX, S_XB, 4, 0, D_RF, MXY), I(G_SUB, S_RF, YLO, 0), JMP(C_LT, 0, "pdone"),
    /* facing away or a sliver (D, from x and y) */
    LD(S_XB, 4), W(G_SUB, S_XQ, 4, 0, D_RF, DY2),
    LD(S_XB, 3), W(G_SUB, S_XQ, 3, 0, D_RF, DX2),
    LD(S_XA, 4), W(G_SUB, S_XQ, 4, 0, D_RF, DY1),
    LD(S_XA, 3), W(G_SUB, S_XQ, 3, 0, D_RF, DX1),
    I(G_MUL, S_RF, DY2, 0), LD(S_RF, DX2), I(G_MSU, S_RF, DY1, 0),           /* (ACC is DX1) */
    W(G_LD, S_P, 0, 0, D_RF, DD),
    I(G_SUB, S_RF, K16, 0), JMP(C_LT, 0, "pdone"),
    L("s_bnd"),                                                              /* the bounds */
    LD(S_XQ, 3), I(G_MIN, S_XA, 3, 0), W(G_MIN, S_XB, 3, 0, D_RF, MNX),
    LD(S_XQ, 3), I(G_MAX, S_XA, 3, 0), W(G_MAX, S_XB, 3, 0, D_RF, MXX),
    L("s_guard"),                                                            /* the guard band */
    LD(S_RF, MNX), I(G_SUB, S_RF, KGN, 0), JMP(C_LT, 0, "pdone"),
    LD(S_RF, KG), I(G_SUB, S_RF, MXX, 0), JMP(C_LT, 0, "pdone"),
    LD(S_RF, MNY), I(G_SUB, S_RF, KGN, 0), JMP(C_LT, 0, "pdone"),
    LD(S_RF, KG), I(G_SUB, S_RF, MXY, 0), JMP(C_LT, 0, "pdone"),
    L("s_box"),                                                              /* the pixel bounds: off the screen? */
    LD(S_RF, MNX), W(G_ADD, S_RF, K7, 0, D_RF, TPX0),       /* (only LD shifts: the sums first) */
    LD(S_RF, MXX), W(G_SUB, S_RF, K8, 0, D_RF, TPX1),
    LD(S_RF, MNY), W(G_ADD, S_RF, K7, 0, D_RF, TPY0),
    LD(S_RF, MXY), W(G_SUB, S_RF, K8, 0, D_RF, TPY1),
    I(G_LD, S_RF, TPX0, SH4), W(G_MAX, S_RF, K0, 0, D_RF, TPX0),
    I(G_LD, S_RF, TPX1, SH4), W(G_MIN, S_RF, K239, 0, D_RF, TPX1),
    I(G_LD, S_RF, TPY0, SH4), W(G_MAX, S_RF, K0, 0, D_RF, TPY0),
    I(G_LD, S_RF, TPY1, SH4), W(G_MIN, S_RF, K191, 0, D_RF, TPY1),
    LD(S_RF, TPX1), I(G_SUB, S_RF, TPX0, 0), JMP(C_LT, 0, "pdone"),
    LD(S_RF, TPY1), I(G_SUB, S_RF, TPY0, 0), JMP(C_LT, 0, "pdone"),
    L("s_out"),                                                              /* the triangle out: bounds, corners, rD (the raster works out the planes) */
    LD(S_RF, DD), W(G_RCP, 0, 0, 0, D_RF, RD),
    OUT(O_PX0, S_RF, TPX0), OUT(O_PX1, S_RF, TPX1), OUT(O_PY0, S_RF, TPY0), OUT(O_PY1, S_RF, TPY1),
    OUT(O_VX0, S_XQ, 3), OUT(O_VY0, S_XQ, 4), OUT(O_VX1, S_XA, 3), OUT(O_VY1, S_XA, 4),
    OUT(O_VX2, S_XB, 3), OUT(O_VY2, S_XB, 4), OUT(O_IZ0, S_XQ, 5), OUT(O_IZ1, S_XA, 5), OUT(O_IZ2, S_XB, 5),
    OUT(O_RD, S_RF, RD),
    L("s_plane"),                                                            /* the blend plane (mwplane), or the opacity's (a corner's al < 4096), or none */
    LD(S_RF, FLAGS), JMP(C_BS, 5, "pmw"),
    LD(S_RF, W0), I(G_MIN, S_RF, W0 + 3, 0), I(G_MIN, S_RF, W0 + 6, 0), I(G_SUB, S_RF, K4096, 0),
    JMP(C_GE, 0, "nopl"),
    OUT(O_AP, S_RF, K1), JMP(C_AL, 0, "plane"),
    L("pmw"),
    OUT(O_AP, S_RF, K0),
    L("plane"),
    OUT(O_MW0, S_RF, W0), OUT(O_MW1, S_RF, W0 + 3), OUT(O_MW2, S_RF, W0 + 6),
    JMP(C_AL, 0, "haze"),
    L("nopl"),
    OUT(O_AP, S_RF, K0), OUT(O_MW0, S_RF, K0), OUT(O_MW1, S_RF, K0), OUT(O_MW2, S_RF, K0),
    L("s_light"),                                                            /* the light and the haze (the corners' depths), to the raster */
    L("haze"),
    LD(S_RF, FLAGS), JMP(C_BS, 6, "nohz"),
    LD(S_XQ, 2), I(G_ADD, S_XA, 2, 0), W(G_ADD, S_XB, 2, 0, D_RF, HOLD),
    NOP, NOP, NOP, I(G_LD, S_RF, HOLD, SH8), I(G_MUL, S_RF, HAZEK, 0),
    I(G_LD, S_P, 0, SH8), I(G_ADD, S_RF, SS, 0), JMP(C_AL, 0, "lt"),
    L("nohz"),
    LD(S_RF, SS),
    L("lt"),
    I(G_MIN, S_RF, K48, 0), I(G_OUTA, 0, 0, O_S),
    OUT(O_MM2, S_RF, MM2), OUT(O_F, S_RF, FF), OUT(O_A, S_RF, AA), OUT(O_PAT, S_RF, PAT), OUT(O_FLAGS, S_RF, FLAGS),
    I(G_RAST, 0, 0, 0),
    L("pdone"),
    I(G_RET, 0, 0, 0),

    /* ---- a scaled stamp's record (r3d_back.h: r3v_stamp is the rule): the reader starts the program here for a
       record with bit 7 of its flags. Its three points in the call's own slots (P0: the tip; P0 + 6: 0, 0 and
       the crown's depth; P0 + 12: the trunk's foot), SS its crown's height, AA its half width, FF its quarter
       and trunk bit, its lights in W0, W0 + 1, W0 + 3, W0 + 4 and the trunk's in W0 + 6, its master's constants
       in SKH.. . Out to the raster: its box (PX0..PY1), its corner (VX0, VY0), its trunk's columns and last row
       (VX1, VX2, VY1), the texel steps (VY2 across, RD down), its depth (IZ0), its rows (IZ1), its lights (MW0-2,
       S; the trunk's A) and the haze to add to them (PAT: the raster's adder), its master (MM2), FF and the
       flags. Out of the band's rows: nothing, and that found first (the tip's row, then its rows). A master's
       tip is in its first row (R3M_TRQ 0: the reader's table has no other) ---- */
    L("stamp"),
    LD(S_RF, P0 + 2), W(G_RCP, 0, 0, 0, D_RF, RT),                           /* the tip: r = recip30(cz) */
    I(G_MUL, S_RF, F16, 0),
    LD(S_RF, P0 + 8), W(G_RCP, 0, 0, 0, D_RF, RD),                           /* (while it multiplies) recip30(the crown's depth) */
    W(G_LD, S_P, 0, SH0, D_RF, FR),
    I(G_MUL, S_RF, P0 + 1, 0),                                               /* its y */
    OUT(O_MM2, S_RF, MM2), OUT(O_F, S_RF, FF), OUT(O_FLAGS, S_RF, FLAGS),
    I(G_LD, S_RF, RD, SH6), I(G_MAX, S_RF, K1, 0), I(G_MIN, S_RF, K65535, 0), I(G_OUTA, 0, 0, O_IZ0),   /* the stamp's depth */
    I(G_LD, S_P, 0, SH30), I(G_RSB, S_RF, K1536, 0), I(G_MAX, S_RF, KSN, 0), I(G_MIN, S_RF, KS, 0),
    W(G_ADD, S_RF, K8, 0, D_RF, MNY),
    LD(S_RF, FR), I(G_MUL, S_RF, P0, 0),                                     /* its x */
    LD(S_RF, P0 + 8), I(G_ADD, S_RF, P0 + 8, 0), W(G_ADD, S_RF, P0 + 8, 0, D_RF, HOLD),   /* (3 x the depth, for the haze) */
    W(G_LD, S_RF, MNY, SH4, D_RF, QA),                                       /* the stamp's first row (a master's tip is in its first) */
    I(G_RSB, S_RF, Y31, 0), JMP(C_LT, 0, "st_done"),                         /* under the band */
    I(G_LD, S_P, 0, SH30), I(G_ADD, S_RF, K1920, 0), I(G_MAX, S_RF, KSN, 0), W(G_MIN, S_RF, KS, 0, D_RF, P0 + 3),
    LD(S_RF, RD), I(G_MUL, S_RF, F16X, 0),                                   /* pixels a cell, 16ths */
    OUT(O_MW0, S_RF, W0), OUT(O_MW1, S_RF, W0 + 1), OUT(O_MW2, S_RF, W0 + 3), OUT(O_S, S_RF, W0 + 4), OUT(O_A, S_RF, W0 + 6),   /* its lights (the raster adds the haze) */
    W(G_LD, S_P, 0, SH30, D_RF, T16),
    I(G_MUL, S_RF, SS, 0),
    W(G_LD, S_RF, P0 + 3, SH4, D_RF, TPY0),                                  /* the tip's column */
    OUT(O_VY0, S_RF, QA),
    SETX(0, P0 + 12),
    LD(S_P, 0), I(G_MUL, S_RF, SKH, 0),
    I(G_LD, S_P, 0, SH8), W(G_ADD, S_RF, K32768, 0, D_RF, DY1),
    LD(S_RF, T16), I(G_MUL, S_RF, AA, 0), NOP,
    I(G_LD, S_RF, DY1, SH16), W(G_MIN, S_RF, K255, 0, D_RF, DY2),            /* its rows */
    I(G_SUB, S_RF, K1, 0), JMP(C_LT, 0, "st_done"),
    W(G_LD, S_P, 0, SH0, D_RF, DX1),
    LD(S_RF, QA), I(G_ADD, S_RF, DY2, 0), W(G_SUB, S_RF, K1, 0, D_RF, NB),   /* its last row (the crown's) */
    LD(S_RF, FF), JMP(C_BC, 2, "st_nt"),                                     /* the trunk: its bit, a crown of 5 rows, its foot in front */
    LD(S_RF, DY2), I(G_SUB, S_RF, K4, 0), I(G_SUB, S_RF, K1, 0), JMP(C_LT, 0, "st_nt"),
    LD(S_RF, P0 + 14), I(G_SUB, S_RF, K256, 0), JMP(C_LT, 0, "st_nt"),
    PROJXY,
    LD(S_RF, FR), I(G_MUL, S_RF, K48, 0),                                    /* its half width: 48 f16 r >> 30 */
    W(G_LD, S_P, 0, SH30, D_RF, DZ1),
    I(G_RSB, S_RF, P0 + 15, 0), W(G_ADD, S_RF, K8, 0, D_RF, TPX0),           /* x - hw + 8 */
    LD(S_RF, P0 + 16), W(G_SUB, S_RF, K8, 0, D_RF, TPY1),
    LD(S_RF, P0 + 15), I(G_ADD, S_RF, DZ1, 0), W(G_SUB, S_RF, K8, 0, D_RF, TPX1),   /* x + hw - 8 */
    I(G_LD, S_RF, TPY1, SH4), I(G_OUTA, 0, 0, O_VY1), W(G_MAX, S_RF, NB, 0, D_RF, NB),   /* its last row; the stamp's */
    W(G_LD, S_RF, TPX1, SH4, D_RF, TPX1), W(G_LD, S_RF, TPX0, SH4, D_RF, TPX0),
    NOP, NOP,
    I(G_RSB, S_RF, TPX1, 0), JMP(C_GE, 0, "st_px"),
    W(G_LD, S_RF, P0 + 15, SH4, D_RF, TPX0), W(G_ADD, S_RF, K0, 0, D_RF, TPX1),   /* narrower than a pixel: its foot's column */
    L("st_px"),
    LD(S_RF, NB), I(G_SUB, S_RF, Y0, 0), JMP(C_LT, 0, "st_done"),            /* over the band */
    LD(S_RF, DX1), I(G_MUL, S_RF, SKW, 0),
    LD(S_RF, QA), I(G_MAX, S_RF, K0, 0), I(G_OUTA, 0, 0, O_PY0),
    LD(S_RF, NB), I(G_MIN, S_RF, K191, 0), I(G_OUTA, 0, 0, O_PY1),
    I(G_LD, S_P, 0, SH8), W(G_ADD, S_RF, K32768, 0, D_RF, DX1),
    LD(S_RF, DY2), I(G_OUTA, 0, 0, O_IZ1), I(G_RCP, 0, 0, 0), I(G_MUL, S_RF, SROWS, 0),   /* the texels a row */
    I(G_LD, S_RF, DX1, SH16), W(G_MIN, S_RF, K255, 0, D_RF, DX2),            /* its columns */
    I(G_SUB, S_RF, K1, 0), JMP(C_LT, 0, "st_done"),
    I(G_LD, S_P, 0, SH14), I(G_OUTA, 0, 0, O_RD),
    LD(S_RF, DX2), I(G_MUL, S_RF, SACQ, 0), LD(S_RF, K1), I(G_MSU, S_RF, KN32768, 0),   /* (columns x the tip's place + a half) */
    LD(S_RF, DX2), W(G_RCP, 0, 0, 0, D_RF, DZ2),
    I(G_LD, S_P, 0, SH16), W(G_RSB, S_RF, TPY0, 0, D_RF, QB),                /* its first column */
    I(G_ADD, S_RF, DX2, 0), I(G_SUB, S_RF, K1, 0), W(G_MIN, S_RF, K239, 0, D_RF, DD), I(G_OUTA, 0, 0, O_PX1),
    LD(S_RF, DZ2), I(G_MUL, S_RF, SMW, 0),                                   /* the texels a column */
    LD(S_RF, QB), I(G_MAX, S_RF, K0, 0), I(G_OUTA, 0, 0, O_PX0),
    I(G_RSB, S_RF, DD, 0), JMP(C_LT, 0, "st_done"),                          /* off the screen's sides */
    I(G_LD, S_P, 0, SH14), I(G_OUTA, 0, 0, O_VY2),
    I(G_LD, S_RF, HOLD, SH8), I(G_MUL, S_RF, HAZEK, 0),                      /* the haze */
    OUT(O_VX0, S_RF, QB), OUT(O_VX1, S_RF, TPX0), OUT(O_VX2, S_RF, TPX1),
    I(G_LD, S_P, 0, SH8), I(G_MIN, S_RF, K48, 0), I(G_OUTA, 0, 0, O_PAT),
    I(G_RAST, 0, 0, 0),
    L("st_done"),
    I(G_DONE, 0, 0, 0),
    L("st_nt"),                                                              /* no trunk: columns 1 to 0 */
    W(G_LD, S_RF, K1, 0, D_RF, TPX0), W(G_LD, S_RF, K0, 0, D_RF, TPX1), OUT(O_VY1, S_RF, K0),
    JMP(C_AL, 0, "st_px"),
    L("sph"),
    SETX(0, 128),
    SETX(1, 448),
    /* product nYLO = nLO cHS */
    NOP,
    LD(S_XA, 4),
    I(G_MUL, S_XB, 3, 0),
    /* nDX0 = nX0 SUB cCX */
    LD(S_XA, 0),
    W(G_SUB, S_XB, 0, 0, D_XA, 8),
    /* nDX1 = nX1 SUB cCX */
    LD(S_XA, 1),
    W(G_SUB, S_XB, 0, 0, D_XA, 9),
    W(G_LD, S_P, 0, SH0, D_XA, 24),
    /* product nS0 = nDX0 nDX0 */
    LD(S_XA, 8),
    I(G_MUL, S_XA, 8, 0),
    /* nDZ0 = nZ0 SUB cCZ */
    LD(S_XA, 2),
    W(G_SUB, S_XB, 1, 0, D_XA, 10),
    /* nDZ1 = nZ1 SUB cCZ */
    LD(S_XA, 3),
    W(G_SUB, S_XB, 1, 0, D_XA, 11),
    W(G_LD, S_P, 0, SH0, D_XA, 14),
    /* product nS1 = nDX1 nDX1 */
    LD(S_XA, 9),
    I(G_MUL, S_XA, 9, 0),
    /* nT1 = nDX1 MIN K0 */
    W(G_MIN, S_RF, 0, 0, D_XA, 26),
    /* nT2 = nDZ1 MIN K0 */
    LD(S_XA, 11),
    W(G_MIN, S_RF, 0, 0, D_XA, 27),
    /* nEX = nDX1 SUB nDX0 */
    LD(S_XA, 9),
    W(G_SUB, S_XA, 8, 0, D_XA, 36),
    W(G_LD, S_P, 0, SH0, D_XA, 15),
    /* product nS2 = nDZ0 nDZ0 */
    LD(S_XA, 10),
    I(G_MUL, S_XA, 10, 0),
    /* nNX = nDX0 MAX nT1 */
    LD(S_XA, 8),
    W(G_MAX, S_XA, 26, 0, D_XA, 12),
    /* nNZ = nDZ0 MAX nT2 */
    LD(S_XA, 10),
    W(G_MAX, S_XA, 27, 0, D_XA, 13),
    W(G_LD, S_P, 0, SH0, D_XA, 16),
    /* product nS3 = nDZ1 nDZ1 */
    LD(S_XA, 11),
    I(G_MUL, S_XA, 11, 0),
    /* nQX = nS0 MAX nS1 */
    LD(S_XA, 14),
    W(G_MAX, S_XA, 15, 0, D_XA, 18),
    /* nEZ = nDZ1 SUB nDZ0 */
    LD(S_XA, 11),
    W(G_SUB, S_XA, 10, 0, D_XA, 37),
    W(G_LD, S_P, 0, SH0, D_XA, 17),
    /* product nYHI = nHI cHS */
    LD(S_XA, 5),
    I(G_MUL, S_XB, 3, 0),
    /* nYLO = nYLO SUB cCY */
    LD(S_XA, 24),
    W(G_SUB, S_XB, 2, 0, D_XA, 24),
    /* nQZ = nS2 MAX nS3 */
    LD(S_XA, 16),
    W(G_MAX, S_XA, 17, 0, D_XA, 19),
    W(G_LD, S_P, 0, SH0, D_XA, 25),
    /* product nD2N = nNX nNX nNZ nNZ */
    LD(S_XA, 12),
    I(G_MUL, S_XA, 12, 0),
    /* nD2F = nQX ADD nQZ */
    LD(S_XA, 18),
    W(G_ADD, S_XA, 19, 0, D_XA, 20),
    /* nYHI = nYHI SUB cCY */
    LD(S_XA, 25),
    W(G_SUB, S_XB, 2, 0, D_XA, 25),
    LD(S_RF, K0),
    I(G_SUB, S_XA, 13, 0),
    I(G_MSU, S_XA, 13, 0),
    /* nTF = nD2F SUB cFR2 */
    LD(S_XA, 20),
    I(G_SUB, S_XB, 10, 0),
    W(G_MAX, S_RF, K0, 0, D_XA, 22),
    /* nE = nEX MAX nEZ */
    LD(S_XA, 36),
    W(G_MAX, S_XA, 37, 0, D_XA, 38),
    W(G_LD, S_P, 0, SH0, D_XA, 21),
    /* product nT5 = nD2N cCURV */
    I(G_MUL, S_XB, 8, 0),
    /* nMX = nDX0 ADD nDX1 */
    LD(S_XA, 8),
    W(G_ADD, S_XA, 9, 0, D_XA, 33),
    /* nTN = nD2N SUB cFR2 */
    LD(S_XA, 21),
    I(G_SUB, S_XB, 10, 0),
    W(G_MAX, S_RF, K0, 0, D_XA, 23),
    W(G_LD, S_P, 0, SH8, D_XA, 30),
    NOP,
    NOP,
    NOP,
    W(G_LD, S_XA, 30, SH16, D_XA, 30),
    /* product nT3 = nD2F cCURV */
    LD(S_XA, 20),
    I(G_MUL, S_XB, 8, 0),
    /* nMZ = nDZ0 ADD nDZ1 */
    LD(S_XA, 10),
    W(G_ADD, S_XA, 11, 0, D_XA, 34),
    /* nYHI = nYHI SUB nT5 */
    LD(S_XA, 25),
    W(G_SUB, S_XA, 30, 0, D_XA, 25),
    W(G_LD, S_P, 0, SH8, D_XA, 28),
    NOP,
    NOP,
    NOP,
    W(G_LD, S_XA, 28, SH16, D_XA, 28),
    /* product nT6 = nTN cFALL */
    LD(S_XA, 23),
    I(G_MUL, S_XB, 9, 0),
    /* nYLO = nYLO SUB nT3 */
    LD(S_XA, 24),
    W(G_SUB, S_XA, 28, 0, D_XA, 24),
    W(G_LD, S_P, 0, SH8, D_XA, 31),
    NOP,
    NOP,
    NOP,
    W(G_LD, S_XA, 31, SH16, D_XA, 31),
    /* product nT4 = nTF cFALL */
    LD(S_XA, 22),
    I(G_MUL, S_XB, 9, 0),
    /* nYHI = nYHI SUB nT6 */
    LD(S_XA, 25),
    W(G_SUB, S_XA, 31, 0, D_XA, 25),
    W(G_LD, S_P, 0, SH8, D_XA, 29),
    NOP,
    NOP,
    NOP,
    W(G_LD, S_XA, 29, SH16, D_XA, 29),
    /* product nRA = nE c92682 */
    LD(S_XA, 38),
    I(G_MUL, S_XB, 21, 0),
    /* nYLO = nYLO SUB nT4 */
    LD(S_XA, 24),
    W(G_SUB, S_XA, 29, 0, D_XA, 24),
    /* nEH = nYHI SUB nYLO */
    LD(S_XA, 25),
    NOP,
    NOP,
    W(G_SUB, S_XA, 24, 0, D_XA, 39),
    W(G_LD, S_P, 0, SH16, D_XA, 40),
    /* product nZ1R = nMX cSY nMZ cCYAW */
    LD(S_XA, 33),
    I(G_MUL, S_XB, 4, 0),
    /* nMY = nYLO ADD nYHI */
    LD(S_XA, 24),
    W(G_ADD, S_XA, 25, 0, D_XA, 35),
    /* nRA = nRA ADD cTWO */
    LD(S_XA, 40),
    W(G_ADD, S_XB, 23, 0, D_XA, 40),
    LD(S_RF, K0),
    I(G_SUB, S_XA, 34, 0),
    I(G_MSU, S_XB, 5, 0),
    /* nSM = nRA MIN nEH */
    LD(S_XA, 40),
    W(G_MIN, S_XA, 39, 0, D_XA, 42),
    /* nBIG = nRA MAX nEH */
    LD(S_XA, 40),
    W(G_MAX, S_XA, 39, 0, D_XA, 41),
    /* nBIG = nBIG ADD nMRG */
    W(G_ADD, S_XA, 6, 0, D_XA, 41),
    W(G_LD, S_P, 0, SH14, D_XA, 45),
    /* product nVX = nMX cCYAW nMZ cSY */
    LD(S_XA, 33),
    I(G_MUL, S_XB, 5, 0),
    LD(S_XA, 34),
    I(G_MSU, S_XB, 4, 0),
    W(G_LD, S_P, 0, SH14, D_XA, 44),
    /* product nVY = nMY cCP nZ1R cSP */
    LD(S_XA, 35),
    I(G_MUL, S_XB, 7, 0),
    LD(S_RF, K0),
    I(G_SUB, S_XA, 45, 0),
    I(G_MSU, S_XB, 6, 0),
    W(G_LD, S_P, 0, SH14, D_XA, 46),
    /* product nVZ = nZ1R cCP nMY cSP */
    LD(S_XA, 45),
    I(G_MUL, S_XB, 7, 0),
    LD(S_XA, 35),
    I(G_MSU, S_XB, 6, 0),
    W(G_LD, S_P, 0, SH14, D_XA, 47),
    /* product nT7 = nSM c27146 */
    LD(S_XA, 42),
    I(G_MUL, S_XB, 22, 0),
    W(G_LD, S_P, 0, SH16, D_XA, 32),
    /* product nA = nVX cF */
    LD(S_XA, 44),
    I(G_MUL, S_XB, 11, 0),
    /* nR = nBIG ADD nT7 */
    LD(S_XA, 41),
    W(G_ADD, S_XA, 32, 0, D_XA, 43),
    /* nO0 = nVZ ADD nR */
    LD(S_XA, 47),
    NOP,
    NOP,
    W(G_ADD, S_XA, 43, 0, D_XA, 58),
    W(G_LD, S_P, 0, SH0, D_XA, 48),
    /* product nC = nVY cF */
    LD(S_XA, 46),
    I(G_MUL, S_XB, 11, 0),
    /* nI0 = nVZ SUB nR */
    LD(S_XA, 47),
    W(G_SUB, S_XA, 43, 0, D_XA, 63),
    W(G_LD, S_P, 0, SH0, D_XA, 50),
    /* product nB = nVZ c121 */
    LD(S_XA, 47),
    I(G_MUL, S_XB, 12, 0),
    W(G_LD, S_P, 0, SH0, D_XA, 49),
    /* product nD = nVZ c97 */
    LD(S_XA, 47),
    I(G_MUL, S_XB, 13, 0),
    /* nU = nA SUB nB */
    LD(S_XA, 48),
    W(G_SUB, S_XA, 49, 0, D_XA, 54),
    /* nW = nA ADD nB */
    LD(S_XA, 48),
    W(G_ADD, S_XA, 49, 0, D_XA, 55),
    W(G_LD, S_P, 0, SH0, D_XA, 51),
    /* product nR1 = nR cS121 */
    LD(S_XA, 43),
    I(G_MUL, S_XB, 14, 0),
    /* nP = nC SUB nD */
    LD(S_XA, 50),
    W(G_SUB, S_XA, 51, 0, D_XA, 56),
    /* nQ = nC ADD nD */
    LD(S_XA, 50),
    W(G_ADD, S_XA, 51, 0, D_XA, 57),
    W(G_LD, S_P, 0, SH0, D_XA, 52),
    /* product nR2 = nR cS97 */
    LD(S_XA, 43),
    I(G_MUL, S_XB, 15, 0),
    /* nO1 = nU SUB nR1 */
    LD(S_XA, 54),
    W(G_SUB, S_XA, 52, 0, D_XA, 59),
    /* nO2 = nW ADD nR1 */
    LD(S_XA, 55),
    W(G_ADD, S_XA, 52, 0, D_XA, 60),
    W(G_LD, S_P, 0, SH0, D_XA, 53),
    /* nI1 = nU ADD nR1 */
    LD(S_XA, 54),
    W(G_ADD, S_XA, 52, 0, D_XA, 64),
    /* nI2 = nW SUB nR1 */
    LD(S_XA, 55),
    W(G_SUB, S_XA, 52, 0, D_XA, 65),
    /* nO3 = nP SUB nR2 */
    LD(S_XA, 56),
    W(G_SUB, S_XA, 53, 0, D_XA, 61),
    /* nO4 = nQ ADD nR2 */
    LD(S_XA, 57),
    W(G_ADD, S_XA, 53, 0, D_XA, 62),
    /* nI3 = nP ADD nR2 */
    LD(S_XA, 56),
    W(G_ADD, S_XA, 53, 0, D_XA, 66),
    /* nI4 = nQ SUB nR2 */
    LD(S_XA, 57),
    W(G_SUB, S_XA, 53, 0, D_XA, 67),
    /* jump if nO0 < cZN to sph_o */
    LD(S_XA, 58),
    I(G_SUB, S_XB, 20, 0),
    JMP(C_LT, 0, "sph_o"),
    /* jump if cK1 < nO1 to sph_o */
    LD(S_XB, 16),
    I(G_SUB, S_XA, 59, 0),
    JMP(C_LT, 0, "sph_o"),
    /* jump if nO2 < cNK1 to sph_o */
    LD(S_XA, 60),
    I(G_SUB, S_XB, 17, 0),
    JMP(C_LT, 0, "sph_o"),
    /* jump if cK2 < nO3 to sph_o */
    LD(S_XB, 18),
    I(G_SUB, S_XA, 61, 0),
    JMP(C_LT, 0, "sph_o"),
    /* jump if nO4 < cNK2 to sph_o */
    LD(S_XA, 62),
    I(G_SUB, S_XB, 19, 0),
    JMP(C_LT, 0, "sph_o"),
    /* jump if nI0 < cZN to sph_a */
    LD(S_XA, 63),
    I(G_SUB, S_XB, 20, 0),
    JMP(C_LT, 0, "sph_a"),
    /* jump if cK1 < nI1 to sph_a */
    LD(S_XB, 16),
    I(G_SUB, S_XA, 64, 0),
    JMP(C_LT, 0, "sph_a"),
    /* jump if nI2 < cNK1 to sph_a */
    LD(S_XA, 65),
    I(G_SUB, S_XB, 17, 0),
    JMP(C_LT, 0, "sph_a"),
    /* jump if cK2 < nI3 to sph_a */
    LD(S_XB, 18),
    I(G_SUB, S_XA, 66, 0),
    JMP(C_LT, 0, "sph_a"),
    /* jump if nI4 < cNK2 to sph_a */
    LD(S_XA, 67),
    I(G_SUB, S_XB, 19, 0),
    JMP(C_LT, 0, "sph_a"),
    OUT(O_F, S_XB, 23),
    I(G_DONE, 0, 0, 0),
    L("sph_a"),
    OUT(O_F, S_RF, K1),
    I(G_DONE, 0, 0, 0),
    L("sph_o"),
    OUT(O_F, S_RF, K0),
    I(G_DONE, 0, 0, 0),
};
#define G_NSRC ((int)(sizeof g_prog / sizeof g_prog[0]))

/* the assembled program */
#define G_MAXPC 1024                                /* (512 until the scaled stamp's program: a jump's target's tenth bit is its da field's first) */
typedef struct { int op, sm, sa, wen, dm, da, imm; } g_ins;
static g_ins g_code[G_MAXPC];
static int g_ncode = -1, g_entry, g_entry_st, g_pr_lo = -1, g_pr_hi = -1, g_entry_sph = -1;   /* (project()'s words, for measuring) */
static int g_start_pc = -1;             /* (a caller's start: the sphere's, say; -1: the entry the reader gives) */
static double g_pcv[G_MAXPC], g_pcc[G_MAXPC];   /* (measuring) each word's executions and clocks */
/* the profile: each label's stretch of the program (to the next label), its clocks and how often its
   first word ran, per `per` (a frame, say) */
static void g_profile(FILE *o, double per) {
    int i, j, pc = 0, n = 0, at[256];
    const char *lab[256];
    double tot = 0;
    for (i = 0; i < G_NSRC; i++) { if (g_prog[i].op < 0) { if (n < 256) { at[n] = pc; lab[n] = g_prog[i].lab; n++; } } else pc++; }
    for (i = 0; i < pc; i++) tot += g_pcc[i];
    for (i = 0; i < n; i++) {
        int end = i + 1 < n ? at[i + 1] : pc;
        double c = 0;
        if (end == at[i]) continue;
        for (j = at[i]; j < end; j++) c += g_pcc[j];
        fprintf(o, "    %-8s %4d words  %9.0f clocks %5.1f%%  entered %8.0f\n", lab[i], end - at[i], c / per,
                100 * c / (tot + 1e-9), g_pcv[at[i]] / per);
    }
}

static int g_label(const char *n) {
    int i, pc = 0;
    for (i = 0; i < G_NSRC; i++) {
        if (g_prog[i].op < 0) { if (!strcmp(g_prog[i].lab, n)) return pc; }
        else pc++;
    }
    fprintf(stderr, "r3d_geo: no label %s\n", n);
    exit(2);
}
static void g_assemble(void) {
    int i, pc = 0;
    if (g_ncode >= 0) return;
    for (i = 0; i < G_NSRC; i++) {
        const g_src *s = &g_prog[i];
        g_ins *c;
        if (s->op < 0) continue;
        if (pc == G_MAXPC) { fprintf(stderr, "r3d_geo: the program is past %d words\n", G_MAXPC); exit(2); }
        c = &g_code[pc++];
        c->op = s->op; c->sm = s->sm; c->sa = s->sa & 127; c->wen = s->wen; c->dm = s->dm; c->da = s->da & 127; c->imm = s->imm;
        if (s->sm == S_XQ) {                     /* indexed by XQ: smode 0 and imm[11] (free outside jumps and SETX/LDX) */
            if (s->op == G_J || s->op == G_CALL || s->op == G_SETX || s->op == G_LDX) { fprintf(stderr, "r3d_geo: word %d: S_XQ on a jump or an index\n", pc - 1); exit(2); }
            c->sm = S_RF; c->imm |= 0x800;
        }
        if (s->sa > 127 || s->da > 127) { fprintf(stderr, "r3d_geo: word %d addresses past 127 directly\n", pc - 1); exit(2); }
        if (s->op == G_J || s->op == G_CALL) { int t = g_label(s->to); c->imm = (s->cond << 9) | (t & 511); c->da = t >> 9; }
    }
    g_ncode = pc;
    g_entry = g_label("entry"); g_entry_st = g_label("stamp");
    g_pr_lo = g_label("proj"); g_pr_hi = g_label("cut"); g_entry_sph = g_label("sph");
}
/* one 36-bit word */
static uint64_t g_word(const g_ins *c) {
    return (uint64_t)c->op << 31 | (uint64_t)c->sm << 29 | (uint64_t)c->sa << 22 | (uint64_t)c->wen << 21
         | (uint64_t)c->dm << 19 | (uint64_t)c->da << 12 | (uint64_t)(c->imm & 0xFFF);
}

/* ---- the machine ---- */
typedef struct {
    int64_t rf[G_RFN];
    int64_t acc;
    __int128 p;                     /* (70 bits) */
    int xa, xb, xq, link;
    long cycles;                    /* an estimate: a clock an instruction, the jumps, the waits */
    long pcycles, projs;            /* (measuring) the clocks in project(), the projections */
    int64_t out[O_NF];
    /* the reader's: the cache's tags (a vertex number, -1 empty) and their in-front bits */
    int32_t tag[64];
    uint8_t tfront[64];
    long hits, misses, privs, vbytes;   /* (measuring) corners hit, missed, in their own slot; bytes read */
} g_mach;
/* the RF initial contents (the constants), as hx_3d_geo.v loads them */
static int64_t g_rf_init(int a) { return a < 19 ? G_KVAL[a] : a == K32768 ? 32768 : a == K255 ? 255 : a == KN32768 ? -32768 : 0; }
static int64_t g_s48(int64_t v) { return (int64_t)((uint64_t)v << 16) >> 16; }
static int64_t g_sx(int64_t v, int bits) { return (int64_t)((uint64_t)v << (64 - bits)) >> (64 - bits); }

static void g_init(g_mach *m) {
    int i;
    memset(m, 0, sizeof *m);
    for (i = 0; i < G_RFN; i++) m->rf[i] = g_rf_init(i);
    for (i = 0; i < 64; i++) m->tag[i] = -1;
}

/* recip30 the way hx_3d_geo.v does it (the model's: z normalised to m in 512..1023, k the shift, a table
   of 2^20 / m, shifted back by 10 - k), and its clocks: a pipeline of four (the leading one, the
   normalising shift, the table, the shift back) */
static uint16_t g_rtab[512];
static int64_t g_recip(int64_t z, long *clk) {
    int k = 0;
    int64_t m = z;
    if (!g_rtab[0]) { int i; for (i = 0; i < 512; i++) g_rtab[i] = (uint16_t)((1u << 20) / (512u + (unsigned)i)); }
    while (m >= 1024) { m >>= 1; k++; }
    while (m < 512) { m <<= 1; k--; }
    *clk += 4;
    return (10 - k) >= 0 ? ((int64_t)g_rtab[m - 512] << (10 - k)) : ((int64_t)g_rtab[m - 512] >> (k - 10));
}

typedef void (*g_rast_fn)(const g_mach *m, void *ctx);
static int g_strict = 1;            /* the pipeline's rules checked */

/* run the program for one call (the reader has written its fields); each RAST calls rast */
static void g_run(g_mach *m, g_rast_fn rast, void *ctx) {
    int pc, steps = 0, w1 = -1, w2 = -1, w3 = -1, x1 = 0, x2 = 0, pbusy = 0;
    long mul_at = -100;
    g_assemble();
    pc = g_start_pc >= 0 ? g_start_pc : (m->rf[FLAGS] & 0x80) ? g_entry_st : g_entry;       /* (the reader: a scaled stamp's record starts at its own) */
    for (;;) {
        const g_ins *c = &g_code[pc];
        __int128 s = 0, r;
        int sa = 0, wa = -1, next = pc + 1, xnow = 0;
        long c0 = m->cycles;
        if (++steps > 100000) { fprintf(stderr, "r3d_geo: runaway at %d\n", pc); exit(2); }
        m->cycles++;
        if (pc == g_pr_lo) m->projs++;
        /* the operand */
        if (c->sm == S_P) {
            if (g_strict && !pbusy) { fprintf(stderr, "r3d_geo: P read with no product, pc %d\n", pc); exit(2); }
            if (m->cycles < mul_at) m->cycles = mul_at;            /* (the last product's landing) */
            s = m->p; pbusy = 0;
        } else if (c->op != G_J && c->op != G_CALL && c->op != G_SETX && c->op != G_LDX) {
            int byq = c->sm == S_RF && (c->imm & 0x800);
            sa = (c->sa + (c->sm == S_XA ? m->xa : c->sm == S_XB ? m->xb : byq ? m->xq : 0)) & (G_RFN - 1);
            if (g_strict && ((((x1 | x2) & 1) && c->sm == S_XA) || (((x1 | x2) & 2) && c->sm == S_XB) || (((x1 | x2) & 4) && byq))) {
                fprintf(stderr, "r3d_geo: pc %d indexes by a register one of the two before set\n", pc); exit(2);
            }
            if (g_strict && (sa == w1 || sa == w2 || sa == w3) && c->op != G_NOP && c->op != G_RCP && c->op != G_INCQ
                && c->op != G_RET && c->op != G_RAST && c->op != G_DONE && c->op != G_OUTA) {
                fprintf(stderr, "r3d_geo: pc %d reads RF %d within three after its write\n", pc, sa); exit(2);
            }
            s = m->rf[sa];
        }
        r = m->acc;
        switch (c->op) {
        case G_NOP: break;
        /* LD takes all of S (P's 70 bits, for its shift); the arithmetic is 48 bits */
        case G_LD:  r = s; break;
        case G_ADD: r = g_s48(m->acc + g_s48((int64_t)s)); break;
        case G_SUB: r = g_s48(m->acc - g_s48((int64_t)s)); break;
        case G_RSB: r = g_s48(g_s48((int64_t)s) - m->acc); break;
        case G_MIN: r = g_s48((int64_t)s) < m->acc ? g_s48((int64_t)s) : m->acc; break;
        case G_MAX: r = g_s48((int64_t)s) > m->acc ? g_s48((int64_t)s) : m->acc; break;
        case G_MUL:
            if (g_strict && (pbusy || c->sm == S_P)) { fprintf(stderr, "r3d_geo: pc %d MUL with a product in flight\n", pc); exit(2); }
            m->p = (__int128)g_sx(m->acc, 40) * g_sx((int64_t)s, 28); pbusy = 1; mul_at = m->cycles + 5;
            break;
        case G_MSU:                       /* P = P - ACC x S, 48 bits: after a MUL (its P not read yet) */
            if (g_strict && (!pbusy || c->sm == S_P)) { fprintf(stderr, "r3d_geo: pc %d MSU with no product to take from\n", pc); exit(2); }
            m->p = (__int128)g_s48((int64_t)m->p - (int64_t)((__int128)g_sx(m->acc, 40) * g_sx((int64_t)s, 28)));
            if (mul_at < m->cycles + 6) mul_at = m->cycles + 6;
            break;
        case G_RCP:
            if (m->acc <= 0) { fprintf(stderr, "r3d_geo: pc %d recip30 of %lld\n", pc, (long long)m->acc); exit(2); }
            r = g_recip(m->acc & (((int64_t)1 << 42) - 1), &m->cycles);
            break;
        case G_J: {
            int cd = (c->imm >> 9) & 7, t;
            switch (cd) {
            case C_AL: t = 1; break;
            case C_LT: t = m->acc < 0; break;
            case C_GE: t = m->acc >= 0; break;
            case C_EQ: t = m->acc == 0; break;
            case C_NE: t = m->acc != 0; break;
            case C_BS: t = (int)((m->acc >> c->sa) & 1); break;
            default:   t = !((m->acc >> c->sa) & 1); break;
            }
            if (t) { next = (c->imm & 511) | c->da << 9; m->cycles += 2; }
            break;
        }
        case G_CALL: m->link = pc + 1; next = (c->imm & 511) | c->da << 9; m->cycles += 2; break;
        case G_RET: next = m->link; m->cycles += 2; break;
        case G_OUT: m->out[c->imm & 31] = (int64_t)s; break;
        case G_OUTA: m->out[c->imm & 31] = m->acc; break;
        case G_RAST: rast(m, ctx); break;
        case G_DONE: return;
        case G_SETX: case G_LDX: {
            int v = c->op == G_SETX ? (c->imm & 511) : (int)(m->acc & 511), which = (c->imm >> 9) & 3;
            if (which == 0) { m->xa = v; xnow = 1; }
            else if (which == 1) { m->xb = v; xnow = 2; }
            else { m->xq = v; xnow = 4; }
            break;
        }
        case G_INCQ: m->xq = (m->xq + 8) & 511; xnow = 4; break;
        default: fprintf(stderr, "r3d_geo: pc %d op %d\n", pc, c->op); exit(2);
        }
        if (g_strict && c->op > G_LD && c->op <= G_MAX && (c->imm & 7)) {
            fprintf(stderr, "r3d_geo: pc %d shifts: only LD does\n", pc); exit(2);
        }
        if (g_strict && c->wen && (c->op == G_J || c->op == G_CALL || c->op == G_RET)) {
            fprintf(stderr, "r3d_geo: pc %d: a jump that writes\n", pc); exit(2);
        }
        if (c->op == G_LD) r = g_s48((int64_t)(r >> G_SH[c->imm & 7]));
        else r = g_s48((int64_t)r);
        if (c->op != G_J && c->op != G_CALL && c->op != G_RET) m->acc = (int64_t)r;
        if (c->wen) {
            wa = (c->da + (c->dm == D_XA ? m->xa : c->dm == D_XB ? m->xb : c->dm == D_XQ ? m->xq : 0)) & (G_RFN - 1);
            m->rf[wa] = m->acc;
        }
        w3 = w2; w2 = w1; w1 = wa;
        x2 = x1; x1 = xnow;
        if (next != pc + 1) { w1 = w2 = w3 = -1; x1 = x2 = 0; }   /* a taken jump: the two behind it dropped */
        if (pc >= g_pr_lo && pc < g_pr_hi) m->pcycles += m->cycles - c0;
        g_pcv[pc]++; g_pcc[pc] += m->cycles - c0;
        pc = next;
    }
}

/* the reader (hx_3d_rast.v): an R3V2 call c of scene sc into the RF, the cache's tags as it keeps them */
static void g_load_call(g_mach *m, const uint8_t *sc, const uint8_t *c) {
    int k, e[3];
    if (c[1] & 0x80) {          /* a scaled stamp's record: its points into the call's own slots (no tags taken), its bytes one by one, its master's constants */
        int mm = c[2] < R3M_N ? c[2] : 0;
        m->rf[FLAGS] = c[1]; m->rf[MM2] = c[2]; m->rf[FF] = c[3]; m->rf[SS] = c[4] | c[5] << 8; m->rf[AA] = c[6] | c[19] << 8;
        m->rf[W0] = c[14]; m->rf[W0 + 1] = c[15]; m->rf[W0 + 3] = c[16]; m->rf[W0 + 4] = c[17]; m->rf[W0 + 6] = c[18];
        for (k = 0; k < 3; k++) {
            const uint8_t *v = sc + r3v_base(sc) + R3V2_VTX * (uint32_t)(c[8 + 2 * k] | c[9 + 2 * k] << 8);
            m->rf[P0 + 6 * k] = r3b_s(v, 3); m->rf[P0 + 6 * k + 1] = r3b_s(v + 3, 3); m->rf[P0 + 6 * k + 2] = r3b_s(v + 6, 3);
            m->vbytes += 9;
        }
        m->rf[SKH] = R3M_KH[mm]; m->rf[SKW] = R3M_KW[mm]; m->rf[SACQ] = R3M_ACQ[mm];
        m->rf[SMW] = R3M_W[mm]; m->rf[SROWS] = R3M_ROWS[mm];
        return;
    }
    m->rf[FLAGS] = c[1]; m->rf[MM2] = c[2]; m->rf[FF] = c[3]; m->rf[SS] = c[4]; m->rf[AA] = c[5]; m->rf[PAT] = c[6];
    for (k = 0; k < 3; k++) {
        int32_t ix = c[8 + 2 * k] | c[9 + 2 * k] << 8;
        int j, own = 0, base, hit = 0, front;
        e[k] = ix & 63;
        for (j = 0; j < k; j++) if (e[j] == e[k]) own = 1;      /* the entry is an earlier corner's: its own slot */
        base = own ? P0 + 6 * k : G_CACHE + 6 * e[k];
        if (!own && m->tag[e[k]] == ix) { hit = 1; front = m->tfront[e[k]]; m->hits++; }
        else {
            const uint8_t *v = sc + r3v_base(sc) + R3V2_VTX * (uint32_t)ix;
            m->rf[base] = r3b_s(v, 3); m->rf[base + 1] = r3b_s(v + 3, 3); m->rf[base + 2] = r3b_s(v + 6, 3);
            front = m->rf[base + 2] >= R3V_ZNEAR;
            if (!own) { m->tag[e[k]] = ix; m->tfront[e[k]] = (uint8_t)front; m->misses++; } else m->privs++;
            m->vbytes += 9;
        }
        m->rf[W0 + 3 * k] = r3b_s(c + 14 + 2 * k, 2);
        m->rf[W0 + 3 * k + 1] = hit;
        m->rf[W0 + 3 * k + 2] = front;
        m->rf[B0 + k] = base;
    }
}
static void g_load_frame(g_mach *m, int f16, int haze_k) { m->rf[F16] = f16; m->rf[HAZEK] = haze_k; m->rf[F16X] = (int64_t)f16 << 8; }
static void g_load_band(g_mach *m, int y0, int y31) {
    int i;
    m->rf[Y0] = y0; m->rf[Y31] = y31; m->rf[YLO] = 16 * y0 + 8; m->rf[YHI] = 16 * y31 + 9;
    for (i = 0; i < 64; i++) m->tag[i] = -1;               /* a band's tags start empty */
}

/* The raster's plane setup (hx_3d_rast.v R_SET), as the engine's program did it before, width for width:
   from the corners (x, y Q4; iz; w) and rD = recip30(D): the differences, N = dy2 dv1 - dy1 dv2 and
   M = dx1 dv2 - dx2 dv1 (a MUL and an MSU: ACC[39:0] x S[27:0], the difference in 48 bits), then each
   slope (N[39:0] x rD[27:0]) >> 14 in 48 bits, of which the raster keeps 32 */
static int64_t g_dprod(int64_t a1, int64_t b1, int64_t a2, int64_t b2) {   /* a1 b1 - a2 b2, as MUL then MSU */
    __int128 p = (__int128)g_sx(a1, 40) * g_sx(b1, 28);
    return g_s48((int64_t)p - (int64_t)((__int128)g_sx(a2, 40) * g_sx(b2, 28)));
}
static int64_t g_slope(int64_t n, int64_t rd) {                          /* (n x rD) >> 14 */
    return g_s48((int64_t)(((__int128)g_sx(n, 40) * g_sx(rd, 28)) >> 14));
}
/* (1 if a slope may be past the raster's 32 bits: its numerator and rD of 46 bits or more together) */
static int g_planes(const int64_t x[3], const int64_t y[3], const int64_t v[3], int64_t rd, int64_t *a16, int64_t *b16) {
    int64_t dx1 = g_s48(x[1] - x[0]), dy1 = g_s48(y[1] - y[0]), dx2 = g_s48(x[2] - x[0]), dy2 = g_s48(y[2] - y[0]);
    int64_t dv1 = g_s48(v[1] - v[0]), dv2 = g_s48(v[2] - v[0]);
    int64_t na = g_dprod(dy2, dv1, dy1, dv2), nb = g_dprod(dx1, dv2, dx2, dv1);
    *a16 = g_sx(g_slope(na, rd), 32);
    *b16 = g_sx(g_slope(nb, rd), 32);
    return r3b_bitlen(g_sx(na, 40)) + r3b_bitlen(g_sx(rd, 28)) >= 46 || r3b_bitlen(g_sx(nb, 40)) + r3b_bitlen(g_sx(rd, 28)) >= 46;
}

/* the raster's registers as a set-up triangle (their widths) */
static void g_tri(const g_mach *m, r3b_tri *t) {
    const int64_t *o = m->out;
    int64_t z[3], w[3], rd = g_sx(o[O_RD], 28);
    t->px0 = (int)(o[O_PX0] & 255); t->px1 = (int)(o[O_PX1] & 255); t->py0 = (int)(o[O_PY0] & 255); t->py1 = (int)(o[O_PY1] & 255);
    t->x[0] = g_sx(o[O_VX0], 24); t->y[0] = g_sx(o[O_VY0], 24); t->x[1] = g_sx(o[O_VX1], 24); t->y[1] = g_sx(o[O_VY1], 24);
    t->x[2] = g_sx(o[O_VX2], 24); t->y[2] = g_sx(o[O_VY2], 24);
    z[0] = o[O_IZ0] & 65535; z[1] = o[O_IZ1] & 65535; z[2] = o[O_IZ2] & 65535;
    w[0] = g_sx(o[O_MW0], 16); w[1] = g_sx(o[O_MW1], 16); w[2] = g_sx(o[O_MW2], 16);
    t->iz0 = (int)z[0];
    g_planes(t->x, t->y, z, rd, &t->a16, &t->b16);
    int over;
    t->mw0 = (int)w[0];
    over = g_planes(t->x, t->y, w, rd, &t->ma16, &t->mb16);
    t->s = (int)(o[O_S] & 255); t->m = (int)(o[O_MM2] & 15); t->m2 = (int)((o[O_MM2] >> 4) & 15); t->f = (int)(o[O_F] & 255);
    t->a = (int)(o[O_A] & 255); t->pat = (int)(o[O_PAT] & 255);
    t->terr = (int)(o[O_FLAGS] & 3); t->shadow = (int)((o[O_FLAGS] >> 2) & 3); t->fine = (int)((o[O_FLAGS] >> 4) & 1);
    t->mwplane = (int)((o[O_FLAGS] >> 5) & 1); t->aplane = (int)(o[O_AP] & 1);
    if (t->mwplane && over) {                            /* a sliver's blend plane past 32 bits: no plane, the first corner's share (the raster: R_PLN) */
        t->mwplane = 0; t->ma16 = t->mb16 = 0;
        t->f = w[0] < 0 ? 0 : w[0] > 15 * 256 ? 15 : (int)((w[0] + 128) >> 8);
        t->mw0 = 0;
    }
}

/* the raster's registers as a set-up scaled stamp (their widths) */
static void g_stamp(const g_mach *m, r3b_stamp *s) {
    const int64_t *o = m->out;
    memset(s, 0, sizeof *s);
    s->xa = (int)(o[O_PX0] & 255); s->xb = (int)(o[O_PX1] & 255); s->ya = (int)(o[O_PY0] & 255); s->yb = (int)(o[O_PY1] & 255);
    s->px0 = (int)g_sx(o[O_VX0], 24); s->py0 = (int)g_sx(o[O_VY0], 24);
    s->tx0 = (int)g_sx(o[O_VX1], 24); s->tx1 = (int)g_sx(o[O_VX2], 24); s->ty1 = (int)g_sx(o[O_VY1], 24);
    s->su = g_sx(o[O_VY2], 24); s->sv = g_sx(o[O_RD], 28);
    s->iz = (int)(o[O_IZ0] & 65535); s->dh = (int)(o[O_IZ1] & 255);
    s->l[0] = (int)(o[O_MW0] & 255); s->l[1] = (int)(o[O_MW1] & 255); s->l[2] = (int)(o[O_MW2] & 255); s->l[3] = (int)(o[O_S] & 255);
    s->l[4] = (int)(o[O_A] & 255);
    { int k, hz = (int)(o[O_PAT] & 63); for (k = 0; k < 5; k++) { s->l[k] += hz; if (s->l[k] > 48) s->l[k] = 48; } }   /* (the raster's adder) */
    s->m = (int)(o[O_MM2] & 255); s->q = (int)(o[O_F] & 3);
}

/* an R3V2 scene rendered with the engine in front of the back end (r3b_render_x's twin) */
typedef struct { int caster, y0; } g_rctx;
static void g_rast_draw(const g_mach *m, void *ctx) {
    const g_rctx *c = (const g_rctx *)ctx;
    r3b_tri t;
    if (m->out[O_FLAGS] & 0x80) { r3b_stamp s; g_stamp(m, &s); r3b_stamp_draw(&s, c->y0); return; }
    g_tri(m, &t);
    r3b_draw(&t, c->caster, c->y0);
}
static long g_render(const uint8_t *sc, uint32_t len, uint8_t *rec, int par, int nomask) {
    static g_mach m;
    int nd, ns, parity, j, band, i, fam, nb;
    long cyc = 0;
    if (len < R3B_HDR || (memcmp(sc, "R3V2", 4) && memcmp(sc, "R3F2", 4))) return -1;
    fam = sc[2] == 'F';
    nd = sc[4] | sc[5] << 8; ns = sc[6] | sc[7] << 8; parity = par < 0 ? sc[8] & 1 : par & 1;
    if (len < r3v_base(sc) + R3V2_VTX * r3v2_nv(sc) + (uint32_t)(nd + ns) * R3V2_REC) return -1;
    r3b_farclean = fam ? sc[R3B_HDR + R3F_FAR] | sc[R3B_HDR + R3F_FAR + 1] << 8 : 0;
    r3b_bh = fam ? 16 : R3B_BAND; nb = R3B_H / r3b_bh;
    g_init(&m);
    g_load_frame(&m, sc[12] | sc[13] << 8, sc[10] | sc[11] << 8);
    for (j = 0; j < nb; j++) {
        g_rctx c;
        band = parity ? (j + nb / 6) % nb : j;
        c.y0 = band * r3b_bh;
        g_load_band(&m, c.y0, c.y0 + r3b_bh - 1);
        r3b_clear();
        for (i = 0; i < nd + ns; i++) {
            const uint8_t *r = r3v2_call(sc, (uint32_t)i);
            if (!nomask && !r3v_inband(sc, r, band)) continue;
            c.caster = i >= nd;
            g_load_call(&m, sc, r);
            m.cycles = 0;
            g_run(&m, g_rast_draw, &c);
            cyc += m.cycles;
        }
        if (fam) r3b_encode_fam(sc + R3B_HDR, parity, band, rec);
        else r3b_encode(sc + 16, parity, band, rec);
    }
    memcpy(rec + 34560, sc + 256, 256);
    return cyc;
}

#endif
