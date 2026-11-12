; ============================================================
;  extra.asm -- W1's routine: a program running from work RAM while the
;  mover reads PSRAM without a pause.
;
;  The 3D world lives in PSRAM and the 3D core reads it all the time, so on
;  the overworld the 65816 must never touch PSRAM: its code and data are in
;  work RAM (docs/3d-core.md, "Back to PSRAM"). The mover proved a core's
;  PSRAM read with the 65816 parked in a 40-byte loop. Here it is not
;  parked: it runs a frame loop from work RAM, as a game would: it waits
;  for the vblank's handler (which runs from the core's block RAM, DMAs
;  the OAM image from work RAM and counts the frame), reads the pads,
;  writes the PPU; and all the while it starts the mover again the moment
;  a move ends.
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

.DEFINE HX_MV_CTRL   $003C18             ; W bit 0 start; R bit 0 busy

.BASE $00
.RAMSECTION ".w1_vars" BANK 0 SLOT 1
w1_code        dsb 192                   ; the routine, copied here by w1_install
w1_jobs        dsb 4                     ; the moves it started
w1_pad         dsw 1                     ; the pad as last read
w1_stuck       dsb 1                     ; 1 = the last move never ended
.ENDS

.BASE $C0
.SECTION "w1_rt" SEMIFREE ORG ORG_0

; ---------------------------------------------------------------
;  The routine, run from work RAM (no jumps but relative ones: it is
;  copied). In: A 8 bit, X/Y 16 bit, X = the frames to run. START ends it.
; ---------------------------------------------------------------
.accu 8
.index 16
w1_src:
w1_frame:
        lda #1
        sta.l hx_waiting                 ; as hx_wait_vblank: the handler clears it
w1_poll:
        lda.l HX_MV_CTRL
        and #$01
        bne w1_busy
        rep #$20                         ; a move ended: count it, start the next
.accu 16
        lda.l w1_jobs
        inc a
        sta.l w1_jobs
        bne +
        lda.l w1_jobs+2
        inc a
        sta.l w1_jobs+2
+       sep #$20
.accu 8
        lda #1
        sta.l HX_MV_CTRL
w1_busy:
        lda.l hx_waiting
        bne w1_poll
        ; the vblank's handler has run: its OAM DMA from work RAM, the frame counted
-       lda.l $004212
        and #$01
        bne -                            ; the pads' auto-read done
        lda #0                           ; the backdrop: the frames left, so it is seen to run
        sta.l $002121
        txa
        sta.l $002122
        lda #0
        sta.l $002122
        rep #$20
.accu 16
        lda.l $004218
        sta.l w1_pad
        and #$1000                       ; START
        sep #$20
.accu 8
        bne w1_out
        dex
        bne w1_frame
w1_out:
        ldy #8                           ; the last move to its end (~2 s at most)
--      ldx #0
-       lda.l HX_MV_CTRL
        and #$01
        beq w1_done
        dex
        bne -
        dey
        bne --
        lda #1
        sta.l w1_stuck
        rtl
w1_done:
        lda #0
        sta.l w1_stuck
        rtl
w1_src_end:

; ---------------------------------------------------------------
;  void w1_install(void)   -- the routine into work RAM, the counts cleared
; ---------------------------------------------------------------
w1_install:
        php
        sep #$20
.accu 8
        rep #$10
.index 16
        ldx #0
-       lda.l w1_src,x
        sta.l w1_code,x
        inx
        cpx #(w1_src_end - w1_src)
        bne -
        lda #0
        sta.l w1_jobs
        sta.l w1_jobs+1
        sta.l w1_jobs+2
        sta.l w1_jobs+3
        sta.l w1_stuck
        plp
        rtl

; ---------------------------------------------------------------
;  void w1_run(u16 frames)   -- runs it; back when the frames are up, or START
;    after php: 5 frames
; ---------------------------------------------------------------
w1_run:
        php
        rep #$30
.accu 16
.index 16
        lda 5,s
        tax
        sep #$20
.accu 8
        lda #1
        sta.l hx_in_release              ; the handler stays off PSRAM (no callback, no staged upload)
        jsl w1_code
        lda #0
        sta.l hx_in_release
        plp
        rtl

.ENDS
