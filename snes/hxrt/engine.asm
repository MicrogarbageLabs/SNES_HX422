; ============================================================
;  engine.asm — the staging copier (F1, core rev 0.31).
;
;  The copier moves one fixed 8,704-byte block from PSRAM into the DMA
;  window at $30:6000-7FFF + $31:6000-61FF. Its registers are at $3C10:
;  source low/mid/high (writing the high byte starts it), busy at $3C13,
;  SD-DMA retries at $3C14.
;
;  It takes the PSRAM bus for each access, as the SD DMA does, so a copy
;  runs with the 65816 off PSRAM: hx_stage_fetch parks it in a WRAM stub.
;  It yields the bus to the ARM's SD DMA and repeats what that interrupts,
;  so a copy and a card read can run at once -- hx_stage_setup, then any
;  file operation, and the release stub starts the copy once parked.
;
;  Replaces the T5 copy engine (hx_copy, hx_fill, the scratch; cores
;  0.5-0.27, git tag leancore-base).
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

.DEFINE HX_S_SRC      $003C10            ; +0..2 source byte address
.DEFINE HX_S_STATUS   $003C13            ; bit 0 = busy

.BASE $00
.RAMSECTION ".hx_engine_vars" BANK 0 SLOT 1
hx_stg_stub    dsb 48                    ; start-and-wait, copied here at init
hx_stage_stuck dsb 1                     ; 1 = a copy never reported finished
hx_rel_src_hi  dsb 1                     ; source high byte for the release stub
.ENDS

.BASE $C0
.SECTION "hx_engine_rt" SEMIFREE ORG ORG_0

; ---------------------------------------------------------------
;  The stub: source high byte in A (8 bit), X/Y 16 bit. It runs from WRAM,
;  so the 65816 is off PSRAM from before the copy starts until after it
;  has finished. The watchdog stops a core that never clears busy from
;  hanging a game; hx_stage_stuck says it fired.
; ---------------------------------------------------------------
.accu 8
.index 16
hx_stg_stub_src:
        sta.l HX_S_SRC+2                 ; start it, from WRAM
        ldy #8
hx_stg_outer:
        ldx #0
hx_stg_inner:
        lda.l HX_S_STATUS
        and #$01
        beq hx_stg_done
        dex
        bne hx_stg_inner
        dey
        bne hx_stg_outer
        lda #1
        sta.l hx_stage_stuck
        rtl
hx_stg_done:
        lda #0
        sta.l hx_stage_stuck
        rtl
hx_stg_stub_end:

; ---------------------------------------------------------------
;  void hx_engine_init(void)   — called by hx_init
; ---------------------------------------------------------------
hx_engine_init:
        php
        sep #$20
.accu 8
        rep #$10
.index 16
        lda #0
        sta.l hx_stage_stuck
        ldx #0
-       lda.l hx_stg_stub_src,x
        sta.l hx_stg_stub,x
        inx
        cpx #(hx_stg_stub_end - hx_stg_stub_src)
        bne -
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_stage_fetch(u32 src)   copy, parked until it is done
;    after php: 5 src low  7 src high
; ---------------------------------------------------------------
hx_stage_fetch:
        php
        rep #$30
.accu 16
.index 16
        lda 5,s
        sta.l HX_S_SRC                   ; low and mid; nothing starts yet
        sep #$20
.accu 8
        lda 7,s
        jsl hx_stg_stub
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_stage_setup(u32 src)
;
;  Loads the source for a copy the release stub will start once the
;  65816 is parked, so it overlaps the file operation that follows.
;    after php: 5 src low  7 src high
; ---------------------------------------------------------------
hx_stage_setup:
        php
        rep #$30
.accu 16
.index 16
        lda 5,s
        sta.l HX_S_SRC
        lda #0
        sta.l hx_rel_copies
        sep #$20
.accu 8
        lda 7,s
        sta.l hx_rel_src_hi
        lda #1
        sta.l hx_rel_copy                ; last: arms it
        plp
        rtl

.ENDS
