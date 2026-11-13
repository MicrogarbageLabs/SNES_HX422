/* r3d_ge2lean.h -- the first pass's lean programs for the second geometry engine (r3d_ge2lean.c has what they
   are and checks them; r3d_ge2two.c runs them two at a time): E_PROG_EXTRA, to come before emu/r3d_ge2.h.
   Public domain (CC0). No warranty. */
/* the answer: it draws: HOLD written 1, its rows in TPY0, TPY1 (the lists' writer's strobe); it doesn't: nothing
   written, the program just ends */
#define L_YES  EA(E_LDA, R_(K1), R_(K0), SH0, CL_NO, R_(HOLD), NOF), EOP(E_DONE)
#define L_NO   EOP(E_DONE)
#define E_PROG_EXTRA                                                                                 \
    /* ---- a call: does it draw, and in which rows ---- */                                        \
    EL("ltri"),                                                                                      \
    ELDX(2, R_(B0)), ELDX(0, R_(B1)), ELDX(1, R_(B2)),                                               \
    EB(C_EQ, R_(W0 + 2), R_(K0), "slow"), EB(C_EQ, R_(W0 + 5), R_(K0), "slow"), EB(C_EQ, R_(W0 + 8), R_(K0), "slow"), \
    EB(C_EQ, R_(W0 + 1), R_(K0), "lm0"),                                                             \
    EL("lh0"),                                                                                       \
    EB(C_EQ, R_(W0 + 4), R_(K0), "lm1"),                                                             \
    EL("lh1"),                                                                                       \
    EB(C_EQ, R_(W0 + 7), R_(K0), "lm2"),                                                             \
    EL("lh2"),                                                                                       \
    /* facing away or a sliver first (D's six products), the bounds while they are on their way */ \
    EM(E_MUL, XA_(3), XB_(4), SH0, 0, PA_NO, CL_NO, NOW, NOF), EM(E_MSU, XA_(3), XQ_(4), SH0, 0, PA_NO, CL_NO, NOW, NOF), \
    EM(E_MSU, XQ_(3), XB_(4), SH0, 0, PA_NO, CL_NO, NOW, NOF), EM(E_MSU, XB_(3), XA_(4), SH0, 0, PA_NO, CL_NO, NOW, NOF), \
    EM(E_MAD, XB_(3), XQ_(4), SH0, 0, PA_NO, CL_NO, NOW, NOF), EM(E_MAD, XQ_(3), XA_(4), SH0, 0, PA_NO, CL_NO, R_(DD), NOF), \
    EA(E_MIN, XQ_(4), XA_(4), SH0, CL_NO, R_(MNY), NOF), EA(E_MAX, XQ_(4), XA_(4), SH0, CL_NO, R_(MXY), NOF), \
    EA(E_MIN, XQ_(3), XA_(3), SH0, CL_NO, R_(MNX), NOF), EA(E_MAX, XQ_(3), XA_(3), SH0, CL_NO, R_(MXX), NOF), \
    EA(E_MIN, R_(MNY), XB_(4), SH0, CL_NO, R_(MNY), NOF), EA(E_MAX, R_(MXY), XB_(4), SH0, CL_NO, R_(MXY), NOF), \
    EA(E_MIN, R_(MNX), XB_(3), SH0, CL_NO, R_(MNX), NOF), EA(E_MAX, R_(MXX), XB_(3), SH0, CL_NO, R_(MXX), NOF), \
    EB(C_LT, R_(DD), R_(K16), "lno"),                                                                \
    EA(E_ADD, R_(MNX), R_(K7), SH4, CL_GE0, R_(TPX0), NOF), EA(E_SUB, R_(MXX), R_(K8), SH4, CL_LE239, R_(TPX1), NOF), \
    EA(E_ADD, R_(MNY), R_(K7), SH4, CL_GE0, R_(TPY0), NOF), EA(E_SUB, R_(MXY), R_(K8), SH4, CL_LE191, R_(TPY1), NOF), \
    EB(C_LT, R_(MNX), R_(KGN), "lno"), EB(C_LT, R_(KG), R_(MXX), "lno"),                             \
    EB(C_LT, R_(MNY), R_(KGN), "lno"), EB(C_LT, R_(KG), R_(MXY), "lno"),                             \
    EB(C_LT, R_(TPX1), R_(TPX0), "lno"), EB(C_LT, R_(TPY1), R_(TPY0), "lno"),                        \
    L_YES,                                                                                           \
    EL("lno"), L_NO,                                                                                 \
    EL("lm0"), PROJ(XQ_, DZ1, DW1, DW2), EB(C_AL, R_(K0), R_(K0), "lh0"),                            \
    EL("lm1"), PROJ(XA_, DZ2, NA, NB),   EB(C_AL, R_(K0), R_(K0), "lh1"),                            \
    EL("lm2"), PROJ(XB_, QA, QB, NQ),    EB(C_AL, R_(K0), R_(K0), "lh2"),                            \
    /* ---- a scaled stamp: the same ---- */                                                       \
    EL("lstamp"),                                                                                    \
    ER(R_(P0 + 8), R_(RD), NOF), ER(R_(P0 + 2), R_(RT), NOF),                /* recip30 of the crown's depth, of the tip's */ \
    MULQ(R_(SKH), R_(SS), R_(DZ1)), MULQ(R_(SKW), R_(AA), R_(DZ2)),          /* KH ht8, KW w8 */    \
    MULQ(R_(P0 + 1), R_(F16), R_(DW2)), MULQ(R_(P0), R_(F16), R_(DW1)),      /* cy f16, cx f16 */    \
    EM(E_MUL, R_(RD), R_(F16X), SH30, 0, PA_NO, CL_NO, R_(T16), NOF),        /* pixels a cell, 16ths */ \
    EM(E_MUL, R_(DW2), R_(RT), SH30, 0, PA_Y, CL_KS, R_(MNY), NOF),          /* the tip's y, x */    \
    EM(E_MUL, R_(DW1), R_(RT), SH30, 0, PA_X, CL_KS, R_(P0 + 3), NOF),                               \
    EM(E_MUL, R_(DZ1), R_(T16), SH24, 1, PA_NO, CL_LE255, R_(DY2), NOF),     /* its rows, its columns */ \
    EM(E_MUL, R_(DZ2), R_(T16), SH24, 1, PA_NO, CL_LE255, R_(DX2), NOF),                             \
    EA(E_ADD, R_(MNY), R_(K8), SH4, CL_NO, R_(QA), NOF),                     /* its first row */     \
    EA(E_LDA, R_(P0 + 3), R_(K0), SH4, CL_NO, R_(TPX0), NOF),                /* the tip's column, the one before it */ \
    EA(E_ADD, R_(P0 + 3), R_(KN16), SH4, CL_NO, R_(NA), NOF),                                        \
    EB(C_LT, R_(Y31), R_(QA), "lno"),                                        /* under the screen */  \
    EA(E_SUB, R_(QA), R_(K1), SH0, CL_NO, R_(NQ), NOF),                                              \
    EB(C_LT, R_(DY2), R_(K1), "lno"),                                                                \
    EB(C_LT, R_(DX2), R_(K1), "lno"),                                                                \
    EM(E_MUL, R_(DX2), R_(SACQ), SH0, 0, PA_NO, CL_NO, NOW, NOF),            /* columns x the tip's place + a half */ \
    EM(E_MSU, R_(K1), R_(KN32768), SH16, 0, PA_NO, CL_NO, R_(QB), NOF),                              \
    EA(E_ADD, R_(NQ), R_(DY2), SH0, CL_NO, R_(NB), NOF),                     /* its last row (the crown's) */ \
    EA(E_ADD, R_(NA), R_(DX2), SH0, CL_NO, R_(MXX), NOF),                                            \
    EB(C_BC, R_(FF), R_(2), "lst_px"),                                       /* the trunk: its foot's row, no more */ \
    EB(C_LT, R_(DY2), R_(E_K5), "lst_px"),                                                           \
    EB(C_LT, R_(P0 + 14), R_(K256), "lst_px"),                                                       \
    ER(R_(P0 + 14), R_(RT), NOF),                                                                    \
    MULQ(R_(P0 + 13), R_(F16), R_(DW2)),                                                             \
    EM(E_MUL, R_(DW2), R_(RT), SH30, 0, PA_Y, CL_KS, R_(P0 + 16), NOF),                              \
    EA(E_SUB, R_(P0 + 16), R_(K8), SH4, CL_NO, R_(TPX1), NOF),                                       \
    EA(E_MAX, R_(TPX1), R_(NB), SH0, CL_NO, R_(NB), NOF),                                            \
    EL("lst_px"),                                                                                    \
    EB(C_LT, R_(NB), R_(Y0), "lno"),                                         /* over the screen */   \
    EA(E_SUB, R_(TPX0), R_(QB), SH0, CL_GE0, R_(MNX), NOF),                  /* its first column on the screen, its last */ \
    EA(E_SUB, R_(MXX), R_(QB), SH0, CL_LE239, R_(DD), NOF),                                          \
    EA(E_LDA, R_(QA), R_(K0), SH0, CL_GE0, R_(TPY0), NOF), EA(E_LDA, R_(NB), R_(K0), SH0, CL_LE191, R_(TPY1), NOF), \
    EB(C_LT, R_(DD), R_(MNX), "lno"),                                        /* off the screen's sides */ \
    L_YES,
