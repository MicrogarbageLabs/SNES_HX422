# m7.asm -- the mode 7 unit's microcode (hx_m7.v). Assembled by m7asm.py.
# The definition is ref/m7_ref.h; every routine follows its integer steps.
#
# The machine: a 44-bit accumulator (ACC), a 44-bit numerator/quotient (N),
# a sign bit (SG), a 32 x 18 multiplier whose product P is the most recent
# MUL's (ready for the very next instruction; |P| < 2^43 where it's used),
# 128 32-bit registers (0-15 the SNES's), index IX, loop counter LC, the
# table line L, the point PK. Where a product would pass 2^43 the routine
# splits it: floor((a 2^k + b) / 2^(k+m)) = floor((a + floor(b / 2^k)) / 2^m).
# BR conditions test ACC. "op ... >R" also writes the op's result to R.
# The HDMA headers are the table RAM's power-up contents: never written.

# ---- the SNES's registers (word = byte address / 2) ----
.sreg CMDW 0                   # byte 1: points for PROJECT
.sreg XS 1
.sreg YS 2
.sreg ZS 3
.sreg YAWS 4
.sreg PITS 5
.sreg FOCS 6
.sreg CYS 7
.sreg FARS 8
.sreg IN0 9
.sreg IN1 10
.sreg IN2 11
.sreg OUT0 12
.sreg OUT1 13
.sreg OUTF 15

.reg X Y Z F CY FAR8 I0 I1 I2 FX20 FY20 SY CW SP CP
.reg V U S FF DEN T2 AD AH FLO
.reg CX CYC CZ CXS CYS2 RNEG SH OFF VX VY MAGR
.reg DX DY DZ8 R8 W8 ZC YD SXV SYV FL NP US S14 C14 M7X
.reg SHI SLO TMP XH XL

.const K16384 16384
.const K32768 32768
.const K30 652032874
.const K2_27 134217728
.const K2_23 8388608
.const K2_19 524288
.const K16 39797
.const KFFFF 65535
.const K1023 1023
.const K255 255
.const ATAN 131072 77376 40884 20753 10417 5213 2607 1304 652 326 163 81 41 20 10 5 3 1

.equ YB 1

# ---- the dispatcher and the command vectors (addresses 0-7) ----
MAIN:     DISPATCH
          BR POINT_AT
          BR TABLE
          BR PROJECT
          BR PICK
          BR SINCOS
          BR ATAN2
          BR ROTATE

# ---- the camera, from the SNES's registers ----
LOADREGS: LD.16 XS >X ; LDI 15 ; AND X ; SHL 20 >FX20
          LD.16 YS >Y ; LDI 15 ; AND Y ; SHL 20 >FY20
          LD.16 ZS >Z
          LD.16 FOCS ; AND K1023 >F
          LD.16 CYS ; AND K255 >CY
          LD.16 FARS ; AND KFFFF ; SHL 8 >FAR8
          LD.16 IN0 >I0 ; LD.16 IN1 >I1 ; LD.16 IN2 >I2
          RET

# ---- sin and cos of the yaw and the pitch, s1.16 ----
TRIG:     LD.16 YAWS ; CALL CROT
          LD CYC ; ADDI 8192 ; SHR 14 >SY
          LD CX ; ADDI 8192 ; SHR 14 >CW
          LD.16 PITS ; CALL CROT
          LD CYC ; ADDI 8192 ; SHR 14 >SP
          LD CX ; ADDI 8192 ; SHR 14 >CP
          RET

# ---- CORDIC rotation: ACC = the angle (s16) -> CX = cos, CYC = sin, s.30 ----
CROT:     WR CZ
          SUB K16384 ; BR.POS CR_FAR
          LD CZ ; ADD K16384 ; BR.NEG CR_FAR
          LDI 0 >RNEG ; BR CR_GO
CR_FAR:   LDI 1 >RNEG
          LD CZ ; BR.NEG CR_FN
          SUB K32768 >CZ ; BR CR_GO
CR_FN:    ADD K32768 >CZ
CR_GO:    LD CZ ; SHL 4 >CZ
          LD K30 >CX ; LDI 0 >CYC
          SETIX 0 ; SETLC 18
CR_LOOP:  LD CYC ; SHR.X >CYS2
          LD CX ; SHR.X >CXS
          LD CZ ; BR.NEG CR_N
          LD CX ; SUB CYS2 >CX
          LD CYC ; ADD CXS >CYC
          LD CZ ; SUB.X ATAN >CZ ; BR CR_NX
CR_N:     LD CX ; ADD CYS2 >CX
          LD CYC ; SUB CXS >CYC
          LD CZ ; ADD.X ATAN >CZ
CR_NX:    INCIX ; DJNZ CR_LOOP
          LD RNEG ; BR.Z CR_RET
          LD CX ; NEG >CX ; LD CYC ; NEG >CYC
CR_RET:   RET

# ---- CORDIC vectoring: VX, VY -> ACC = the angle, CX and SH for MAG ----
CVEC:     LDI 0 >CZ ; WR SH ; WR OFF
          LD VX ; BR.NZ CV_NZ
          LD VY ; BR.NZ CV_NZ
          LDI 0 >CX ; BR CV_END
CV_NZ:    LD VX >CX ; LD VY >CYC
          LD VX ; BR.NNEG CV_NORM
          LD CX ; NEG >CX ; LD CYC ; NEG >CYC ; LDI 1 >OFF
CV_NORM:  LD CX ; SUB K2_27 ; BR.NNEG CV_GO
          LD CYC ; BR.NEG CV_YN
          SUB K2_27 ; BR.NNEG CV_GO ; BR CV_SH
CV_YN:    ADD K2_27 ; BR.LE CV_GO
CV_SH:    LD CX ; SHL 1 >CX ; LD CYC ; SHL 1 >CYC
          LD SH ; ADDI 1 >SH ; BR CV_NORM
CV_GO:    SETIX 0 ; SETLC 18
CV_LOOP:  LD CYC ; SHR.X >CYS2
          LD CX ; SHR.X >CXS
          LD CYC ; BR.NEG CV_N
          LD CX ; ADD CYS2 >CX
          LD CYC ; SUB CXS >CYC
          LD CZ ; ADD.X ATAN >CZ ; BR CV_NX
CV_N:     LD CX ; SUB CYS2 >CX
          LD CYC ; ADD CXS >CYC
          LD CZ ; SUB.X ATAN >CZ
CV_NX:    INCIX ; DJNZ CV_LOOP
CV_END:   LD CZ ; ADDI 8 ; SHR 4 >CZ
          LD OFF ; SHL 15 ; ADD CZ
          RET

# ---- the magnitude after CVEC: rnd(CX * K16, 16 + SH) ----
# (CX = XH 2^8 + XL: floor(CX K16 / 2^(15+SH)) = floor((XH K16 + floor(XL K16 / 2^8)) / 2^(7+SH)))
MAG:      LD CX ; SHR 8 >XH ; LDI 255 ; AND CX >XL
          MUL XL, K16 ; LD P ; SHR 8 >TMP
          MUL XH, K16 ; LD P ; ADD TMP ; SHR 7 ; MOVIX SH ; SHR.X ; ADDI 1 ; SHR 1
          RET

# ---- rdiv(ACC, AD), AD > 0, AH = AD >> 1 ----
RDIV:     ABSG ; ADD AH ; LDN ; DIVS 44, AD ; LDQ ; SGNEG
          RET

# ---- the floor under row V: S, FF; ACC = 0 floor, 1 sky ----
FROW:     LD Z ; BR.LE FR_SKY
          MUL V, CP ; LD P ; MUL F, SP ; ADD P >DEN ; BR.LE FR_SKY
          LD Z ; SHL 28 ; LDN ; DIVS 44, DEN ; LDQ ; SUB K2_23 ; BR.NNEG FR_SKY
          LDQ >S
          MUL F, CP ; LD P ; MUL V, SP ; SUB P >T2
          # F = rnd(T2 S, 24), S = SHI 2^12 + SLO: (T2 SHI + ((T2 SLO + 2^23) >> 12)) >> 12
          LD S ; SHR 12 >SHI ; LDI 4095 ; AND S >SLO
          MUL T2, SLO ; LD P ; ADD K2_23 ; SHR 12 >TMP
          MUL T2, SHI ; LD P ; ADD TMP ; SHR 12 >FF
          SUB FAR8 ; BR.POS FR_SKY
          LDI 0 ; RET
FR_SKY:   LDI 1 ; RET

# ---- TABLE ----
TABLE:    CALL LOADREGS ; TBSTART ; CALL TRIG
          LDI 224 >FLO ; LINE0
TL_LINE:  LDL ; SUB CY >V
          CALL FROW ; BR.NZ TL_SKY
          MUL S, CW ; LD P ; ADD K2_23 ; SHR 24 ; CLAMP ; TW 0
          MUL S, SY ; LD P ; ADD K2_23 ; SHR 24 ; CLAMP ; TW 2
          LDL ; ADDI YB-256 ; NEG ; SHL 16 >AD ; SHR 1 >AH
          MUL FF, SY ; LD P ; ADD FX20 ; CALL RDIV ; NEG ; CLAMP ; TW 1
          MUL FF, CW ; LD P ; NEG ; ADD FY20 ; CALL RDIV ; NEG ; CLAMP ; TW 3
          LD FLO ; SUBI 224 ; BR.NZ TL_NEXT
          LDL >FLO ; BR TL_NEXT
TL_SKY:   LDI 0 ; TW 0 ; TW 1 ; TW 2 ; TW 3
TL_NEXT:  LDL ; SUBI 223 ; BR.Z TL_FIN
          LINEINC ; BR TL_LINE
TL_FIN:   LD FLO ; TWW 2036
          LD X ; SHR 4 >M7X ; TWW 2038 ; SUBI 128 ; TWW 2042
          LD Y ; SHR 4 >M7X ; TWW 2040 ; SUBI 256 ; TWW 2044
          TBDONE ; BR MAIN

# ---- PROJECT ----
PROJECT:  CALL LOADREGS ; CALL TRIG
          LD.16 CMDW ; SHR 8 ; AND K255 ; BR.Z PJ_128 ; SUBI 128 ; BR.POS PJ_128
          ADDI 128 >NP ; BR PJ_GO
PJ_128:   LDI 128 >NP
PJ_GO:    PK0
PJ_LOOP:  LDPK ; SUB NP ; BR.Z MAIN
          PRD 0 ; SUB X >DX
          PRD 2 ; SUB Y >DY
          PRD 4 ; SUB Z ; SHL 4 >DZ8
          MUL DX, CW ; LD P ; MUL DY, SY ; ADD P ; ADDI 2048 ; SHR 12 >R8
          MUL DX, SY ; LD P ; MUL DY, CW ; SUB P ; ADDI 2048 ; SHR 12 >W8
          MUL W8, CP ; LD P ; MUL DZ8, SP ; SUB P ; ADD K32768 ; SHR 16 >ZC
          MUL W8, SP ; LD P ; MUL DZ8, CP ; ADD P ; NEG ; ADD K32768 ; SHR 16 >YD
          LD ZC ; SUBI 256 ; BR.NEG PJ_BEHIND
          LD ZC >AD ; SHR 1 >AH
          MUL R8, F ; LD P ; CALL RDIV ; ADDI 128 ; CLAMP >SXV ; PWR 8
          MUL YD, F ; LD P ; CALL RDIV ; ADD CY ; CLAMP >SYV ; PWR 10
          LD F ; SHL 16 ; CALL RDIV ; SATU ; PWR 12
          LDI 2 >FL
          LD SXV ; BR.NEG PJ_F ; SUBI 256 ; BR.NNEG PJ_F
          LD SYV ; BR.NEG PJ_F ; SUBI 224 ; BR.NNEG PJ_F
          LDI 3 >FL
PJ_F:     LD FL ; PWR 14
PJ_NEXT:  PKINC ; BR PJ_LOOP
PJ_BEHIND: LDI 0 ; PWR 8 ; PWR 10 ; PWR 12 ; PWR 14 ; BR PJ_NEXT

# ---- PICK ----
PICK:     CALL LOADREGS ; CALL TRIG
          LD.10 IN1 ; SUB CY >V
          LD.10 IN0 ; SUBI 128 >U
          CALL FROW ; BR.NZ PK_SKY
          MUL S, U ; LD P ; SHR 8 >US
          MUL FF, SY ; LD P ; MUL US, CW ; ADD P ; ADD K2_19 ; SHR 20 ; ADD X ; CLAMP >OUT0
          MUL FF, CW ; LD P ; NEG ; MUL US, SY ; ADD P ; ADD K2_19 ; SHR 20 ; ADD Y ; CLAMP >OUT1
          LDI 1 >OUTF ; BR MAIN
PK_SKY:   LDI 0 >OUT0 ; WR OUT1 ; WR OUTF ; BR MAIN

# ---- POINT_AT ----
POINT_AT: CALL LOADREGS
          LD I0 ; SUB X >DX
          LD I1 ; SUB Y >DY
          LD Z ; SUB I2 >DZ8
          LD DX ; BR.NZ PA_YAW
          LD DY ; BR.NZ PA_YAW
          LDI 0 >MAGR ; BR PA_PITCH
PA_YAW:   LD DY ; NEG >VX ; LD DX >VY ; CALL CVEC ; WR YAWS
          CALL MAG ; WR MAGR
PA_PITCH: LD MAGR >VX ; LD DZ8 >VY ; CALL CVEC ; WR PITS
          BR MAIN

# ---- SINCOS, ATAN2, ROTATE ----
SINCOS:   LD.16 IN0 ; CALL CR16
          LD S14 >OUT0 ; LD C14 >OUT1 ; BR MAIN
ATAN2:    LD.16 IN1 >VX ; LD.16 IN0 >VY ; CALL CVEC ; WR OUT0
          CALL MAG ; WR OUT1 ; BR MAIN
ROTATE:   LD.16 IN2 ; CALL CR16
          LD.16 IN0 >I0 ; LD.16 IN1 >I1
          MUL I0, C14 ; LD P ; MUL I1, S14 ; SUB P ; ADDI 8192 ; SHR 14 ; CLAMP >OUT0
          MUL I0, S14 ; LD P ; MUL I1, C14 ; ADD P ; ADDI 8192 ; SHR 14 ; CLAMP >OUT1
          BR MAIN
# sin, cos to s2.14 (SINCOS's): S14, C14
CR16:     CALL CROT
          LD CYC ; ADD K32768 ; SHR 16 >S14
          LD CX ; ADD K32768 ; SHR 16 >C14
          RET
