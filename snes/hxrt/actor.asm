; ============================================================
;  actor.asm — the actor engine's runtime (T14, core rev 0.34).
;
;  The table is the C array hx_act[128] (hx422.h): the symbol is pinned
;  at $00:3400, the engine's block RAM, so a fixed-slot access such as
;  hx_act[3].x = px compiles to one long store. Nothing here is called per
;  actor: the game writes the table directly, then HX_AE_CMD = HX_AE_GO.
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

.DEFINE hx_act        $003400            ; the table: 128 slots of 16 bytes
.EXPORT hx_act

.DEFINE HX_AE_CMD     $003C20
.DEFINE HX_AE_OPTS    $003C21
.DEFINE HX_AE_OBSEL   $003C22
.DEFINE HX_AE_CAM     $003C24            ; x, then y
.DEFINE HX_AE_DROPS   $003C28

.BASE $C0
.SECTION "hx_actor" SEMIFREE ORG ORG_0

; ---------------------------------------------------------------
;  void hx_ae_init(u16 obsel, u16 opts)
;    after php: 5,s obsel   7,s opts
;
;  Every slot inactive, camera 0, OBSEL and options set, then CLEAR
;  (stamps 0, frame 0, the leave-out counter 0). Waits for the engine to
;  be idle first: CLEAR is ignored while it runs.
; ---------------------------------------------------------------
hx_ae_init:
        php
        sep #$20
.accu 8
        rep #$10
.index 16
-       lda.l HX_AE_CMD                  ; status bit 0: busy
        lsr a
        bcs -
        lda 5,s
        sta.l HX_AE_OBSEL
        lda 7,s
        sta.l HX_AE_OPTS
        rep #$20
.accu 16
        lda #0
        sta.l HX_AE_CAM
        sta.l HX_AE_CAM+2
        sta.l HX_AE_DROPS
        ldx #0
-       sta.l hx_act,x
        inx
        inx
        cpx #2048
        bne -
        sep #$20
.accu 8
        lda #$02
        sta.l HX_AE_CMD                  ; CLEAR
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_ae_oam(u16 on)
;    after php: 5,s on
;
;  1: each waited vblank writes LATCH OAM and DMAs the engine's image
;  ($32:6000) to OAM. 0: back to hx_oam. Turn it on after the first
;  OAM READY, or the first vblank shows whatever the window holds.
; ---------------------------------------------------------------
hx_ae_oam:
        php
        sep #$20
.accu 8
        lda #0
        sta.l $004200                    ; no NMI while the source changes:
        sta.l hx_ae_latch                ; a half-switched source is a frame of junk
        rep #$20
.accu 16
        lda 5,s
        beq +
        lda #$6000
        sta.l hx_oam_src
        sep #$20
.accu 8
        lda #$32
        sta.l hx_oam_bank
        lda #1
        sta.l hx_ae_latch
        bra ++
.accu 16
+       lda #hx_oam
        sta.l hx_oam_src
        sep #$20
.accu 8
        lda #:hx_oam
        sta.l hx_oam_bank
++      lda.l hx_nmitimen                ; interrupts as they were
        sta.l $004200
        plp
        rtl


.ENDS
