; ============================================================
;  mctl.asm -- the mixer's control engine's program (hx_mctl.v, rev 0.53;
;  docs/mix-control.md). python mcasm.py assembles it. The specification
;  is ref/mix_ref.c: trigger(), steer(), the stop by handle, env_update().
;
;  Registers: r0 is 0; r30 holds $7FFFF; r31 and r28 are links (a job's
;  subroutine, env_inc).
;
;  Public domain (CC0). No warranty.
; ============================================================

; ---- the special registers (hx_mix.v decodes them) ----
.equ S_JOBS  0          ; R bit 0 an envelope job, bit 1 a request queued
.equ S_EGRP  1          ; R the envelope job's group, 0-3
.equ S_EMASK 2          ; R active & envv
.equ S_REQ0  3          ; R the queue's head: type, voice, handle, volume, pan
.equ S_REQ1  4          ; R its overrides
.equ S_RELQ  5          ; R the releases asked
.equ S_VENV  6          ; R the voices with a volume envelope
.equ S_VH    7          ; R voice ra's handle, bit 8 set when a play's
.equ W_POP   0          ; W the head is taken
.equ W_EDONE 1          ; W the envelope job is done
.equ W_KEYON 2          ; W voice ra keys on at the next pass (its reservation ends)
.equ W_KEYOFF 3         ; W voice ra keys off
.equ W_ENV   4          ; W voice ra's envv (bit 0) and venv (bit 1) from rb
.equ W_RELSET 5         ; W voice ra's release asked
.equ W_RELCLR 6         ; W and cleared
.equ W_ACTCLR 7         ; W voice ra ends now

.equ EFULL   0x80000

; queue entries: word 0 [31:30] type (0 play, 1 steer, 2 stop), [29:26] the
; voice, [25:18] the handle, [17:9] the volume, [8] it's an override, [7:0] the
; pan; word 1 [31] the pan's an override, [30] the pitch's, [29] the send's,
; [23:16] the send, [15:0] the pitch ratio (2.14)

start:  li   r30, 0x7FFFF

idle:   wait
        lds  r1, S_JOBS
        andi r2, r1, 1
        bnz  env                        ; the envelopes first: the next pass needs them
        andi r2, r1, 2
        bnz  request
        b    idle

; ---------------------------------------------------------------- requests
request:
        lds  r1, S_REQ0
        lds  r2, S_REQ1
        sts  W_POP, r0, r0
        shri r4, r1, 26
        andi r4, r4, 15                 ; the voice
        shri r5, r1, 18
        andi r5, r5, 255                ; the handle
        shri r3, r1, 30                 ; the type
        bz   play
        subi r3, r3, 1
        bz   steer
        b    stop

; ---- a play: fill the reserved voice from its record (trigger) ----
play:   ldh  r6, r5, 0                  ; H0-H7
        ldh  r7, r5, 1
        ldh  r8, r5, 2
        ldh  r9, r5, 3
        ldh  r10, r5, 4
        ldh  r11, r5, 5
        ldh  r12, r5, 6
        ldh  r13, r5, 7
        andi r14, r1, 0x100             ; the volume: the override, or H2[28:20]
        bz   p_vdef
        shri r14, r1, 9
        b    p_vmask
p_vdef: shri r14, r8, 20
p_vmask: andi r14, r14, 0x1FF
        shri r15, r2, 31                ; the pan: the override, or H3[27:20]
        bz   p_pdef
        sext8 r15, r1
        b    p_pok
p_pdef: shri r15, r9, 20
        sext8 r15, r15
p_pok:  jal  gains                      ; r16 = gl | gr << 16
        and  r18, r6, r30               ; W0: the base and the flags 24, 26, 29
        lui  r19, 0x2500
        and  r19, r6, r19
        or   r18, r18, r19
        stv  r4, 0, r18
        and  r18, r7, r30               ; W1: the length
        stv  r4, 1, r18
        and  r18, r10, r30              ; W2: the loop start
        stv  r4, 2, r18
        shri r18, r2, 30                ; W3: the step, or the pitch override's ratio on it
        andi r18, r18, 1
        bz   p_sdef
        li   r19, 0x3FFFF
        and  r18, r9, r19
        andi r21, r2, 0xFFFF
        mul  r18, r18, r21
        mfhi r21
        bnz  p_sclamp                   ; past 0x3FFFF << 14
        shri r18, r18, 14
        b    p_sok
p_sclamp: li r18, 0x3FFFF
        b    p_sok
p_sdef: li   r19, 0xFFFFF
        and  r18, r9, r19
p_sok:  stv  r4, 3, r18
        stv  r4, 4, r16                 ; W4: the gains
        shri r19, r7, 19                ; W5: H1 >> 19
        stv  r4, 5, r19
        and  r19, r11, r30              ; W6: the loop end, the repeats
        lui  r21, 0xFF00
        and  r21, r10, r21
        or   r19, r19, r21
        stv  r4, 6, r19
        shri r19, r2, 29                ; W7: the sends, the override's or H2's
        andi r19, r19, 1
        bz   p_ddef
        shri r19, r2, 16
        andi r19, r19, 0xFF
        b    p_dok
p_ddef: andi r19, r8, 0xFF
p_dok:  stv  r4, 7, r19
        stv  r4, 16, r12                ; W16, W17: the envelopes
        stv  r4, 17, r13
        stv  r4, 18, r0
        stv  r4, 19, r0
        stv  r4, 20, r0
        stv  r4, 21, r18                ; W21: the step
        shri r19, r12, 30               ; W22: a volume envelope's are 0 until it runs
        bnz  p_z22
        stv  r4, 22, r16
        b    p_env
p_z22:  stv  r4, 22, r0
p_env:  shri r19, r12, 30               ; an envelope voice: what its job will need
        shri r21, r13, 30
        or   r22, r19, r21
        bz   p_ne
        jal  prep
p_ne:   shri r19, r12, 30               ; envv: either envelope; venv: the volume's
        shri r21, r13, 30
        or   r22, r19, r21
        add  r23, r0, r0
        add  r22, r22, r0
        bz   p_ev1
        ori  r23, r0, 1
p_ev1:  add  r19, r19, r0
        bz   p_ev2
        ori  r23, r23, 2
p_ev2:  sts  W_RELCLR, r4, r0
        sts  W_ENV, r4, r23
        sts  W_KEYON, r4, r0
        b    idle

; the gains from r14 (the volume) and r15 (the pan, signed): r16. Takes r23-r25
gains:  mov  r23, r14
        mov  r24, r14
        add  r25, r15, r0
        bz   g_done
        bn   g_neg
        ori  r25, r0, 128               ; panned right: gl = vol * (128 - pan) >> 7
        sub  r25, r25, r15
        mul  r25, r14, r25
        shri r23, r25, 7
        b    g_done
g_neg:  addi r25, r15, 128              ; left: gr = vol * (128 + pan) >> 7
        mul  r25, r14, r25
        shri r24, r25, 7
g_done: andi r23, r23, 0x1FF
        andi r24, r24, 0x1FF
        shli r24, r24, 16
        or   r16, r23, r24
        ret

; ---- a steer: W3 and W4 from the record and the values (steer) ----
steer:  ldh  r9, r5, 3
        shri r14, r1, 9
        andi r14, r14, 0x1FF
        sext8 r15, r1
        jal  gains
        li   r19, 0x3FFFF
        and  r18, r9, r19
        andi r21, r2, 0xFFFF
        mul  r18, r18, r21
        mfhi r21
        bnz  s_clamp
        shri r18, r18, 14
        b    s_ok
s_clamp: li  r18, 0x3FFFF
s_ok:   stv  r4, 3, r18
        stv  r4, 4, r16
        b    idle

; ---- a stop by handle: every voice a play of it started ----
stop:   lds  r6, S_VENV
        ori  r9, r5, 0x100              ; what a match reads: a play's, this handle
        add  r7, r0, r0
st_l:   lds  r8, S_VH, r7
        sub  r10, r8, r9
        bnz  st_n
        shrv r10, r6, r7                ; with a volume envelope: its release
        andi r10, r10, 1
        bz   st_off
        sts  W_RELSET, r7, r0
        b    st_n
st_off: sts  W_KEYOFF, r7, r0
st_n:   addi r7, r7, 1
        subi r10, r7, 16
        bnz  st_l
        b    idle

; ---------------------------------------------------------------- envelopes
; after each pass: its group's four voices, those active with an envelope
env:    lds  r1, S_EGRP
        shli r2, r1, 2                  ; the first voice
        lds  r3, S_EMASK
        addi r29, r2, 4
e_loop: shrv r4, r3, r2
        andi r4, r4, 1
        bz   e_next
        jal  env_update
e_next: addi r2, r2, 1
        sub  r4, r2, r29
        bnz  e_loop
        sts  W_EDONE, r0, r0
        b    idle

; one voice, r2 (env_update), from what the fill worked out (W23-W31): W23
; [1:0] vm, [3:2] pm, [4] loop, [5] forever, [15:8] reps, [31:16] the pitch
; sweep's s1 - s0 + 256; W24 the effect's total length; W25 the loop's span;
; W26 the sustain level << 11; W27-W30 each stage's step factor k (attack,
; decay, release, pitch): env_inc(code, d) = min(k * d, $100000); W31 the
; sweep's s0 * 256 + 65536. Takes r4-r27
env_update:
        ldv  r4, r2, 23                 ; the flags
        ldv  r12, r2, 9
        li   r13, 0xFFFFF
        and  r12, r12, r13              ; nf
        ldv  r16, r2, 24                ; total
        andi r5, r4, 0x10               ; done: nf, and the repeats made when they count
        bz   e_dn
        andi r5, r4, 0x20
        bnz  e_dn
        shri r6, r4, 8
        andi r6, r6, 255                ; reps
        ldv  r7, r2, 8
        shri r7, r7, 24                 ; left
        sub  r6, r6, r7
        ldv  r7, r2, 25                 ; span
        mul  r6, r6, r7
        add  r12, r12, r6
e_dn:   sub  r18, r12, r16              ; tau: done >= total, $FFFF
        bc   e_full
        mov  r18, r12                   ; else (done << 16) / total
        dstep r18, r16
        dstep r18, r16
        dstep r18, r16
        dstep r18, r16
        dstep r18, r16
        dstep r18, r16
        dstep r18, r16
        dstep r18, r16
        dstep r18, r16
        dstep r18, r16
        dstep r18, r16
        dstep r18, r16
        dstep r18, r16
        dstep r18, r16
        dstep r18, r16
        dstep r18, r16
        mfq  r19
        andi r19, r19, 0xFFFF
        b    e_tau
e_full: ori  r19, r0, 0xFFFF
e_tau:  ldv  r20, r2, 20                ; dw = (tau - W20) & $FFFF
        andi r20, r20, 0xFFFF
        sub  r20, r19, r20
        andi r20, r20, 0xFFFF
        stv  r2, 20, r19
        lds  r21, S_RELQ                ; rel, then the ask is cleared
        shrv r21, r21, r2
        andi r21, r21, 1
        sts  W_RELCLR, r2, r0

        ori  r22, r0, 512               ; e
        andi r23, r4, 3                 ; vm
        bz   e_novm
        andi r24, r23, 2                ; d: by the effect, dw; by time, 1
        bz   e_d1
        mov  r24, r20
        b    e_dok
e_d1:   ori  r24, r0, 1
e_dok:  ldv  r25, r2, 18
        shri r26, r25, 20
        andi r26, r26, 3                ; phase
        li   r27, 0xFFFFF
        and  r25, r25, r27              ; level
        add  r27, r21, r0               ; a release asked: phase 3
        bz   e_nr
        ori  r26, r0, 3
e_nr:   add  r27, r26, r0
        bz   e_ph0
        subi r27, r26, 1
        bz   e_ph1
        subi r27, r26, 3
        bz   e_ph3
        b    e_phd                      ; sustain: nothing
e_ph0:  ldv  r6, r2, 27                 ; attack
        mov  r7, r24
        jal  r28, env_inc
        add  r25, r25, r8
        lui  r9, 8                      ; EFULL
        sub  r10, r25, r9
        bnc  e_phd
        mov  r25, r9
        ori  r26, r0, 1
        b    e_phd
e_ph1:  ldv  r6, r2, 28                 ; decay, to the sustain level
        mov  r7, r24
        jal  r28, env_inc
        ldv  r9, r2, 26                 ; sl
        sub  r10, r25, r9
        sub  r11, r10, r8
        ble  e_p1s
        sub  r25, r25, r8
        b    e_phd
e_p1s:  mov  r25, r9
        ori  r26, r0, 2
        b    e_phd
e_ph3:  ldv  r6, r2, 29                 ; release
        ori  r7, r0, 1
        jal  r28, env_inc
        sub  r10, r25, r8
        ble  e_p3z
        sub  r25, r25, r8
        b    e_phd
e_p3z:  add  r25, r0, r0
        sts  W_ACTCLR, r2, r0
e_phd:  shli r10, r26, 20               ; W18 = level | phase << 20
        or   r10, r25, r10
        stv  r2, 18, r10
        mov  r11, r25                   ; used
        andi r10, r23, 2                ; by the effect, and not forever: the release's ramp
        bz   e_used
        andi r10, r4, 0x20
        bnz  e_used
        ldv  r6, r2, 29
        ori  r7, r0, 0xFFFF
        sub  r7, r7, r19
        jal  r28, env_inc
        lui  r9, 8
        sub  r10, r8, r9
        ble  e_rok
        mov  r8, r9
e_rok:  mul  r10, r25, r8               ; used = level * ramp >> 19
        mfhi r11
        shli r11, r11, 13
        shri r10, r10, 19
        or   r11, r11, r10
e_used: shri r22, r11, 10               ; e = used >> 10
e_novm: ldv  r10, r2, 4                 ; W22: the gains scaled, or W4's
        add  r11, r23, r0
        bz   e_g4
        andi r12, r10, 0x1FF
        mul  r12, r12, r22
        shri r12, r12, 9
        shri r13, r10, 16
        andi r13, r13, 0x1FF
        mul  r13, r13, r22
        shri r13, r13, 9
        shli r13, r13, 16
        or   r12, r12, r13
        b    e_g
e_g4:   li   r12, 0x01FF01FF
        and  r12, r10, r12
e_g:    stv  r2, 22, r12

        shri r14, r4, 2                 ; pm
        andi r14, r14, 3
        bz   e_nopm
        andi r24, r14, 2
        bz   e_pd1
        mov  r24, r20
        b    e_pdok
e_pd1:  ori  r24, r0, 1
e_pdok: ldv  r16, r2, 19
        li   r17, 0xFFFFF
        and  r16, r16, r17              ; q
        ldv  r6, r2, 30
        mov  r7, r24
        jal  r28, env_inc
        add  r16, r16, r8
        lui  r9, 8
        sub  r10, r16, r9
        ble  e_qok
        mov  r16, r9
e_qok:  stv  r2, 19, r16
        sub  r10, r16, r9               ; f: 256 at the end, else q >> 11
        bnz  e_f1
        ori  r17, r0, 256
        b    e_fok
e_f1:   shri r17, r16, 11
e_fok:  shri r26, r4, 16                ; x + 65536 = s0 * 256 + 65536 + (s1 - s0) * f
        subi r26, r26, 256
        mul  r26, r26, r17
        ldv  r25, r2, 31
        add  r25, r25, r26
        shri r26, r25, 6
        andi r26, r26, 255
        ldx  r26, r26
        shri r27, r25, 14               ; the ratio: >> (5 - (x + 65536 >> 14))
        ori  r10, r0, 5
        sub  r10, r10, r27
        shrv r26, r26, r10
        ldv  r10, r2, 3                 ; W21 = (W3 & $3FFFF) * ratio >> 14, at most $3FFFF
        li   r11, 0x3FFFF
        and  r10, r10, r11
        mul  r10, r10, r26
        mfhi r12
        bnz  e_stc
        shri r10, r10, 14
        b    e_st
e_stc:  mov  r10, r11
e_st:   stv  r2, 21, r10
        ret
e_nopm: ldv  r10, r2, 3                 ; no pitch envelope: W21 = W3
        li   r11, 0xFFFFF
        and  r10, r10, r11
        stv  r2, 21, r10
        ret

; env_inc(k r6, d r7): r8 = k * d, at most $100000. Takes r8, r10, r11;
; returns through r28
env_inc: mul r8, r6, r7
        mfhi r10
        bnz  ei_cl                      ; past 32 bits
        lui  r10, 0x10
        sub  r11, r8, r10
        bc   ei_cl                      ; at $100000 or more
        jr   r28
ei_cl:  lui  r8, 0x10
        jr   r28

; ---- what a fill works out for the envelope job (W23-W31, above), from the
; record in r6 (H0), r7 (H1), r10 (H4), r11 (H5), r12 (H6), r13 (H7); voice
; r4. Takes r19-r26 and r28
prep:   shri r19, r12, 30               ; vm
        shri r20, r13, 30               ; pm
        shli r20, r20, 2
        or   r19, r19, r20
        shri r20, r6, 26
        andi r20, r20, 1                ; loop
        shri r21, r10, 24               ; reps
        and  r22, r7, r30               ; len
        and  r23, r10, r30              ; ls
        and  r24, r11, r30              ; le, 0 the length
        add  r25, r24, r0
        bnz  pr_le
        mov  r24, r22
pr_le:  sub  r25, r24, r23
        and  r25, r25, r30              ; span
        stv  r4, 25, r25
        add  r26, r20, r0
        bz   pr_nl                      ; no loop: total = len
        add  r26, r21, r0
        bnz  pr_rep
        ori  r19, r19, 0x20             ; forever: total = le
        mov  r26, r24
        b    pr_tot
pr_rep: mul  r26, r21, r25              ; repeats: len + reps * span
        add  r26, r22, r26
        b    pr_tot
pr_nl:  mov  r26, r22
pr_tot: stv  r4, 24, r26
        shli r20, r20, 4
        or   r19, r19, r20              ; loop
        shli r20, r21, 8
        or   r19, r19, r20              ; reps
        shri r20, r13, 8
        sext8 r20, r20                  ; s0
        sext8 r21, r13                  ; s1
        sub  r22, r21, r20
        addi r22, r22, 256              ; s1 - s0 + 256
        shli r22, r22, 16
        or   r19, r19, r22
        stv  r4, 23, r19
        shli r20, r20, 8                ; s0 * 256 + 65536
        lui  r21, 1
        add  r20, r20, r21
        stv  r4, 31, r20
        shri r20, r12, 8                ; the sustain level << 11
        andi r20, r20, 255
        shli r20, r20, 11
        stv  r4, 26, r20
        shri r20, r12, 23               ; the step factors
        andi r20, r20, 127
        jal  r28, kof
        stv  r4, 27, r20
        shri r20, r12, 16
        andi r20, r20, 127
        jal  r28, kof
        stv  r4, 28, r20
        andi r20, r12, 127
        jal  r28, kof
        stv  r4, 29, r20
        shri r20, r13, 23
        andi r20, r20, 127
        jal  r28, kof
        stv  r4, 30, r20
        ret
; k = (8 + (r & 7)) << (r >> 3), r = 127 - code (r20): r20. Takes r21, r22
kof:    ori  r21, r0, 127
        sub  r21, r21, r20
        andi r22, r21, 7
        addi r22, r22, 8
        shri r21, r21, 3
        shlv r20, r22, r21
        jr   r28
