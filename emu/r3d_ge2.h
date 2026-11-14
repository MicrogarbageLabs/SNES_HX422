/* ============================================================
 *  r3d_ge2.h -- a second geometry engine, to be measured before any RTL
 *  (docs/3d-core.md, "Once a frame, not once a band"): the same register
 *  file, the same reader, the same outputs to the raster and the same
 *  whole-number rules as r3d_geo.h's engine (so the same triangles and
 *  stamps, bit for bit), with another instruction set.
 *
 *  Why: the engine as built gives one result a clock through one
 *  accumulator, a load before most steps and a store after, and one product
 *  in flight. A scaled stamp is ~150 of its instructions for ~149 clocks: the
 *  time is the instructions' count. This machine has no accumulator:
 *
 *    ALU   D = clamp((A op B) >> sh)        op: A, A + B, A - B, min, max
 *    MUL   D = clamp(k + ((A[39:0] x B[27:0] (+ half)) >> sh))
 *          MSU, MAD: the sum so far less or plus this product (48 bits,
 *          as the engine's MSU; a chain of them after a MUL); k: none,
 *          1920 + p, 1536 - p (a projection's)
 *    RCP   D = recip30(A)
 *    BR    to a label if A < B, A >= B, A == B, A != B, a bit of A set/clear
 *    OUT2  two of the raster's fields = A, B
 *    LDX, SETX, INCQ, CALL, RET, RAST, DONE as the engine's
 *
 *  A and B are RF words (plain or indexed by XA, XB, XQ), D an RF word or
 *  none; any result may also go to one of the raster's fields. Clamps are
 *  the few pairs the rules use (constants). Shifts: the engine's, and 24.
 *
 *  Its clocks (hx_3d_ge2.v's pipeline; tb/hx_3d_ge2_tb.v holds the RTL to
 *  them, call by call): an instruction issues a clock; a result lands in the RF
 *  some clocks after its issue and can be read by an instruction issued E_L
 *  later (ALU 5, MUL 9, MSU and MAD 10, RCP 7: a two-stage ALU, the
 *  engine's multiplier behind a shift stage and a constant-and-clamp stage,
 *  its reciprocal, no bypass; with one bypass two fewer each). A taken
 *  branch, a call and a return cost 3 more (2 with the bypass). The RF has
 *  one write port: two results never land in the same clock, nor out of the
 *  program's order on one word; the raster's fields one port: a field a
 *  clock (OUT2's second the clock after its first); no MUL in the clock
 *  after an MSU or MAD (the sum's register). The simulator runs the program
 *  in order and counts the clocks an instruction has to wait for an operand,
 *  a port or the order (the NOPs a real program would carry there).
 *
 *  The program: a call (its corners in front: set up where they are; a
 *  corner behind the near plane: the polygon cut and built in the Q slots,
 *  one or two triangles, as the engine's) and a scaled stamp.
 *
 *  A stamp's tip nearer than ZNEAR isn't this program's (the product's
 *  factors change sides: r in the 28-bit operand, exact for cz >= 8);
 *  the front end makes none.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef R3D_GE2_H
#define R3D_GE2_H
#include "r3d_geo.h"

enum { E_NOP, E_LDA, E_ADD, E_SUB, E_MIN, E_MAX, E_MUL, E_MSU, E_MAD, E_RCP, E_BR, E_CALL, E_RET, E_OUT2, E_RAST, E_DONE,
       E_SETX, E_LDX, E_SLOW, E_INCQ };
enum { M_RF, M_XA, M_XB, M_XQ };                                   /* an operand's or a result's word: plain, + XA, + XB, + XQ */
enum { CL_NO, CL_KS, CL_IZ, CL_GE0, CL_LE239, CL_LE191, CL_LE255, CL_LE48 };
enum { PA_NO, PA_X, PA_Y };                                        /* a product's constant: 1920 + p, 1536 - p */
static const int E_SH[8] = { 0, 4, 6, 8, 14, 16, 30, 24 };
enum { SH24 = 7 };
#define E_K5 112                                                   /* constants more (the Q slots' unused words) */
#define KN16 113

/* (a word in the table: its mode and its number in one value; -1 none) */
typedef struct { const char *lab; int op, a, b, sh, rnd, pa, cl, d, of, of2, cond, x; const char *to; } e_src;
#define EL(n)        { .lab = n, .op = -1 }
#define ESYNC        { .op = -2 }                                  /* the next word waits until everything issued has landed (an index
                                                                      re-aimed: what it names now may be in flight under another name) */
#define R_(a)        ((M_RF << 8) | (a))
#define XA_(o)       ((M_XA << 8) | (o))
#define XB_(o)       ((M_XB << 8) | (o))
#define XQ_(o)       ((M_XQ << 8) | (o))
#define NOW          -1                                            /* no RF write */
#define NOF          -1
#define EA(o, A, B, s, c, D, f)       { .op = o, .a = A, .b = B, .sh = s, .cl = c, .d = D, .of = f, .of2 = -1 }
#define EM(o, A, B, s, r, p, c, D, f) { .op = o, .a = A, .b = B, .sh = s, .rnd = r, .pa = p, .cl = c, .d = D, .of = f, .of2 = -1 }
#define ER(A, D, f)                   { .op = E_RCP, .a = A, .b = R_(0), .d = D, .of = f, .of2 = -1 }
#define EB(c, A, B, t)                { .op = E_BR, .a = A, .b = B, .d = -1, .of = -1, .of2 = -1, .cond = c, .to = t }
#define EO2(f1, A, f2, B)             { .op = E_OUT2, .a = A, .b = B, .d = -1, .of = f1, .of2 = f2 }
#define EO1(f1, A)                    { .op = E_OUT2, .a = A, .b = R_(0), .d = -1, .of = f1, .of2 = -1 }
#define ELDX(w, A)                    { .op = E_LDX, .a = A, .b = R_(0), .d = -1, .of = -1, .of2 = -1, .x = w }
#define EOP(o)                        { .op = o, .a = R_(0), .b = R_(0), .d = -1, .of = -1, .of2 = -1 }
#define ECALL(t)                      { .op = E_CALL, .a = R_(0), .b = R_(0), .d = -1, .of = -1, .of2 = -1, .to = t }
#define ESETX(w, v)                   { .op = E_SETX, .a = R_(0), .b = ((((v) >> 7) << 8) | ((v) & 127)), .d = -1, .of = -1, .of2 = -1, .x = w }
#define MULQ(A, B, D)                 EM(E_MUL, A, B, SH0, 0, PA_NO, CL_NO, D, NOF)       /* a plain product */

/* a corner's projection: its words at X_ (cx, cy, cz; x, y, iz written at +3, +4, +5), three scratch words.
   (cx f16) r, where the engine has cx (r f16): the same product (cz >= ZNEAR: r < 2^23) */
#define PROJ(X_, rt, cxf, cyf)                                                                       \
    ER(X_(2), R_(rt), NOF),                                                                          \
    MULQ(X_(0), R_(F16), R_(cxf)), MULQ(X_(1), R_(F16), R_(cyf)),                                    \
    EM(E_MUL, R_(cxf), R_(rt), SH30, 0, PA_X, CL_KS, X_(3), NOF),                                    \
    EM(E_MUL, R_(cyf), R_(rt), SH30, 0, PA_Y, CL_KS, X_(4), NOF),                                    \
    EA(E_LDA, R_(rt), R_(K0), SH6, CL_IZ, X_(5), NOF)

/* setup(): the corners at XQ, XA, XB (cz, x, y, iz at +2..+5), their w in W0, W0 + 3, W0 + 6: culled, or out to
   the raster; then END (a call with its corners in front: DONE; a cut call's: RET). S: its labels' suffix */
#define SETUP(S, END)                                                                                \
    /* out of the band's rows: every corner at or under YHI's row, or every one over YLO's */      \
    EB(C_LT, XQ_(4), R_(YHI), "ra" S), EB(C_LT, XA_(4), R_(YHI), "ra" S), EB(C_LT, XB_(4), R_(YHI), "ra" S), \
    END,                                                                                             \
    EL("ra" S),                                                                                      \
    EB(C_GE, XQ_(4), R_(YLO), "rb" S), EB(C_GE, XA_(4), R_(YLO), "rb" S), EB(C_GE, XB_(4), R_(YLO), "rb" S), \
    END,                                                                                             \
    EL("rb" S),                                                                                      \
    /* facing away or a sliver: D = (x1 - x0)(y2 - y0) - (x2 - x0)(y1 - y0), as its six products (the same     \
       number: no differences to wait for); the bounds meanwhile */                                \
    EM(E_MUL, XA_(3), XB_(4), SH0, 0, PA_NO, CL_NO, NOW, NOF), EM(E_MSU, XA_(3), XQ_(4), SH0, 0, PA_NO, CL_NO, NOW, NOF), \
    EM(E_MSU, XQ_(3), XB_(4), SH0, 0, PA_NO, CL_NO, NOW, NOF), EM(E_MSU, XB_(3), XA_(4), SH0, 0, PA_NO, CL_NO, NOW, NOF), \
    EM(E_MAD, XB_(3), XQ_(4), SH0, 0, PA_NO, CL_NO, NOW, NOF), EM(E_MAD, XQ_(3), XA_(4), SH0, 0, PA_NO, CL_NO, R_(DD), NOF), \
    EA(E_MIN, XQ_(4), XA_(4), SH0, CL_NO, R_(MNY), NOF), EA(E_MAX, XQ_(4), XA_(4), SH0, CL_NO, R_(MXY), NOF), \
    EA(E_MIN, XQ_(3), XA_(3), SH0, CL_NO, R_(MNX), NOF), EA(E_MAX, XQ_(3), XA_(3), SH0, CL_NO, R_(MXX), NOF), \
    EO2(O_VX0, XQ_(3), O_VY0, XQ_(4)),                                                               \
    EA(E_MIN, R_(MNY), XB_(4), SH0, CL_NO, R_(MNY), NOF), EA(E_MAX, R_(MXY), XB_(4), SH0, CL_NO, R_(MXY), NOF), \
    EA(E_MIN, R_(MNX), XB_(3), SH0, CL_NO, R_(MNX), NOF), EA(E_MAX, R_(MXX), XB_(3), SH0, CL_NO, R_(MXX), NOF), \
    EB(C_LT, R_(DD), R_(K16), "pdone" S),                                                            \
    EO2(O_VX1, XA_(3), O_VY1, XA_(4)), EO2(O_VX2, XB_(3), O_VY2, XB_(4)),                            \
    EO2(O_IZ0, XQ_(5), O_IZ1, XA_(5)), EO2(O_IZ2, XB_(5), O_MM2, R_(MM2)),                           \
    EB(C_LT, R_(MNX), R_(KGN), "pdone" S), EB(C_LT, R_(KG), R_(MXX), "pdone" S),                     \
    EB(C_LT, R_(MNY), R_(KGN), "pdone" S), EB(C_LT, R_(KG), R_(MXY), "pdone" S),                     \
    /* the pixel bounds: off the screen? */                                                         \
    EA(E_ADD, R_(MNX), R_(K7), SH4, CL_GE0, R_(TPX0), O_PX0), EA(E_SUB, R_(MXX), R_(K8), SH4, CL_LE239, R_(TPX1), O_PX1), \
    EA(E_ADD, R_(MNY), R_(K7), SH4, CL_GE0, R_(TPY0), O_PY0), EA(E_SUB, R_(MXY), R_(K8), SH4, CL_LE191, R_(TPY1), O_PY1), \
    ER(R_(DD), NOW, O_RD),                                   /* rD (the raster works out the planes) */ \
    EO2(O_F, R_(FF), O_A, R_(AA)), EO2(O_PAT, R_(PAT), O_FLAGS, R_(FLAGS)),                          \
    EB(C_LT, R_(TPX1), R_(TPX0), "pdone" S), EB(C_LT, R_(TPY1), R_(TPY0), "pdone" S),                \
    /* the blend plane (mwplane), or the opacity's (a corner's al < 4096), or none */               \
    EB(C_BS, R_(FLAGS), R_(5), "pmw" S),                                                             \
    EA(E_MIN, R_(W0), R_(W0 + 3), SH0, CL_NO, R_(QB), NOF), EA(E_MIN, R_(QB), R_(W0 + 6), SH0, CL_NO, R_(QB), NOF), \
    EB(C_GE, R_(QB), R_(K4096), "nopl" S),                                                           \
    EO2(O_AP, R_(K1), O_MW0, R_(W0)), EO2(O_MW1, R_(W0 + 3), O_MW2, R_(W0 + 6)),                     \
    EB(C_AL, R_(K0), R_(K0), "haze" S),                                                              \
    EL("pmw" S),                                                                                     \
    EO2(O_AP, R_(K0), O_MW0, R_(W0)), EO2(O_MW1, R_(W0 + 3), O_MW2, R_(W0 + 6)),                     \
    EB(C_AL, R_(K0), R_(K0), "haze" S),                                                              \
    EL("nopl" S),                                                                                    \
    EO2(O_AP, R_(K0), O_MW0, R_(K0)), EO2(O_MW1, R_(K0), O_MW2, R_(K0)),                             \
    /* the light and the haze (the corners' depths) */                                              \
    EL("haze" S),                                                                                    \
    EB(C_BS, R_(FLAGS), R_(6), "nohz" S),                                                            \
    EA(E_ADD, XQ_(2), XA_(2), SH0, CL_NO, R_(HOLD), NOF), EA(E_ADD, R_(HOLD), XB_(2), SH8, CL_NO, R_(HOLD), NOF), \
    EM(E_MUL, R_(HOLD), R_(HAZEK), SH8, 0, PA_NO, CL_NO, R_(QA), NOF),                               \
    EA(E_ADD, R_(QA), R_(SS), SH0, CL_LE48, NOW, O_S),                                               \
    EOP(E_RAST),                                                                                     \
    END,                                                                                             \
    EL("nohz" S),                                                                                    \
    EA(E_LDA, R_(SS), R_(K0), SH0, CL_LE48, NOW, O_S),                                               \
    EOP(E_RAST),                                                                                     \
    EL("pdone" S),                                                                                   \
    END

/* a corner's cz, x, y, iz (at X_) and its w into the Q slot at XQ; XQ on to the next */
#undef QPUT                                                        /* (r3d_geo.h's own, for its program) */
#undef CORNER
#define QPUT(X_, wsrc)                                                                              \
    EA(E_LDA, X_(2), R_(K0), SH0, CL_NO, XQ_(2), NOF), EA(E_LDA, X_(3), R_(K0), SH0, CL_NO, XQ_(3), NOF), \
    EA(E_LDA, X_(4), R_(K0), SH0, CL_NO, XQ_(4), NOF), EA(E_LDA, X_(5), R_(K0), SH0, CL_NO, XQ_(5), NOF), \
    EA(E_LDA, wsrc, R_(K0), SH0, CL_NO, XQ_(6), NOF), EOP(E_INCQ)
/* the slow path's corner u, then the edge u -> w. u in front: projected in place if the cache missed it, then
   into the Q slot. The edge across the near plane: cut (a in front: XA, b behind: XB; their w in WA, WB) */
#define CORNER(u, w, ub, nx, du)                                                                     \
    EB(C_EQ, R_(W0 + 3 * (u) + 2), R_(K0), ub),                                                      \
    ELDX(0, R_(B0 + (u))),                                                                           \
    EB(C_NE, R_(W0 + 3 * (u) + 1), R_(K0), du),                                                      \
    PROJ(XA_, DZ1, DW1, DW2),                                                                        \
    EL(du),                                                                                          \
    QPUT(XA_, R_(W0 + 3 * (u))),                                                                     \
    EB(C_NE, R_(W0 + 3 * (w) + 2), R_(K0), nx),                                                      \
    EA(E_LDA, R_(W0 + 3 * (u)), R_(K0), SH0, CL_NO, R_(WA), NOF), EA(E_LDA, R_(W0 + 3 * (w)), R_(K0), SH0, CL_NO, R_(WB), NOF), \
    ELDX(1, R_(B0 + (w))), ECALL("cut"),                                                             \
    EB(C_AL, R_(K0), R_(K0), nx),                                                                    \
    EL(ub),                                                                                          \
    EB(C_EQ, R_(W0 + 3 * (w) + 2), R_(K0), nx),                                                      \
    EA(E_LDA, R_(W0 + 3 * (w)), R_(K0), SH0, CL_NO, R_(WA), NOF), EA(E_LDA, R_(W0 + 3 * (u)), R_(K0), SH0, CL_NO, R_(WB), NOF), \
    ELDX(0, R_(B0 + (w))), ELDX(1, R_(B0 + (u))), ECALL("cut")
#define TV_(o)       R_(TV + (o))

/* ---- the tree walk's sphere (hx_3d_walk.v; emu/r3d_front.h's r3f_sphere): the node's words at SPH_NB + nX..,
   the frame's constants at SPH_CB + cCX.., the state out as the field O_F. The sphere's own measure: r3d_ge2sph ---- */
#define SPH_NB 128
#define SPH_CB 448
#define SPH_N(k)  XA_(k)
#define SPH_C(k)  XB_(k)
#define SPH_ALU(o, a, b, cl, d)  EA(o, a, b, SH0, cl, d, NOF)
#define SPH_MUL(a, b, sh, d)     EM(E_MUL, a, b, sh, 0, PA_NO, CL_NO, d, NOF)
#define SPH_MULN(a, b)           EM(E_MUL, a, b, SH0, 0, PA_NO, CL_NO, NOW, NOF)
#define SPH_CH(o, a, b, sh, d)   EM(o, a, b, sh, 0, PA_NO, CL_NO, d, NOF)
enum { nX0, nX1, nZ0, nZ1, nLO, nHI, nMRG, nST, nDX0, nDX1, nDZ0, nDZ1, nNX, nNZ, nS0, nS1, nS2, nS3, nQX, nQZ, nD2F, nD2N, nTF, nTN, nYLO, nYHI,
       nT1, nT2, nT3, nT4, nT5, nT6, nT7, nMX, nMZ, nMY, nEX, nEZ, nE, nEH, nRA, nBIG, nSM, nR, nVX, nZ1R, nVY, nVZ, nA, nB, nC, nD, nR1, nR2,
       nU, nW, nP, nQ, nO0, nO1, nO2, nO3, nO4, nI0, nI1, nI2, nI3, nI4 };
enum { cCX, cCZ, cCY, cHS, cSY, cCYAW, cSP, cCP, cCURV, cFALL, cFR2, cF, c121, c97, cS121, cS97, cK1, cNK1, cK2, cNK2, cZN, c92682, c27146, cTWO };
static const e_src e_prog[] = {
    /* ---- a call, all three corners in front; a corner the cache missed is projected into its words ---- */
    EL("entry"),
    ELDX(2, R_(B0)), ELDX(0, R_(B1)), ELDX(1, R_(B2)),                       /* XQ, XA, XB at the corners */
    EB(C_EQ, R_(W0 + 2), R_(K0), "slow"), EB(C_EQ, R_(W0 + 5), R_(K0), "slow"), EB(C_EQ, R_(W0 + 8), R_(K0), "slow"),
    EB(C_EQ, R_(W0 + 1), R_(K0), "m0"),
    EL("h0"),
    EB(C_EQ, R_(W0 + 4), R_(K0), "m1"),
    EL("h1"),
    EB(C_EQ, R_(W0 + 7), R_(K0), "m2"),
    EL("h2"),
    SETUP("", EOP(E_DONE)),
    /* (a corner the cache missed) */
    EL("m0"), PROJ(XQ_, DZ1, DW1, DW2), EB(C_AL, R_(K0), R_(K0), "h0"),
    EL("m1"), PROJ(XA_, DZ2, NA, NB),   EB(C_AL, R_(K0), R_(K0), "h1"),
    EL("m2"), PROJ(XB_, QA, QB, NQ),    EB(C_AL, R_(K0), R_(K0), "h2"),

    /* ---- a corner behind the near plane (the engine's slow path): all behind, nothing; else the polygon in
       front built in the Q slots (each laid out as a corner's words: cz, x, y, iz at +2..+5, its w at +6): corner
       u if in front, then the edge u -> w's point at ZNEAR if it crosses; set up as one triangle, or two ---- */
    EL("slow"),
    EB(C_NE, R_(W0 + 2), R_(K0), "sl1"), EB(C_NE, R_(W0 + 5), R_(K0), "sl1"), EB(C_NE, R_(W0 + 8), R_(K0), "sl1"),
    EOP(E_DONE),
    EL("sl1"),
    ESETX(2, Q0),
    EA(E_ADD, R_(W0 + 2), R_(W0 + 5), SH0, CL_NO, R_(NQ), NOF), EA(E_ADD, R_(NQ), R_(W0 + 8), SH0, CL_NO, R_(NQ), NOF),   /* the corners in front: 1 or 2 */
    CORNER(0, 1, "c0b", "c1", "d0"),
    EL("c1"),
    CORNER(1, 2, "c1b", "c2", "d1"),
    EL("c2"),
    CORNER(2, 0, "c2b", "c3", "d2"),
    EL("c3"),
    /* the polygon's first three corners, their w where setup reads them */
    ESYNC,
    EA(E_LDA, R_(Q0 + 6), R_(K0), SH0, CL_NO, R_(W0), NOF), EA(E_LDA, R_(Q0 + 14), R_(K0), SH0, CL_NO, R_(W0 + 3), NOF),
    EA(E_LDA, R_(Q0 + 22), R_(K0), SH0, CL_NO, R_(W0 + 6), NOF),
    ESETX(2, Q0), ESETX(0, Q0 + 8), ESETX(1, Q0 + 16),
    ESYNC,
    ECALL("setup_s"),
    EB(C_BC, R_(NQ), R_(1), "sdone"),                                        /* one in front: three corners */
    EA(E_LDA, R_(Q0 + 22), R_(K0), SH0, CL_NO, R_(W0 + 3), NOF), EA(E_LDA, R_(Q0 + 30), R_(K0), SH0, CL_NO, R_(W0 + 6), NOF),
    ESETX(0, Q0 + 16), ESETX(1, Q0 + 24),
    ESYNC,
    ECALL("setup_s"),
    EL("sdone"),
    EOP(E_DONE),
    EL("setup_s"),
    SETUP("_s", EOP(E_RET)),
    /* cut(): the edge from XA (in front) to XB (behind), their w in WA, WB: its point at ZNEAR (TV, its w TW),
       projected, into the Q slot */
    EL("cut"),
    ESYNC,
    EA(E_SUB, XA_(2), R_(K256), SH0, CL_NO, R_(T16), NOF),                   /* a.cz - ZNEAR */
    EA(E_SUB, XA_(2), XB_(2), SH0, CL_NO, R_(RT), NOF),                      /* a.cz - b.cz */
    EA(E_SUB, XB_(0), XA_(0), SH0, CL_NO, R_(TV + 0), NOF), EA(E_SUB, XB_(1), XA_(1), SH0, CL_NO, R_(TV + 1), NOF),   /* b - a: x, y, w */
    EA(E_SUB, R_(WB), R_(WA), SH0, CL_NO, R_(TW), NOF),
    ER(R_(RT), R_(FR), NOF),
    EM(E_MUL, R_(FR), R_(T16), SH14, 0, PA_NO, CL_NO, R_(T16), NOF),         /* t16 */
    EA(E_MIN, R_(T16), R_(K65536), SH0, CL_NO, R_(T16), NOF),
    EM(E_MUL, R_(T16), R_(TV + 0), SH16, 0, PA_NO, CL_NO, R_(TV + 0), NOF),  /* a + t (b - a) */
    EM(E_MUL, R_(T16), R_(TV + 1), SH16, 0, PA_NO, CL_NO, R_(TV + 1), NOF),
    EM(E_MUL, R_(T16), R_(TW), SH16, 0, PA_NO, CL_NO, R_(TW), NOF),
    EA(E_ADD, R_(TV + 0), XA_(0), SH0, CL_NO, R_(TV + 0), NOF), EA(E_ADD, R_(TV + 1), XA_(1), SH0, CL_NO, R_(TV + 1), NOF),
    EA(E_ADD, R_(TW), R_(WA), SH0, CL_NO, R_(TW), NOF),
    EA(E_LDA, R_(K256), R_(K0), SH0, CL_NO, R_(TV + 2), NOF),
    PROJ(TV_, DZ1, DW1, DW2),
    QPUT(TV_, R_(TW)),
    EOP(E_RET),

    /* ---- a scaled stamp's record (r3v_stamp is the rule; the engine's "stamp" has the registers) ---- */
    EL("stamp"),
    ER(R_(P0 + 8), R_(RD), NOF),                                             /* recip30(the crown's depth) */
    ER(R_(P0 + 2), R_(RT), NOF),                                             /* the tip's */
    MULQ(R_(SKH), R_(SS), R_(DZ1)), MULQ(R_(SKW), R_(AA), R_(DZ2)),          /* KH ht8, KW w8 */
    MULQ(R_(P0 + 1), R_(F16), R_(DW2)), MULQ(R_(P0), R_(F16), R_(DW1)),      /* cy f16, cx f16 */
    EA(E_ADD, R_(P0 + 8), R_(P0 + 8), SH0, CL_NO, R_(HOLD), NOF),
    EO2(O_MM2, R_(MM2), O_F, R_(FF)), EO2(O_FLAGS, R_(FLAGS), O_MW0, R_(W0)),
    EM(E_MUL, R_(RD), R_(F16X), SH30, 0, PA_NO, CL_NO, R_(T16), NOF),        /* pixels a cell, 16ths */
    EA(E_LDA, R_(RD), R_(K0), SH6, CL_IZ, NOW, O_IZ0),                       /* its depth */
    EM(E_MUL, R_(DW2), R_(RT), SH30, 0, PA_Y, CL_KS, R_(MNY), NOF),          /* the tip's y, x */
    EM(E_MUL, R_(DW1), R_(RT), SH30, 0, PA_X, CL_KS, R_(P0 + 3), NOF),
    EA(E_ADD, R_(HOLD), R_(P0 + 8), SH8, CL_NO, R_(HOLD), NOF),              /* (3 x the depth) >> 8, for the haze */
    EO2(O_MW1, R_(W0 + 1), O_MW2, R_(W0 + 3)), EO2(O_S, R_(W0 + 4), O_A, R_(W0 + 6)),
    EM(E_MUL, R_(DZ1), R_(T16), SH24, 1, PA_NO, CL_LE255, R_(DY2), O_IZ1),   /* its rows, its columns */
    EM(E_MUL, R_(DZ2), R_(T16), SH24, 1, PA_NO, CL_LE255, R_(DX2), NOF),
    EM(E_MUL, R_(HOLD), R_(HAZEK), SH8, 0, PA_NO, CL_LE48, NOW, O_PAT),      /* the haze (the raster adds it) */
    EA(E_ADD, R_(MNY), R_(K8), SH4, CL_NO, R_(QA), O_VY0),                   /* its first row (a master's tip is in its first) */
    EA(E_LDA, R_(P0 + 3), R_(K0), SH4, CL_NO, R_(TPY0), NOF),                /* the tip's column */
    EA(E_ADD, R_(P0 + 3), R_(KN16), SH4, CL_NO, R_(NA), NOF),                /* and the one before it */
    EB(C_LT, R_(Y31), R_(QA), "st_done"),                                    /* under the band */
    EA(E_SUB, R_(QA), R_(K1), SH0, CL_NO, R_(NQ), NOF),
    EB(C_LT, R_(DY2), R_(K1), "st_done"),
    EB(C_LT, R_(DX2), R_(K1), "st_done"),
    ER(R_(DY2), R_(DX1), NOF), ER(R_(DX2), R_(DY1), NOF),                    /* (for the texel steps) */
    EM(E_MUL, R_(DX2), R_(SACQ), SH0, 0, PA_NO, CL_NO, NOW, NOF),            /* columns x the tip's place + a half */
    EM(E_MSU, R_(K1), R_(KN32768), SH16, 0, PA_NO, CL_NO, R_(QB), NOF),
    EA(E_ADD, R_(NQ), R_(DY2), SH0, CL_NO, R_(NB), NOF),                     /* its last row (the crown's) */
    EA(E_ADD, R_(NA), R_(DX2), SH0, CL_NO, R_(MXX), NOF),                    /* (the tip's column + columns - 1) */
    EB(C_BC, R_(FF), R_(2), "st_nt"),                                      /* the trunk: its bit, a crown of 5 rows, its foot in front */
    EB(C_LT, R_(DY2), R_(E_K5), "st_nt"),
    EB(C_LT, R_(P0 + 14), R_(K256), "st_nt"),
    ER(R_(P0 + 14), R_(RT), NOF),
    MULQ(R_(P0 + 12), R_(F16), R_(DW1)), MULQ(R_(P0 + 13), R_(F16), R_(DW2)),
    MULQ(R_(RT), R_(F16), R_(FR)),
    EM(E_MUL, R_(DW1), R_(RT), SH30, 0, PA_X, CL_KS, R_(P0 + 15), NOF),
    EM(E_MUL, R_(DW2), R_(RT), SH30, 0, PA_Y, CL_KS, R_(P0 + 16), NOF),
    EM(E_MUL, R_(FR), R_(K48), SH30, 0, PA_NO, CL_NO, R_(DZ1), NOF),         /* its half width: 48 f16 r >> 30 */
    EA(E_SUB, R_(P0 + 16), R_(K8), SH4, CL_NO, R_(TPY1), O_VY1),             /* its last row */
    EA(E_SUB, R_(P0 + 15), R_(DZ1), SH0, CL_NO, R_(TPX0), NOF), EA(E_ADD, R_(P0 + 15), R_(DZ1), SH0, CL_NO, R_(TPX1), NOF),
    EA(E_MAX, R_(TPY1), R_(NB), SH0, CL_NO, R_(NB), NOF),                    /* the stamp's */
    EA(E_ADD, R_(TPX0), R_(K8), SH4, CL_NO, R_(TPX0), NOF), EA(E_SUB, R_(TPX1), R_(K8), SH4, CL_NO, R_(TPX1), NOF),
    EB(C_GE, R_(TPX1), R_(TPX0), "st_px"),
    EA(E_LDA, R_(P0 + 15), R_(K0), SH4, CL_NO, R_(TPX0), NOF), EA(E_LDA, R_(P0 + 15), R_(K0), SH4, CL_NO, R_(TPX1), NOF),   /* narrower than a pixel: its foot's column */
    EL("st_px"),
    EB(C_LT, R_(NB), R_(Y0), "st_done"),                                     /* over the band */
    EM(E_MUL, R_(DX1), R_(SROWS), SH14, 0, PA_NO, CL_NO, NOW, O_RD),         /* the texels a row, a column */
    EM(E_MUL, R_(DY1), R_(SMW), SH14, 0, PA_NO, CL_NO, NOW, O_VY2),
    EA(E_LDA, R_(QA), R_(K0), SH0, CL_GE0, NOW, O_PY0), EA(E_LDA, R_(NB), R_(K0), SH0, CL_LE191, NOW, O_PY1),
    EA(E_SUB, R_(TPY0), R_(QB), SH0, CL_GE0, R_(MNX), O_PX0),                /* its first column, on the screen and as it is; its last */
    EA(E_SUB, R_(MXX), R_(QB), SH0, CL_LE239, R_(DD), O_PX1),
    EA(E_SUB, R_(TPY0), R_(QB), SH0, CL_NO, NOW, O_VX0),
    EO2(O_VX1, R_(TPX0), O_VX2, R_(TPX1)),
    EB(C_LT, R_(DD), R_(MNX), "st_done"),                                    /* off the screen's sides */
    EOP(E_RAST),
    EL("st_done"),
    EOP(E_DONE),
    EL("st_nt"),                                                             /* no trunk: columns 1 to 0 */
    EA(E_LDA, R_(K1), R_(K0), SH0, CL_NO, R_(TPX0), NOF), EA(E_LDA, R_(K0), R_(K0), SH0, CL_NO, R_(TPX1), NOF),
    EO1(O_VY1, R_(K0)),
    EB(C_AL, R_(K0), R_(K0), "st_px"),
    /* ---- the tree walk's sphere ---- */
    EL("sph"), ESETX(0, SPH_NB), ESETX(1, SPH_CB),
    SPH_ALU(E_SUB, SPH_N(nX0), SPH_C(cCX), CL_NO, SPH_N(nDX0)), SPH_ALU(E_SUB, SPH_N(nX1), SPH_C(cCX), CL_NO, SPH_N(nDX1)),
    SPH_ALU(E_SUB, SPH_N(nZ0), SPH_C(cCZ), CL_NO, SPH_N(nDZ0)), SPH_ALU(E_SUB, SPH_N(nZ1), SPH_C(cCZ), CL_NO, SPH_N(nDZ1)),
    SPH_MUL(SPH_N(nLO), SPH_C(cHS), SH0, SPH_N(nYLO)), SPH_MUL(SPH_N(nHI), SPH_C(cHS), SH0, SPH_N(nYHI)),
    /* the nearest point, the squares: the farthest's and the nearest's distances squared */
    SPH_ALU(E_MIN, SPH_N(nDX1), R_(K0), CL_NO, SPH_N(nT1)), SPH_ALU(E_MIN, SPH_N(nDZ1), R_(K0), CL_NO, SPH_N(nT2)),
    SPH_MUL(SPH_N(nDX0), SPH_N(nDX0), SH0, SPH_N(nS0)), SPH_MUL(SPH_N(nDX1), SPH_N(nDX1), SH0, SPH_N(nS1)),
    SPH_MUL(SPH_N(nDZ0), SPH_N(nDZ0), SH0, SPH_N(nS2)), SPH_MUL(SPH_N(nDZ1), SPH_N(nDZ1), SH0, SPH_N(nS3)),
    SPH_ALU(E_MAX, SPH_N(nDX0), SPH_N(nT1), CL_NO, SPH_N(nNX)), SPH_ALU(E_MAX, SPH_N(nDZ0), SPH_N(nT2), CL_NO, SPH_N(nNZ)),
    SPH_ALU(E_ADD, SPH_N(nDX0), SPH_N(nDX1), CL_NO, SPH_N(nMX)), SPH_ALU(E_ADD, SPH_N(nDZ0), SPH_N(nDZ1), CL_NO, SPH_N(nMZ)),
    SPH_ALU(E_SUB, SPH_N(nDX1), SPH_N(nDX0), CL_NO, SPH_N(nEX)), SPH_ALU(E_SUB, SPH_N(nDZ1), SPH_N(nDZ0), CL_NO, SPH_N(nEZ)),
    SPH_ALU(E_SUB, SPH_N(nYLO), SPH_C(cCY), CL_NO, SPH_N(nYLO)), SPH_ALU(E_SUB, SPH_N(nYHI), SPH_C(cCY), CL_NO, SPH_N(nYHI)),
    SPH_MULN(SPH_N(nNX), SPH_N(nNX)), SPH_CH(E_MAD, SPH_N(nNZ), SPH_N(nNZ), SH0, SPH_N(nD2N)),
    SPH_ALU(E_MAX, SPH_N(nS0), SPH_N(nS1), CL_NO, SPH_N(nQX)), SPH_ALU(E_MAX, SPH_N(nS2), SPH_N(nS3), CL_NO, SPH_N(nQZ)),
    SPH_ALU(E_MAX, SPH_N(nEX), SPH_N(nEZ), CL_NO, SPH_N(nE)),
    /* the turn of twice the middle's x and z meanwhile */
    SPH_MULN(SPH_N(nMX), SPH_C(cCYAW)), SPH_CH(E_MSU, SPH_N(nMZ), SPH_C(cSY), SH14, SPH_N(nVX)),
    SPH_ALU(E_ADD, SPH_N(nQX), SPH_N(nQZ), CL_NO, SPH_N(nD2F)),
    SPH_MULN(SPH_N(nMX), SPH_C(cSY)), SPH_CH(E_MAD, SPH_N(nMZ), SPH_C(cCYAW), SH14, SPH_N(nZ1R)),
    SPH_ALU(E_SUB, SPH_N(nD2N), SPH_C(cFR2), CL_GE0, SPH_N(nTN)),
    SPH_MUL(SPH_N(nE), SPH_C(c92682), SH16, SPH_N(nRA)), SPH_MUL(SPH_N(nD2N), SPH_C(cCURV), SH24, SPH_N(nT5)),
    SPH_ALU(E_SUB, SPH_N(nD2F), SPH_C(cFR2), CL_GE0, SPH_N(nTF)),
    SPH_MUL(SPH_N(nD2F), SPH_C(cCURV), SH24, SPH_N(nT3)), SPH_MUL(SPH_N(nTN), SPH_C(cFALL), SH24, SPH_N(nT6)),
    SPH_MUL(SPH_N(nTF), SPH_C(cFALL), SH24, SPH_N(nT4)),
    SPH_ALU(E_ADD, SPH_N(nRA), SPH_C(cTWO), CL_NO, SPH_N(nRA)),
    SPH_ALU(E_SUB, SPH_N(nYHI), SPH_N(nT5), CL_NO, SPH_N(nYHI)), SPH_ALU(E_SUB, SPH_N(nYLO), SPH_N(nT3), CL_NO, SPH_N(nYLO)),
    SPH_ALU(E_SUB, SPH_N(nYHI), SPH_N(nT6), CL_NO, SPH_N(nYHI)), SPH_ALU(E_SUB, SPH_N(nYLO), SPH_N(nT4), CL_NO, SPH_N(nYLO)),
    SPH_ALU(E_ADD, SPH_N(nYLO), SPH_N(nYHI), CL_NO, SPH_N(nMY)), SPH_ALU(E_SUB, SPH_N(nYHI), SPH_N(nYLO), CL_NO, SPH_N(nEH)),
    /* twice the radius; the turn's other half */
    SPH_ALU(E_MIN, SPH_N(nRA), SPH_N(nEH), CL_NO, SPH_N(nSM)), SPH_ALU(E_MAX, SPH_N(nRA), SPH_N(nEH), CL_NO, SPH_N(nBIG)),
    SPH_MULN(SPH_N(nMY), SPH_C(cCP)), SPH_CH(E_MAD, SPH_N(nZ1R), SPH_C(cSP), SH14, SPH_N(nVY)),
    SPH_ALU(E_ADD, SPH_N(nBIG), SPH_N(nMRG), CL_NO, SPH_N(nBIG)),
    SPH_MULN(SPH_N(nZ1R), SPH_C(cCP)), SPH_CH(E_MSU, SPH_N(nMY), SPH_C(cSP), SH14, SPH_N(nVZ)),
    SPH_MUL(SPH_N(nSM), SPH_C(c27146), SH16, SPH_N(nT7)),
    SPH_MUL(SPH_N(nVX), SPH_C(cF), SH0, SPH_N(nA)),
    SPH_ALU(E_ADD, SPH_N(nBIG), SPH_N(nT7), CL_NO, SPH_N(nR)),
    SPH_MUL(SPH_N(nVY), SPH_C(cF), SH0, SPH_N(nC)), SPH_MUL(SPH_N(nVZ), SPH_C(c121), SH0, SPH_N(nB)), SPH_MUL(SPH_N(nVZ), SPH_C(c97), SH0, SPH_N(nD)),
    SPH_MUL(SPH_N(nR), SPH_C(cS121), SH0, SPH_N(nR1)), SPH_MUL(SPH_N(nR), SPH_C(cS97), SH0, SPH_N(nR2)),
    /* the middle's values against the sides, less and plus the radius's */
    SPH_ALU(E_ADD, SPH_N(nVZ), SPH_N(nR), CL_NO, SPH_N(nO0)), SPH_ALU(E_SUB, SPH_N(nVZ), SPH_N(nR), CL_NO, SPH_N(nI0)),
    SPH_ALU(E_SUB, SPH_N(nA), SPH_N(nB), CL_NO, SPH_N(nU)), SPH_ALU(E_ADD, SPH_N(nA), SPH_N(nB), CL_NO, SPH_N(nW)),
    SPH_ALU(E_SUB, SPH_N(nC), SPH_N(nD), CL_NO, SPH_N(nP)), SPH_ALU(E_ADD, SPH_N(nC), SPH_N(nD), CL_NO, SPH_N(nQ)),
    SPH_ALU(E_SUB, SPH_N(nU), SPH_N(nR1), CL_NO, SPH_N(nO1)), SPH_ALU(E_ADD, SPH_N(nW), SPH_N(nR1), CL_NO, SPH_N(nO2)),
    SPH_ALU(E_SUB, SPH_N(nP), SPH_N(nR2), CL_NO, SPH_N(nO3)), SPH_ALU(E_ADD, SPH_N(nQ), SPH_N(nR2), CL_NO, SPH_N(nO4)),
    SPH_ALU(E_ADD, SPH_N(nU), SPH_N(nR1), CL_NO, SPH_N(nI1)), SPH_ALU(E_SUB, SPH_N(nW), SPH_N(nR1), CL_NO, SPH_N(nI2)),
    SPH_ALU(E_ADD, SPH_N(nP), SPH_N(nR2), CL_NO, SPH_N(nI3)), SPH_ALU(E_SUB, SPH_N(nQ), SPH_N(nR2), CL_NO, SPH_N(nI4)),
    EB(C_LT, SPH_N(nO0), SPH_C(cZN), "sph_o"), EB(C_LT, SPH_C(cK1), SPH_N(nO1), "sph_o"), EB(C_LT, SPH_N(nO2), SPH_C(cNK1), "sph_o"),
    EB(C_LT, SPH_C(cK2), SPH_N(nO3), "sph_o"), EB(C_LT, SPH_N(nO4), SPH_C(cNK2), "sph_o"),
    EB(C_LT, SPH_N(nI0), SPH_C(cZN), "sph_a"), EB(C_LT, SPH_C(cK1), SPH_N(nI1), "sph_a"), EB(C_LT, SPH_N(nI2), SPH_C(cNK1), "sph_a"),
    EB(C_LT, SPH_C(cK2), SPH_N(nI3), "sph_a"), EB(C_LT, SPH_N(nI4), SPH_C(cNK2), "sph_a"),
    EO1(O_F, SPH_C(cTWO)), EOP(E_DONE),
    EL("sph_a"), EO1(O_F, R_(K1)), EOP(E_DONE),
    EL("sph_o"), EO1(O_F, R_(K0)), EOP(E_DONE),
#ifdef E_PROG_EXTRA                                                /* (a kernel being measured, behind the core's program: its words */
    E_PROG_EXTRA                                                   /*  change no address before them; e_start runs it) */
#endif
};
#define E_NSRC ((int)(sizeof e_prog / sizeof e_prog[0]))

typedef struct { int op, am, aa, bm, ba, sh, rnd, pa, cl, dm, da, of, of2, cond, x, to, sy; } e_ins;
static e_ins e_code[1024];
static int e_n = -1, e_entry, e_entry_st, e_entry_sph;
static int e_start = -1;                             /* (measuring: run from this word, not from a call's or a stamp's entry) */
static int e_extra[8], e_nextra;                     /* (measuring: more entries the pads' flow starts from, beside e_start) */
/* (measuring, r3d_ge2two: a run's words as they issue: the clock, the result's distance, whether it writes the
   RF, whether it is a product, one chained onto the sum) */
typedef struct { long t; unsigned char lat, wr, mul, chn; } e_tr;
static e_tr *e_trace;
static int e_ntrace, e_tracecap;
static long e_trace_end;
static double e_pcc[1024], e_pcv[1024];              /* (measuring) each word's clocks and executions */

static int e_label(const char *n) {
    int i, pc = 0;
    for (i = 0; i < E_NSRC; i++) {
        if (e_prog[i].op == -1) { if (!strcmp(e_prog[i].lab, n)) return pc; }
        else if (e_prog[i].op >= 0) pc++;
    }
    fprintf(stderr, "r3d_ge2: no label %s\n", n);
    exit(2);
}
static void e_assemble(void) {
    int i, pc = 0, sy = 0;
    if (e_n >= 0) return;
    for (i = 0; i < E_NSRC; i++) {
        const e_src *s = &e_prog[i];
        e_ins *c;
        if (s->op == -2) sy = 1;
        if (s->op < 0) continue;
        if (pc == 512) { fprintf(stderr, "r3d_ge2: the program is past 512 words\n"); exit(2); }
        c = &e_code[pc++];
        c->sy = sy; sy = 0;
        c->op = s->op; c->am = s->a >> 8; c->aa = s->a & 255; c->bm = s->b >> 8; c->ba = s->b & 255; c->sh = s->sh; c->rnd = s->rnd; c->pa = s->pa;
        c->cl = s->cl; c->dm = s->d < 0 ? -1 : s->d >> 8; c->da = s->d < 0 ? 0 : s->d & 255; c->of = s->of; c->of2 = s->of2; c->cond = s->cond; c->x = s->x;
        c->to = s->to ? e_label(s->to) : 0;
        if (c->aa > 127 || c->ba > 127 || c->da > 127) { fprintf(stderr, "r3d_ge2: word %d addresses past 127 directly\n", pc - 1); exit(2); }
    }
    e_n = pc;
    e_entry = e_label("entry"); e_entry_st = e_label("stamp"); e_entry_sph = e_label("sph");
}
/* one 54-bit word, as hx_3d_ge2.v takes it */
static uint64_t e_word(const e_ins *c, int pad) {
    uint64_t w = (uint64_t)c->op << 49 | (uint64_t)(c->am & 3) << 47 | (uint64_t)(c->aa & 127) << 40
               | (uint64_t)(c->bm & 3) << 38 | (uint64_t)(c->ba & 127) << 31;
    if (c->op == E_BR || c->op == E_CALL) w |= (uint64_t)(c->to & 511) << 21;
    else if (c->op == E_OUT2) w |= (uint64_t)(c->of2 >= 0) << 30 | (uint64_t)((c->of2 >= 0 ? c->of2 : 0) & 31) << 21;
    else if (c->dm >= 0) w |= (uint64_t)1 << 30 | (uint64_t)(c->dm & 3) << 28 | (uint64_t)(c->da & 127) << 21;
    w |= (uint64_t)((c->op == E_BR ? c->cond : c->op == E_LDX || c->op == E_SETX ? c->x : c->sh) & 7) << 18;
    w |= (uint64_t)(c->rnd & 1) << 17 | (uint64_t)(c->pa & 3) << 15 | (uint64_t)(c->cl & 7) << 12;
    if (c->of >= 0) w |= (uint64_t)1 << 11 | (uint64_t)(c->of & 31) << 6;
    w |= (uint64_t)(pad & 15) << 2;
    return w;
}
/* the microcode (512 x 54), the register file's constants (512 x 48) and the entries for hx_3d_ge2.v */
static int e_pad_program(void);
static int e_pad[1024];
static int e_hex(const char *uc, const char *rf, const char *vh) {
    static g_mach m;
    FILE *f;
    int i;
    e_pad_program();
    if (e_n > 512) { fprintf(stderr, "r3d_ge2: the program is past 512 words\n"); return -1; }
    for (i = 0; i < e_n; i++) if (e_pad[i] > 15) { fprintf(stderr, "r3d_ge2: word %d waits %d clocks: past the field's 15\n", i, e_pad[i]); return -1; }
    f = fopen(uc, "w");
    if (!f) return -1;
    for (i = 0; i < 512; i++) fprintf(f, "%014llx\n", (unsigned long long)(i < e_n ? e_word(&e_code[i], e_pad[i]) : 0));
    fclose(f);
    g_init(&m); m.rf[E_K5] = 5; m.rf[KN16] = -16;
    f = fopen(rf, "w");
    if (!f) return -1;
    for (i = 0; i < G_RFN; i++) fprintf(f, "%012llx\n", (unsigned long long)m.rf[i] & 0xFFFFFFFFFFFFULL);
    fclose(f);
    f = fopen(vh, "w");
    if (!f) return -1;
    fprintf(f, "// the second engine's entries (r3d_ge2cost -hex)\nlocalparam [8:0] G2_ENTRY = 9'd%d, G2_ENTRY_ST = 9'd%d, G2_ENTRY_SPH = 9'd%d;\n", e_entry, e_entry_st, e_entry_sph);
    fclose(f);
    return e_n;
}

static void e_profile(FILE *o, double per) {
    int i, j, pc = 0, n = 0, at[128];
    const char *lab[128];
    for (i = 0; i < E_NSRC; i++) { if (e_prog[i].op == -1) { if (n < 128) { at[n] = pc; lab[n] = e_prog[i].lab; n++; } } else if (e_prog[i].op >= 0) pc++; }
    for (i = 0; i < n; i++) {
        int end = i + 1 < n ? at[i + 1] : pc;
        double c = 0;
        if (end == at[i]) continue;
        for (j = at[i]; j < end; j++) c += e_pcc[j];
        fprintf(o, "    %-8s %4d words  %9.0f clocks  entered %8.0f\n", lab[i], end - at[i], c / per, e_pcv[at[i]] / per);
    }
}

/* the clocks' model: a result's latency by kind, a taken branch's and a call's cost, an index's */
typedef struct { int la, lm, ls, lr, brp, jp; } e_lat;
static e_lat e_L = { 5, 9, 10, 7, 3, 3 };
static int e_W = 1;                                 /* instructions issued a clock (2: an estimate of a two-wide machine: one product, one reciprocal
                                                        and one branch a clock, two results landing) */
static long e_waits, e_wport;                        /* (measuring) clocks waited for an operand; for the write port or the order */

static int e_break;                                 /* (r3d_ge2cost -break: a planted fault, which the check must catch) */
static int64_t e_clamp(int64_t r, int cl) {
    switch (cl) {
    case CL_KS:    return r < -524288 ? -524288 : r > 524288 ? 524288 : r;
    case CL_IZ:    return r < 1 ? 1 : r > 65535 ? 65535 : r;
    case CL_GE0:   return r < 0 ? 0 : r;
    case CL_LE239: return r > 239 - e_break ? 239 - e_break : r;
    case CL_LE191: return r > 191 ? 191 : r;
    case CL_LE255: return r > 255 ? 255 : r;
    case CL_LE48:  return r > 48 ? 48 : r;
    default:       return r;
    }
}

static int e_usea(const e_ins *c) {
    return !(c->op == E_NOP || c->op == E_CALL || c->op == E_RET || c->op == E_RAST || c->op == E_DONE || c->op == E_SETX || c->op == E_SLOW || c->op == E_INCQ
             || (c->op == E_BR && c->cond == C_AL));
}
static int e_useb(const e_ins *c) {
    return c->op == E_ADD || c->op == E_SUB || c->op == E_MIN || c->op == E_MAX || c->op == E_MUL || c->op == E_MSU || c->op == E_MAD
           || (c->op == E_BR && c->cond != C_AL && c->cond != C_BS && c->cond != C_BC) || (c->op == E_OUT2 && c->of2 >= 0);
}
static int e_latof(const e_ins *c) {
    return c->op == E_MUL ? e_L.lm : c->op == E_MSU || c->op == E_MAD ? e_L.ls : c->op == E_RCP ? e_L.lr : e_L.la;
}

/* ---- the waits, fixed in the program: e_pad[i], the clocks word i holds back before it issues (hx_3d_ge2.v: its
   wait field), so that on every path to it its operands have landed, the RF's write port and the fields' port
   are free when its result lands, a word's and a field's values land in the program's order, and no MUL follows
   an MSU or MAD by a clock. By the program's flow: at each word, the worst over the ways to it of what is still
   in flight (a word: the clocks until it can be read; the ports: the clocks they are taken), words told apart
   by their mode and number (two modes never name one word in this program; r3d_ge2cost -real runs it so and
   fails on any wait the pads don't cover). RAST and DONE wait for everything to land by themselves ---- */
typedef struct { unsigned char rem[512], orem[O_NF], xrem[3], chain, valid; unsigned wb, ob; } e_st;
static int e_real;                                  /* e_run holds each word back by its pad (e_pad, above), and may wait no more */
static long e_pads;                                 /* (measuring) the clocks held back so */
static void e_st_adv(e_st *s, int k) {
    int i;
#define E_DN(v) ((v) = (unsigned char)((v) > k ? (v) - k : 0))
    for (i = 0; i < 512; i++) E_DN(s->rem[i]);
    for (i = 0; i < O_NF; i++) E_DN(s->orem[i]);
    for (i = 0; i < 3; i++) E_DN(s->xrem[i]);
    E_DN(s->chain);
    s->wb = k < 32 ? s->wb >> k : 0; s->ob = k < 32 ? s->ob >> k : 0;
}
static int e_st_join(e_st *d, const e_st *s) {      /* the worse of the two into d: 1 if d changed */
    int i, ch = 0;
    if (!d->valid) { *d = *s; d->valid = 1; return 1; }
#define E_UP(a, b) do { if ((b) > (a)) { (a) = (b); ch = 1; } } while (0)
    for (i = 0; i < 512; i++) E_UP(d->rem[i], s->rem[i]);
    for (i = 0; i < O_NF; i++) E_UP(d->orem[i], s->orem[i]);
    for (i = 0; i < 3; i++) E_UP(d->xrem[i], s->xrem[i]);
    E_UP(d->chain, s->chain);
    if ((d->wb | s->wb) != d->wb) { d->wb |= s->wb; ch = 1; }
    if ((d->ob | s->ob) != d->ob) { d->ob |= s->ob; ch = 1; }
    return ch;
}
#define E_SYM(mode, addr) ((mode) << 7 | (addr))
static int e_st_ok(const e_st *s, const e_ins *c) {  /* may word c issue now? */
    int lat = e_latof(c);
    if (e_usea(c) && ((c->am != M_RF && s->xrem[c->am - 1]) || s->rem[E_SYM(c->am, c->aa)])) return 0;
    if (e_useb(c) && ((c->bm != M_RF && s->xrem[c->bm - 1]) || s->rem[E_SYM(c->bm, c->ba)])) return 0;
    if (c->dm >= 0 && ((c->dm != M_RF && s->xrem[c->dm - 1]) || ((s->wb >> lat) & 1) || s->rem[E_SYM(c->dm, c->da)] > lat)) return 0;
    if (c->op == E_OUT2) {
        if (((s->ob >> 4) & 1) || s->orem[c->of] > 4) return 0;
        if (c->of2 >= 0 && (((s->ob >> 5) & 1) || s->orem[c->of2] > 5)) return 0;
    } else if (c->of >= 0 && (((s->ob >> (lat + 1)) & 1) || s->orem[c->of] > lat + 1)) return 0;
    if (c->op == E_MUL && s->chain) return 0;
    return 1;
}
static void e_st_apply(e_st *s, const e_ins *c) {   /* word c issued now */
    int lat = e_latof(c);
    if (c->dm >= 0) { s->rem[E_SYM(c->dm, c->da)] = (unsigned char)lat; s->wb |= 1u << lat; }
    if (c->op == E_OUT2) {
        s->orem[c->of] = 4; s->ob |= 1u << 4;
        if (c->of2 >= 0) { s->orem[c->of2] = 5; s->ob |= 1u << 5; }
    } else if (c->of >= 0) { s->orem[c->of] = (unsigned char)(lat + 1); s->ob |= 1u << (lat + 1); }
    if (c->op == E_MSU || c->op == E_MAD) s->chain = 2;
    if (c->op == E_LDX || c->op == E_SETX) s->xrem[c->x] = 3;
    if (c->op == E_INCQ) s->xrem[2] = 3;
}
static int e_st_idle(const e_st *s) {               /* nothing in flight */
    int i;
    for (i = 0; i < 512; i++) if (s->rem[i]) return 0;
    for (i = 0; i < O_NF; i++) if (s->orem[i]) return 0;
    return !(s->xrem[0] | s->xrem[1] | s->xrem[2] | s->chain) && !s->wb && !s->ob;
}
/* the pads, for the distances in e_L: the sum of them (the NOPs a ROM without the wait field would carry) */
static int e_pad_program(void) {
    static e_st in[1024];
    int pc, again, sum = 0, rounds = 0;
    e_assemble();
    for (pc = 0; pc + 1 < e_n; pc++)                 /* (hx_3d_ge2.v: the word behind a RAST loses its operands while the raster is waited for) */
        if (e_code[pc].op == E_RAST && (e_usea(&e_code[pc + 1]) || e_useb(&e_code[pc + 1]))) {
            fprintf(stderr, "r3d_ge2: word %d, after a RAST, reads an RF word\n", pc + 1); exit(2);
        }
    memset(e_pad, 0, sizeof e_pad);
    do {                                            /* (a pad raised: the flow again from the start, so nothing stale is counted) */
        int ch;
        again = 0;
        memset(in, 0, sizeof in);
        in[e_entry].valid = 1; in[e_entry_st].valid = 1; in[e_entry_sph].valid = 1;
        if (e_start >= 0) in[e_start].valid = 1;
        { int q; for (q = 0; q < e_nextra; q++) in[e_extra[q]].valid = 1; }
        if (++rounds > 400) { fprintf(stderr, "r3d_ge2: the pads don't settle\n"); exit(2); }
        do {
            ch = 0;
            for (pc = 0; pc < e_n; pc++) {
                const e_ins *c = &e_code[pc];
                e_st s = in[pc], o;
                int k = 0;
                if (!s.valid) continue;
                e_st_adv(&s, e_pad[pc]);
                while (!e_st_ok(&s, c) || (c->sy && !e_st_idle(&s))) { e_st_adv(&s, 1); if (++k > 60) { fprintf(stderr, "r3d_ge2: word %d can never issue\n", pc); exit(2); } }
                if (k) { e_pad[pc] += k; again = 1; }
                e_st_apply(&s, c);
                if (c->op == E_CALL) {              /* (one link: a return may be to any call's next word) */
                    o = s; e_st_adv(&o, 1 + e_L.jp);
                    ch |= e_st_join(&in[c->to], &o);
                    continue;
                }
                if (c->op == E_RET) {
                    int q;
                    o = s; e_st_adv(&o, 1 + e_L.jp);
                    for (q = 0; q + 1 < e_n; q++) if (e_code[q].op == E_CALL) ch |= e_st_join(&in[q + 1], &o);
                    continue;
                }
                if (c->op == E_DONE || c->op == E_SLOW) continue;
                if (c->op == E_BR) {
                    o = s; e_st_adv(&o, 1 + (c->cond == C_AL ? e_L.jp : e_L.brp));
                    ch |= e_st_join(&in[c->to], &o);
                    if (c->cond == C_AL) continue;
                }
                o = s; e_st_adv(&o, 1);
                if (pc + 1 < e_n) ch |= e_st_join(&in[pc + 1], &o);
            }
        } while (ch && !again);
    } while (again);
    for (pc = 0; pc < e_n; pc++) sum += e_pad[pc];
    return sum;
}

static void e_init(g_mach *m) { g_init(m); m->rf[E_K5] = 5; m->rf[KN16] = -16; }

/* run the program for one call (the reader has written its fields); each RAST calls rast. 0, or 1: the call
   isn't this program's (a corner behind the near plane): nothing done, the caller runs the engine's */
static int e_run(g_mach *m, g_rast_fn rast, void *ctx) {
    static long ready[G_RFN], oready[O_NF], wb[64];
    static int wn[64];
    static long ob[64];
    long t = 0, last = 0, xr[3] = { 0, 0, 0 }, mulc = -1, rcpc = -1, brc = -1, chainc = -5;
    int slot = 0;
    __int128 p = 0;
    int pc, steps = 0, pfresh = 0, i;
    e_assemble();
    memset(ready, 0, sizeof ready); memset(oready, 0, sizeof oready);
    for (i = 0; i < 64; i++) wb[i] = ob[i] = -1;
    pc = e_start >= 0 ? e_start : (m->rf[FLAGS] & 0x80) ? e_entry_st : e_entry;
    for (;;) {
        const e_ins *c = &e_code[pc];
        int usea = c->op != E_NOP && c->op != E_CALL && c->op != E_RET && c->op != E_RAST && c->op != E_DONE && c->op != E_SETX && c->op != E_SLOW;
        int useb = c->op == E_ADD || c->op == E_SUB || c->op == E_MIN || c->op == E_MAX || c->op == E_MUL || c->op == E_MSU || c->op == E_MAD
                   || (c->op == E_BR && c->cond != C_AL && c->cond != C_BS && c->cond != C_BC) || (c->op == E_OUT2 && c->of2 >= 0);
        int aa = 0, ba = 0, da = -1, next = pc + 1, lat = 0;
        int64_t a = 0, b = 0, r = 0;
        long t0 = t, need = t, tin = t;
        int brk = 0;
        if (++steps > 100000) { fprintf(stderr, "r3d_ge2: runaway at %d\n", pc); exit(2); }
        if (c->op == E_BR && c->cond == C_AL) usea = 0;
        if (e_real && e_pad[pc]) { t += e_pad[pc]; e_pads += e_pad[pc]; need = t; tin = t; slot = 0; }
        if (!e_real && c->sy && last > t) { e_waits += last - t; t = last; need = t; tin = t; slot = 0; }
        /* the operands: their words, and the clock they can be read */
#define E_ADDR(mode, off) (((off) + ((mode) == M_XA ? m->xa : (mode) == M_XB ? m->xb : (mode) == M_XQ ? m->xq : 0)) & (G_RFN - 1))
#define E_XWAIT(mode) do { if ((mode) != M_RF && xr[(mode) - 1] > need) need = xr[(mode) - 1]; } while (0)
        if (usea) { E_XWAIT(c->am); aa = E_ADDR(c->am, c->aa); if (ready[aa] > need) need = ready[aa]; a = m->rf[aa]; }
        if (useb) { E_XWAIT(c->bm); ba = E_ADDR(c->bm, c->ba); if (ready[ba] > need) need = ready[ba]; b = m->rf[ba]; }
        if (c->dm >= 0) { E_XWAIT(c->dm); da = E_ADDR(c->dm, c->da); }
        e_waits += need - t; t = need;
        lat = c->op == E_MUL ? e_L.lm : c->op == E_MSU || c->op == E_MAD ? e_L.ls : c->op == E_RCP ? e_L.lr : e_L.la;
        if ((c->op == E_MUL || c->op == E_MSU || c->op == E_MAD) && mulc == t) t++;     /* one of each a clock */
        if (c->op == E_MUL && chainc == t - 1) { t++; e_wport++; }                      /* not in the clock after an MSU or MAD */
        if (c->op == E_RCP && rcpc == t) t++;
        if (c->op == E_BR && brc == t) t++;
        if (da >= 0) {              /* the write port (one result a clock; e_W of them); and a word's writes land in the program's order */
            long t1 = t;
            while ((wb[(t + lat) & 63] == t + lat && wn[(t + lat) & 63] >= e_W) || t + lat < ready[da]) t++;
            e_wport += t - t1;
            if (wb[(t + lat) & 63] != t + lat) { wb[(t + lat) & 63] = t + lat; wn[(t + lat) & 63] = 0; }
            wn[(t + lat) & 63]++;
        }
        if (c->of >= 0 && c->op != E_OUT2) {    /* a result to a field (the clock after it lands): in the order too, and the fields' one port */
            long t1 = t;
            for (;;) {
                if (t + lat + 1 < oready[c->of] || ob[(t + lat + 1) & 63] == t + lat + 1) { t++; continue; }
                if (da >= 0 && t != t1 && ((wb[(t + lat) & 63] == t + lat && wn[(t + lat) & 63] >= e_W) || t + lat < ready[da])) { t++; continue; }
                break;
            }
            if (da >= 0 && t != t1) {       /* (its RF write moved with it) */
                wn[(t1 + lat) & 63]--;
                if (wb[(t + lat) & 63] != t + lat) { wb[(t + lat) & 63] = t + lat; wn[(t + lat) & 63] = 0; }
                wn[(t + lat) & 63]++;
            }
            e_wport += t - t1;
            ob[(t + lat + 1) & 63] = t + lat + 1;
        }
        if (t != tin) slot = 0;
        if (e_real && t != tin) { fprintf(stderr, "r3d_ge2: word %d waits %ld clocks past its pad of %d\n", pc, t - tin, e_pad[pc]); exit(2); }
        if (c->op == E_MUL || c->op == E_MSU || c->op == E_MAD) mulc = t;
        if (e_trace && e_ntrace < e_tracecap) {
            e_tr *q = &e_trace[e_ntrace++];
            q->t = t; q->lat = (unsigned char)lat; q->wr = (unsigned char)(da >= 0 && c->op >= E_LDA && c->op <= E_RCP);
            q->mul = (unsigned char)(c->op == E_MUL || c->op == E_MSU || c->op == E_MAD); q->chn = (unsigned char)(c->op == E_MSU || c->op == E_MAD);
        }
        if (c->op == E_MSU || c->op == E_MAD) chainc = t;
        if (c->op == E_RCP) rcpc = t;
        if (c->op == E_BR) brc = t;
        switch (c->op) {
        case E_NOP: break;
        case E_LDA: r = a; break;
        case E_ADD: r = g_s48(a + b); break;
        case E_SUB: r = g_s48(a - b); break;
        case E_MIN: r = a < b ? a : b; break;
        case E_MAX: r = a > b ? a : b; break;
        case E_MUL: case E_MSU: case E_MAD: {
            __int128 q = (__int128)g_sx(a, 40) * g_sx(b, 28);
            if (c->op != E_MUL) {
                if (!pfresh) { fprintf(stderr, "r3d_ge2: pc %d MSU or MAD with no product before it\n", pc); exit(2); }
                p = (__int128)g_s48(c->op == E_MSU ? (int64_t)p - (int64_t)q : (int64_t)p + (int64_t)q);
            } else p = q;
            pfresh = 1;
            r = (int64_t)((c->rnd ? p + ((__int128)1 << (E_SH[c->sh] - 1)) : p) >> E_SH[c->sh]);
            r = g_s48(r);
            if (c->pa == PA_X) r = g_s48(1920 + r);
            else if (c->pa == PA_Y) r = g_s48(1536 - r);
            break;
        }
        case E_RCP:
            if (a <= 0) { fprintf(stderr, "r3d_ge2: pc %d recip30 of %lld\n", pc, (long long)a); exit(2); }
            { long dummy = 0; r = g_recip(a & (((int64_t)1 << 42) - 1), &dummy); }
            break;
        case E_BR: {
            int tk;
            switch (c->cond) {
            case C_AL: tk = 1; break;
            case C_LT: tk = a < b; break;
            case C_GE: tk = a >= b; break;
            case C_EQ: tk = a == b; break;
            case C_NE: tk = a != b; break;
            case C_BS: tk = (int)((a >> c->ba) & 1); break;
            default:   tk = !((a >> c->ba) & 1); break;
            }
            if (tk) { next = c->to; t += c->cond == C_AL ? e_L.jp : e_L.brp; brk = 1; }
            break;
        }
        case E_CALL: m->link = pc + 1; next = c->to; t += e_L.jp; brk = 1; break;
        case E_RET: next = m->link; t += e_L.jp; brk = 1; break;
        case E_OUT2: {              /* the fields take them four and five clocks on, the port free then; a field's values in the program's order */
            long o = oready[c->of], t1 = t;
            if (c->of2 >= 0 && oready[c->of2] > o + 1) o = oready[c->of2] - 1;
            if (o > t + 4) t = o - 4;
            while (ob[(t + 4) & 63] == t + 4 || (c->of2 >= 0 && ob[(t + 5) & 63] == t + 5)) t++;
            if (t != t1) {
                e_wport += t - t1; slot = 0;
                if (e_real) { fprintf(stderr, "r3d_ge2: word %d (OUT2) waits %ld clocks past its pad\n", pc, t - t1); exit(2); }
            }
            m->out[c->of] = a; oready[c->of] = t + 4; ob[(t + 4) & 63] = t + 4;
            if (c->of2 >= 0) { m->out[c->of2] = b; oready[c->of2] = t + 5; ob[(t + 5) & 63] = t + 5; }
            if (t + (c->of2 >= 0 ? 5 : 4) > last) last = t + (c->of2 >= 0 ? 5 : 4);
            break;
        }
        case E_RAST:
            { long k = t + 3; if (last + 1 > k) k = last + 1; t = k - 1; }   /* in E1 and everything landed; rast_go, the raster's answer the clock after: the next word's issue */
            rast(m, ctx);
            brk = 1;
            break;
        case E_DONE:                              /* busy's clocks: DONE in E1 three after its issue, and everything landed */
            { long k = t + 3; if (last + 1 > k) k = last + 1; t = k; }
            e_trace_end = t;
            m->cycles += t;
            e_pcv[pc]++; e_pcc[pc] += t - t0;
            return 0;
        case E_SETX: case E_LDX: {
            int v = c->op == E_SETX ? (c->bm << 7 | c->ba) : (int)(a & 511);
            if (c->x == 0) m->xa = v; else if (c->x == 1) m->xb = v; else m->xq = v;
            xr[c->x == 0 ? 0 : c->x == 1 ? 1 : 2] = t + 3;
            break;
        }
        case E_INCQ: m->xq = (m->xq + 8) & 511; xr[2] = t + 3; break;
        case E_SLOW:
            return 1;
        default: fprintf(stderr, "r3d_ge2: pc %d op %d\n", pc, c->op); exit(2);
        }
        if (c->op >= E_LDA && c->op <= E_RCP) {
            if (c->op != E_MUL && c->op != E_MSU && c->op != E_MAD) r = g_s48(r >> E_SH[c->sh]);
            r = e_clamp(r, c->cl);
            if (da >= 0) { m->rf[da] = r; ready[da] = t + lat; }
            if (c->of >= 0) { m->out[c->of] = r; oready[c->of] = t + lat + 1; }
            if (da >= 0 && t + lat > last) last = t + lat;
            if (c->of >= 0 && t + lat + 1 > last) last = t + lat + 1;
        }
        if (brk || ++slot >= e_W) { t++; slot = 0; }
        e_pcv[pc]++; e_pcc[pc] += t - t0;
        pc = next;
    }
}

#endif
