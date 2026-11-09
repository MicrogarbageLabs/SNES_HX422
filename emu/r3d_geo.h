/* ============================================================
 *  r3d_geo.h -- the 3D core's geometry engine (docs/3d-core.md, step 3b):
 *  a small microcoded machine that does the front end (a triangle() call's
 *  near-plane clip, projection and setup; later the transform and the
 *  terrain) in place of fixed-function logic, which didn't fit. Its
 *  instruction set, a simulator that is the specification for
 *  hx_3d_geo.v, and the program. r3d_backcheck -g runs the program on every
 *  call of the model's frames and of random scenes and requires exactly the
 *  triangles r3v_tris (r3d_back.h) sets up; r3d_geo_hex writes the
 *  microcode and the register file's constants for the RTL.
 *
 *  The machine: a 48-bit accumulator (ACC), a register file of 128 x 48
 *  (RF: constants preloaded, the frame's and the band's values and the
 *  call's fields written by the call reader, the rest scratch), a 40 x 28
 *  multiplier with a 70-bit result (P, five clocks), recip30, and three
 *  index registers (XA, XB, XQ) for addressing a vertex or a corner. An
 *  instruction (36 bits) reads one operand S (RF, indexed or not, or P),
 *  does one thing with ACC, shifts the result right by a fixed amount if
 *  asked, and may write the new ACC to the RF:
 *    [35:31] op  [30:29] smode (0 RF[sa], 1 RF[sa + XA], 2 RF[sa + XB], 3 P)
 *    [28:22] sa  [21] wen  [20:19] dmode (0 da, 1 + XA, 2 + XB, 3 + XQ)
 *    [18:12] da  [11:0] imm (a shift's index, a jump's condition and
 *    target, an output field, an index's value)
 *  ops: NOP, LD (ACC = S), ADD, SUB (ACC - S), RSB (S - ACC), MIN, MAX,
 *  MUL (P = ACC[39:0] x S[27:0], signed), RCP (ACC = recip30(ACC)), J
 *  (cond: always, ACC < 0, >= 0, == 0, != 0, ACC bit sa set, clear), CALL
 *  and RET (one link), OUT (an output field = S), OUTA (= ACC), RAST (the
 *  set-up triangle to the raster; waits), DONE (the call is done), SETX
 *  (an index = imm), INCQ (XQ += 8). LD, ADD, SUB, RSB, MIN, MAX take
 *  imm[2:0] as a right shift of the result: 0, 4, 6, 8, 14, 16, 30.
 *
 *  The pipeline (hx_3d_geo.v): the microcode word, the operand's RF word
 *  (registered), execute; the RF write lands a clock after execute; a taken
 *  jump costs two clocks. Rules the program keeps (the simulator checks): an
 *  instruction doesn't read an RF word any of the three before it wrote; nor
 *  index by XA/XB in its operand within two after the SETX that set it (a
 *  taken jump clears both); only LD shifts; one product in flight (P read
 *  before the next MUL); S isn't P for MUL; a jump doesn't write. (Each rule
 *  bought 96 MHz: the first builds missed by 5.9 ns and 0.26 ns.)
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
       G_RAST, G_DONE, G_SETX, G_INCQ };
enum { C_AL, C_LT, C_GE, C_EQ, C_NE, C_BS, C_BC };                 /* jump conditions */
enum { S_RF, S_XA, S_XB, S_P };                                    /* operand modes */
enum { D_RF, D_XA, D_XB, D_XQ };                                   /* write modes */
static const int G_SH[8] = { 0, 4, 6, 8, 14, 16, 30, 0 };         /* imm[2:0]: the result's shift */
enum { SH0, SH4, SH6, SH8, SH14, SH16, SH30 };
/* output fields (the raster's triangle registers) */
enum { O_PX0, O_PX1, O_PY0, O_PY1, O_VX0, O_VY0, O_VX1, O_VY1, O_VX2, O_VY2, O_IZ0, O_A16, O_B16, O_MW0, O_MA16,
       O_MB16, O_S, O_MM2, O_F, O_A, O_PAT, O_FLAGS, O_AP, O_NF };

/* ---- the register file ---- */
enum {
    K0, K1, K4, K7, K8, K16, K48, K191, K239, K256, K1536, K1920, K4096, K65535, K65536, KG, KGN, KS, KSN,   /* constants */
    F16 = 24, HAZEK, Y0, Y31,                       /* the frame's (the header) and the band's */
    FLAGS = 28, MM2, FF, SS, AA, PAT,               /* the call's (the reader) */
    V0 = 40, V1 = 44, V2 = 48,                      /* its vertices: cx, cy, cz, w */
    TV = 52,                                        /* a cut's point, the same */
    RT = 56, FR, T16, HOLD, DX1, DY1, DX2, DY2, DZ1, DZ2, DW1, DW2, RD, NA, NB, QA, QB, NQ, MNX, MXX, MNY, MXY,
    TPX0, TPX1, TPY0, TPY1, DD,
    Q0 = 96                                         /* the corners, 8 apart: x, y, iz, w, cz */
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
#define SETX(which, v)       I(G_SETX, 0, 0, ((which) << 7) | (v))

static const g_src g_prog[] = {
    /* ---- a call: its fields, then its corners (triangle()'s loop), then one or two pieces ---- */
    L("entry"),
    W(G_LD, S_RF, K0, 0, D_RF, NQ),
    SETX(2, Q0),
    OUT(O_MM2, S_RF, MM2), OUT(O_F, S_RF, FF), OUT(O_A, S_RF, AA), OUT(O_PAT, S_RF, PAT), OUT(O_FLAGS, S_RF, FLAGS),
    LD(S_RF, V0 + 2), I(G_SUB, S_RF, K256, 0), JMP(C_LT, 0, "slow"),          /* all in front? */
    LD(S_RF, V1 + 2), I(G_SUB, S_RF, K256, 0), JMP(C_LT, 0, "slow"),
    LD(S_RF, V2 + 2), I(G_SUB, S_RF, K256, 0), JMP(C_LT, 0, "slow"),
    SETX(0, V0), CALLL("proj"), SETX(0, V1), CALLL("proj"), SETX(0, V2), CALLL("proj"),
    JMP(C_AL, 0, "pieces"),
    /* corner u = 0, 1, 2 and the edge to w = u + 1: project u if in front; cut the edge if it crosses */
    L("slow"),
    LD(S_RF, V0 + 2), I(G_SUB, S_RF, K256, 0), JMP(C_LT, 0, "u0b"),
    SETX(0, V0), CALLL("proj"),
    LD(S_RF, V1 + 2), I(G_SUB, S_RF, K256, 0), JMP(C_GE, 0, "u1"),
    SETX(0, V0), SETX(1, V1), CALLL("cut"), JMP(C_AL, 0, "u1"),
    L("u0b"),
    LD(S_RF, V1 + 2), I(G_SUB, S_RF, K256, 0), JMP(C_LT, 0, "u1"),
    SETX(0, V1), SETX(1, V0), CALLL("cut"),
    L("u1"),
    LD(S_RF, V1 + 2), I(G_SUB, S_RF, K256, 0), JMP(C_LT, 0, "u1b"),
    SETX(0, V1), CALLL("proj"),
    LD(S_RF, V2 + 2), I(G_SUB, S_RF, K256, 0), JMP(C_GE, 0, "u2"),
    SETX(0, V1), SETX(1, V2), CALLL("cut"), JMP(C_AL, 0, "u2"),
    L("u1b"),
    LD(S_RF, V2 + 2), I(G_SUB, S_RF, K256, 0), JMP(C_LT, 0, "u2"),
    SETX(0, V2), SETX(1, V1), CALLL("cut"),
    L("u2"),
    LD(S_RF, V2 + 2), I(G_SUB, S_RF, K256, 0), JMP(C_LT, 0, "u2b"),
    SETX(0, V2), CALLL("proj"),
    LD(S_RF, V0 + 2), I(G_SUB, S_RF, K256, 0), JMP(C_GE, 0, "ucount"),
    SETX(0, V2), SETX(1, V0), CALLL("cut"), JMP(C_AL, 0, "ucount"),
    L("u2b"),
    LD(S_RF, V0 + 2), I(G_SUB, S_RF, K256, 0), JMP(C_LT, 0, "ucount"),
    SETX(0, V0), SETX(1, V2), CALLL("cut"),
    L("ucount"),
    LD(S_RF, NQ), JMP(C_EQ, 0, "done"),                                      /* all behind */
    L("pieces"),
    SETX(0, 8), SETX(1, 16), CALLL("setup"),
    LD(S_RF, NQ), I(G_SUB, S_RF, K4, 0), JMP(C_NE, 0, "done"),
    SETX(0, 16), SETX(1, 24), CALLL("setup"),
    L("done"),
    I(G_DONE, 0, 0, 0),

    /* ---- project(): the vertex at XA into corner XQ ---- */
    L("proj"),
    LD(S_XA, 2),
    W(G_RCP, 0, 0, 0, D_RF, RT),                                             /* r = recip30(cz) */
    I(G_MUL, S_RF, F16, 0),
    W(G_LD, S_P, 0, SH0, D_RF, FR),                                          /* f16 r */
    I(G_MUL, S_XA, 0, 0),
    I(G_LD, S_P, 0, SH30), I(G_ADD, S_RF, K1920, 0), I(G_MAX, S_RF, KSN, 0), W(G_MIN, S_RF, KS, 0, D_XQ, 0),   /* x (held +-2^19) */
    LD(S_RF, FR), I(G_MUL, S_XA, 1, 0),
    I(G_LD, S_P, 0, SH30), I(G_RSB, S_RF, K1536, 0), I(G_MAX, S_RF, KSN, 0), W(G_MIN, S_RF, KS, 0, D_XQ, 1),  /* y */
    I(G_LD, S_RF, RT, SH6), I(G_MAX, S_RF, K1, 0), W(G_MIN, S_RF, K65535, 0, D_XQ, 2),                       /* iz */
    W(G_LD, S_XA, 3, 0, D_XQ, 3), W(G_LD, S_XA, 2, 0, D_XQ, 4),                                               /* w, cz */
    LD(S_RF, NQ), W(G_ADD, S_RF, K1, 0, D_RF, NQ),
    I(G_INCQ, 0, 0, 0),
    I(G_RET, 0, 0, 0),

    /* ---- cut(): the edge from XA (in front) to XB (behind) at ZNEAR, into TV, then projected ---- */
    L("cut"),
    LD(S_XA, 2), W(G_SUB, S_RF, K256, 0, D_RF, T16),                         /* a.cz - ZNEAR */
    LD(S_XA, 2), I(G_SUB, S_XB, 2, 0), I(G_RCP, 0, 0, 0),                    /* recip30(a.cz - b.cz) */
    I(G_MUL, S_RF, T16, 0),
    /* (while it multiplies) b - a for x, y, w into the point's slots */
    LD(S_XB, 0), W(G_SUB, S_XA, 0, 0, D_RF, TV + 0),
    LD(S_XB, 1), W(G_SUB, S_XA, 1, 0, D_RF, TV + 1),
    LD(S_XB, 3), W(G_SUB, S_XA, 3, 0, D_RF, TV + 3),
    I(G_LD, S_P, 0, SH14), W(G_MIN, S_RF, K65536, 0, D_RF, T16),             /* t16, kept in ACC */
    I(G_MUL, S_RF, TV + 0, 0),
    I(G_LD, S_P, 0, SH16), W(G_ADD, S_XA, 0, 0, D_RF, TV + 0),
    LD(S_RF, T16), I(G_MUL, S_RF, TV + 1, 0),
    I(G_LD, S_P, 0, SH16), W(G_ADD, S_XA, 1, 0, D_RF, TV + 1),
    LD(S_RF, T16), I(G_MUL, S_RF, TV + 3, 0),
    I(G_LD, S_P, 0, SH16), W(G_ADD, S_XA, 3, 0, D_RF, TV + 3),
    W(G_LD, S_RF, K256, 0, D_RF, TV + 2),
    SETX(0, TV),
    JMP(C_AL, 0, "proj"),                                                    /* (its RET is the cut's) */

    /* ---- setup(): corners Q0, Q0 + XA, Q0 + XB; culled, or out to the raster ---- */
    L("setup"),
    LD(S_RF, Q0), I(G_MIN, S_XA, Q0, 0), W(G_MIN, S_XB, Q0, 0, D_RF, MNX),
    LD(S_RF, Q0), I(G_MAX, S_XA, Q0, 0), W(G_MAX, S_XB, Q0, 0, D_RF, MXX),
    LD(S_RF, Q0 + 1), I(G_MIN, S_XA, Q0 + 1, 0), W(G_MIN, S_XB, Q0 + 1, 0, D_RF, MNY),
    LD(S_RF, Q0 + 1), I(G_MAX, S_XA, Q0 + 1, 0), W(G_MAX, S_XB, Q0 + 1, 0, D_RF, MXY),
    /* the guard band */
    LD(S_RF, MNX), I(G_SUB, S_RF, KGN, 0), JMP(C_LT, 0, "pdone"),
    LD(S_RF, KG), I(G_SUB, S_RF, MXX, 0), JMP(C_LT, 0, "pdone"),
    LD(S_RF, MNY), I(G_SUB, S_RF, KGN, 0), JMP(C_LT, 0, "pdone"),
    LD(S_RF, KG), I(G_SUB, S_RF, MXY, 0), JMP(C_LT, 0, "pdone"),
    /* the pixel bounds: off the screen, or the band? */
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
    LD(S_RF, TPY1), I(G_SUB, S_RF, Y0, 0), JMP(C_LT, 0, "pdone"),
    LD(S_RF, Y31), I(G_SUB, S_RF, TPY0, 0), JMP(C_LT, 0, "pdone"),
    /* the differences, then D: facing away or a sliver? */
    LD(S_XA, Q0), W(G_SUB, S_RF, Q0, 0, D_RF, DX1),
    LD(S_XA, Q0 + 1), W(G_SUB, S_RF, Q0 + 1, 0, D_RF, DY1),
    LD(S_XB, Q0), W(G_SUB, S_RF, Q0, 0, D_RF, DX2),
    LD(S_XB, Q0 + 1), W(G_SUB, S_RF, Q0 + 1, 0, D_RF, DY2),
    LD(S_XA, Q0 + 2), W(G_SUB, S_RF, Q0 + 2, 0, D_RF, DZ1),
    LD(S_XB, Q0 + 2), W(G_SUB, S_RF, Q0 + 2, 0, D_RF, DZ2),
    LD(S_XA, Q0 + 3), W(G_SUB, S_RF, Q0 + 3, 0, D_RF, DW1),
    LD(S_XB, Q0 + 3), W(G_SUB, S_RF, Q0 + 3, 0, D_RF, DW2),
    LD(S_RF, DX1), I(G_MUL, S_RF, DY2, 0), W(G_LD, S_P, 0, 0, D_RF, HOLD),
    LD(S_RF, DX2), I(G_MUL, S_RF, DY1, 0), I(G_NOP, 0, 0, 0), LD(S_RF, HOLD), W(G_SUB, S_P, 0, 0, D_RF, DD),
    I(G_SUB, S_RF, K16, 0), JMP(C_LT, 0, "pdone"),
    I(G_ADD, S_RF, K16, 0), W(G_RCP, 0, 0, 0, D_RF, RD),                     /* D again (not read back: the RF write is three behind), rD */
    /* the triangle out: bounds, corners, Z plane */
    OUT(O_PX0, S_RF, TPX0), OUT(O_PX1, S_RF, TPX1), OUT(O_PY0, S_RF, TPY0), OUT(O_PY1, S_RF, TPY1),
    OUT(O_VX0, S_RF, Q0), OUT(O_VY0, S_RF, Q0 + 1), OUT(O_VX1, S_XA, Q0), OUT(O_VY1, S_XA, Q0 + 1),
    OUT(O_VX2, S_XB, Q0), OUT(O_VY2, S_XB, Q0 + 1), OUT(O_IZ0, S_RF, Q0 + 2),
    LD(S_RF, DY2), I(G_MUL, S_RF, DZ1, 0), W(G_LD, S_P, 0, 0, D_RF, HOLD),
    LD(S_RF, DY1), I(G_MUL, S_RF, DZ2, 0), I(G_NOP, 0, 0, 0), LD(S_RF, HOLD), W(G_SUB, S_P, 0, 0, D_RF, NA),
    LD(S_RF, DX1), I(G_MUL, S_RF, DZ2, 0), W(G_LD, S_P, 0, 0, D_RF, HOLD),
    LD(S_RF, DX2), I(G_MUL, S_RF, DZ1, 0), I(G_NOP, 0, 0, 0), LD(S_RF, HOLD), W(G_SUB, S_P, 0, 0, D_RF, NB),
    LD(S_RF, NA), I(G_MUL, S_RF, RD, 0), I(G_LD, S_P, 0, SH14), I(G_OUTA, 0, 0, O_A16),
    LD(S_RF, NB), I(G_MUL, S_RF, RD, 0), I(G_LD, S_P, 0, SH14), I(G_OUTA, 0, 0, O_B16),
    /* the blend plane (mwplane), or the opacity's (a corner's al < 4096), or none */
    LD(S_RF, FLAGS), JMP(C_BS, 5, "pmw"),
    LD(S_RF, Q0 + 3), I(G_MIN, S_XA, Q0 + 3, 0), I(G_MIN, S_XB, Q0 + 3, 0), I(G_SUB, S_RF, K4096, 0),
    JMP(C_GE, 0, "nopl"),
    OUT(O_AP, S_RF, K1), JMP(C_AL, 0, "plane"),
    L("pmw"),
    OUT(O_AP, S_RF, K0),
    L("plane"),
    OUT(O_MW0, S_RF, Q0 + 3),
    LD(S_RF, DY2), I(G_MUL, S_RF, DW1, 0), W(G_LD, S_P, 0, 0, D_RF, HOLD),
    LD(S_RF, DY1), I(G_MUL, S_RF, DW2, 0), I(G_NOP, 0, 0, 0), LD(S_RF, HOLD), W(G_SUB, S_P, 0, 0, D_RF, QA),
    LD(S_RF, DX1), I(G_MUL, S_RF, DW2, 0), W(G_LD, S_P, 0, 0, D_RF, HOLD),
    LD(S_RF, DX2), I(G_MUL, S_RF, DW1, 0), I(G_NOP, 0, 0, 0), LD(S_RF, HOLD), W(G_SUB, S_P, 0, 0, D_RF, QB),
    LD(S_RF, QA), I(G_MUL, S_RF, RD, 0), I(G_LD, S_P, 0, SH14), I(G_OUTA, 0, 0, O_MA16),
    LD(S_RF, QB), I(G_MUL, S_RF, RD, 0), I(G_LD, S_P, 0, SH14), I(G_OUTA, 0, 0, O_MB16),
    JMP(C_AL, 0, "haze"),
    L("nopl"),
    OUT(O_AP, S_RF, K0), OUT(O_MW0, S_RF, K0), OUT(O_MA16, S_RF, K0), OUT(O_MB16, S_RF, K0),
    /* the light and the haze (the corners' depths), to the raster */
    L("haze"),
    LD(S_RF, FLAGS), JMP(C_BS, 6, "nohz"),
    LD(S_RF, Q0 + 4), I(G_ADD, S_XA, Q0 + 4, 0), W(G_ADD, S_XB, Q0 + 4, 0, D_RF, HOLD),
    I(G_NOP, 0, 0, 0), I(G_NOP, 0, 0, 0), I(G_NOP, 0, 0, 0), I(G_LD, S_RF, HOLD, SH8), I(G_MUL, S_RF, HAZEK, 0),
    I(G_LD, S_P, 0, SH8), I(G_ADD, S_RF, SS, 0), JMP(C_AL, 0, "lt"),
    L("nohz"),
    LD(S_RF, SS),
    L("lt"),
    I(G_MIN, S_RF, K48, 0), I(G_OUTA, 0, 0, O_S),
    I(G_RAST, 0, 0, 0),
    L("pdone"),
    I(G_RET, 0, 0, 0),
};
#define G_NSRC ((int)(sizeof g_prog / sizeof g_prog[0]))

/* the assembled program */
#define G_MAXPC 512
typedef struct { int op, sm, sa, wen, dm, da, imm; } g_ins;
static g_ins g_code[G_MAXPC];
static int g_ncode = -1, g_entry, g_pr_lo = -1, g_pr_hi = -1;   /* (project()'s words, for measuring) */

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
        if (s->op == G_J || s->op == G_CALL) c->imm = (s->cond << 9) | g_label(s->to);
    }
    g_ncode = pc;
    g_entry = g_label("entry");
    g_pr_lo = g_label("proj"); g_pr_hi = g_label("cut");
}
/* one 36-bit word */
static uint64_t g_word(const g_ins *c) {
    return (uint64_t)c->op << 31 | (uint64_t)c->sm << 29 | (uint64_t)c->sa << 22 | (uint64_t)c->wen << 21
         | (uint64_t)c->dm << 19 | (uint64_t)c->da << 12 | (uint64_t)(c->imm & 0xFFF);
}

/* ---- the machine ---- */
typedef struct {
    int64_t rf[128];
    int64_t acc;
    __int128 p;                     /* (70 bits) */
    int xa, xb, xq, link;
    long cycles;                    /* an estimate: a clock an instruction, the jumps, the waits */
    long pcycles, projs;            /* (measuring) the clocks in project(), the projections */
    int64_t out[O_NF];
} g_mach;
static int64_t g_s48(int64_t v) { return (int64_t)((uint64_t)v << 16) >> 16; }
static int64_t g_sx(int64_t v, int bits) { return (int64_t)((uint64_t)v << (64 - bits)) >> (64 - bits); }

static void g_init(g_mach *m) {
    int i;
    memset(m, 0, sizeof *m);
    for (i = 0; i < 19; i++) m->rf[i] = G_KVAL[i];
}
/* the RF initial contents (the constants), as hx_3d_geo.v loads them */
static int64_t g_rf_init(int a) { return a < 19 ? G_KVAL[a] : 0; }

/* recip30 the way hx_3d_geo.v does it, and its clocks */
static int64_t g_recip(int64_t z, long *clk) {
    int k = 0;
    int64_t m = z, q = 0, rem = 0, t;
    int i;
    while (m >= 8192) { m >>= 4; k += 4; (*clk)++; }
    while (m >= 1024) { m >>= 1; k++; (*clk)++; }
    while (m < 32) { m <<= 4; k -= 4; (*clk)++; }
    while (m < 512) { m <<= 1; k--; (*clk)++; }
    for (i = 20; i >= 0; i--) { rem = rem << 1 | (i == 20); if (rem >= m) { rem -= m; q |= (int64_t)1 << i; } }
    *clk += 12;                                         /* 2 bits a clock */
    t = q;
    for (i = 10 - k; i >= 4; i -= 4) { t <<= 4; (*clk)++; }
    for (; i > 0; i--) { t <<= 1; (*clk)++; }
    for (i = 10 - k; i <= -4; i += 4) { t >>= 4; (*clk)++; }
    for (; i < 0; i++) { t >>= 1; (*clk)++; }
    return t;
}

typedef void (*g_rast_fn)(const g_mach *m, void *ctx);
static int g_strict = 1;            /* the pipeline's rules checked */

/* run the program for one call (the reader has written its fields); each RAST calls rast */
static void g_run(g_mach *m, g_rast_fn rast, void *ctx) {
    int pc, steps = 0, w1 = -1, w2 = -1, w3 = -1, x1 = 0, x2 = 0, pbusy = 0;
    long mul_at = -100;
    g_assemble();
    pc = g_entry;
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
            if (m->cycles < mul_at + 5) m->cycles = mul_at + 5;
            s = m->p; pbusy = 0;
        } else if (c->op != G_J && c->op != G_CALL && c->op != G_SETX) {
            sa = (c->sa + (c->sm == S_XA ? m->xa : c->sm == S_XB ? m->xb : 0)) & 127;
            if (g_strict && ((((x1 | x2) & 1) && c->sm == S_XA) || (((x1 | x2) & 2) && c->sm == S_XB))) {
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
            m->p = (__int128)g_sx(m->acc, 40) * g_sx((int64_t)s, 28); pbusy = 1; mul_at = m->cycles;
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
            if (t) { next = c->imm & 511; m->cycles += 2; }
            break;
        }
        case G_CALL: m->link = pc + 1; next = c->imm & 511; m->cycles += 2; break;
        case G_RET: next = m->link; m->cycles += 2; break;
        case G_OUT: m->out[c->imm & 31] = s; break;
        case G_OUTA: m->out[c->imm & 31] = m->acc; break;
        case G_RAST: rast(m, ctx); break;
        case G_DONE: return;
        case G_SETX:
            if (((c->imm >> 7) & 3) == 0) { m->xa = c->imm & 127; xnow = 1; }
            else if (((c->imm >> 7) & 3) == 1) { m->xb = c->imm & 127; xnow = 2; }
            else m->xq = c->imm & 127;
            break;
        case G_INCQ: m->xq = (m->xq + 8) & 127; break;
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
            wa = (c->da + (c->dm == D_XA ? m->xa : c->dm == D_XB ? m->xb : c->dm == D_XQ ? m->xq : 0)) & 127;
            m->rf[wa] = m->acc;
        }
        w3 = w2; w2 = w1; w1 = wa;
        x2 = x1; x1 = xnow;
        if (next != pc + 1) { w1 = w2 = w3 = -1; x1 = x2 = 0; }   /* a taken jump: the two behind it dropped */
        if (pc >= g_pr_lo && pc < g_pr_hi) m->pcycles += m->cycles - c0;
        pc = next;
    }
}

/* a call's fields into the RF, as the reader writes them; the frame's and the band's values */
static void g_load_call(g_mach *m, const uint8_t *r) {
    int k;
    m->rf[FLAGS] = r[1]; m->rf[MM2] = r[2]; m->rf[FF] = r[3]; m->rf[SS] = r[4]; m->rf[AA] = r[5]; m->rf[PAT] = r[6];
    for (k = 0; k < 3; k++) {
        m->rf[V0 + 4 * k]     = r3b_s(r + 8 + 11 * k, 3);
        m->rf[V0 + 4 * k + 1] = r3b_s(r + 11 + 11 * k, 3);
        m->rf[V0 + 4 * k + 2] = r3b_s(r + 14 + 11 * k, 3);
        m->rf[V0 + 4 * k + 3] = r3b_s(r + 17 + 11 * k, 2);
    }
}
static void g_load_frame(g_mach *m, int f16, int haze_k) { m->rf[F16] = f16; m->rf[HAZEK] = haze_k; }
static void g_load_band(g_mach *m, int y0, int y31) { m->rf[Y0] = y0; m->rf[Y31] = y31; }

/* the raster's registers as a set-up triangle (their widths) */
static void g_tri(const g_mach *m, r3b_tri *t) {
    const int64_t *o = m->out;
    t->px0 = (int)(o[O_PX0] & 255); t->px1 = (int)(o[O_PX1] & 255); t->py0 = (int)(o[O_PY0] & 255); t->py1 = (int)(o[O_PY1] & 255);
    t->x[0] = g_sx(o[O_VX0], 24); t->y[0] = g_sx(o[O_VY0], 24); t->x[1] = g_sx(o[O_VX1], 24); t->y[1] = g_sx(o[O_VY1], 24);
    t->x[2] = g_sx(o[O_VX2], 24); t->y[2] = g_sx(o[O_VY2], 24);
    t->iz0 = o[O_IZ0] & 65535; t->a16 = g_sx(o[O_A16], 32); t->b16 = g_sx(o[O_B16], 32);
    t->mw0 = g_sx(o[O_MW0], 16); t->ma16 = g_sx(o[O_MA16], 32); t->mb16 = g_sx(o[O_MB16], 32);
    t->s = (int)(o[O_S] & 255); t->m = (int)(o[O_MM2] & 15); t->m2 = (int)((o[O_MM2] >> 4) & 15); t->f = (int)(o[O_F] & 255);
    t->a = (int)(o[O_A] & 255); t->pat = (int)(o[O_PAT] & 255);
    t->terr = (int)(o[O_FLAGS] & 3); t->shadow = (int)((o[O_FLAGS] >> 2) & 3); t->fine = (int)((o[O_FLAGS] >> 4) & 1);
    t->mwplane = (int)((o[O_FLAGS] >> 5) & 1); t->aplane = (int)(o[O_AP] & 1);
}

/* an R3V1 scene rendered with the engine in front of the back end (r3b_render_x's twin) */
typedef struct { int caster, y0; } g_rctx;
static void g_rast_draw(const g_mach *m, void *ctx) {
    const g_rctx *c = (const g_rctx *)ctx;
    r3b_tri t;
    g_tri(m, &t);
    r3b_draw(&t, c->caster, c->y0);
}
static long g_render(const uint8_t *sc, uint32_t len, uint8_t *rec, int par, int nomask) {
    static g_mach m;
    int nd, ns, parity, j, band, i;
    long cyc = 0;
    if (len < R3B_HDR || memcmp(sc, "R3V1", 4)) return -1;
    nd = sc[4] | sc[5] << 8; ns = sc[6] | sc[7] << 8; parity = par < 0 ? sc[8] & 1 : par & 1;
    if (len < R3B_HDR + (uint32_t)(nd + ns) * R3V_REC) return -1;
    g_init(&m);
    g_load_frame(&m, sc[12] | sc[13] << 8, sc[10] | sc[11] << 8);
    for (j = 0; j < 6; j++) {
        g_rctx c;
        band = parity ? (j + 1) % 6 : j;
        c.y0 = band * R3B_BAND;
        g_load_band(&m, c.y0, c.y0 + 31);
        r3b_clear();
        for (i = 0; i < nd + ns; i++) {
            const uint8_t *r = sc + R3B_HDR + (uint32_t)i * R3V_REC;
            if (!nomask && !((r[0] >> band) & 1)) continue;
            c.caster = i >= nd;
            g_load_call(&m, r);
            m.cycles = 0;
            g_run(&m, g_rast_draw, &c);
            cyc += m.cycles;
        }
        r3b_encode(sc + 16, parity, band, rec);
    }
    memcpy(rec + 34560, sc + 256, 256);
    return cyc;
}

#endif
