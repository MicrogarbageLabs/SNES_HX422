; ============================================================
;  mover.asm -- the PSRAM -> second-bus mover (core rev 0.38,
;  hx_mover.v; docs/sram-collision-sfx.md, step 1).
;
;  The mover copies a block of PSRAM into the cart SRAM. It takes the
;  PSRAM bus for each read, so the 65816 must be off PSRAM while it runs:
;  hx_move parks it in a small WRAM routine that starts the move and
;  polls busy -- a short release with no ARM round trip. hx_in_release is
;  set across it, so the vblank handler neither calls the game's NMI
;  callback (ROM code) nor runs a staged upload from PSRAM meanwhile. A
;  game's own IRQ handler must not run from PSRAM during a move either.
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

.DEFINE HX_MV_REGS   $003C10             ; +0..2 src, +3..5 dst, +6..7 len
.DEFINE HX_MV_CTRL   $003C18             ; W bit 0 start; R bit 0 busy

.BASE $00
.RAMSECTION ".hx_mover_vars" BANK 0 SLOT 1
hx_mv_stub     dsb 40                    ; start-and-wait, copied here at init
hx_move_stuck  dsb 1                     ; 1 = a move never reported finished
.ENDS

.BASE $C0
.SECTION "hx_mover_rt" SEMIFREE ORG ORG_0

; ---------------------------------------------------------------
;  The routine, run from WRAM: A 8 bit, X/Y 16 bit. The 65816 is off
;  PSRAM from before the move starts until after it has finished. The
;  watchdog (~2 s) keeps a core that never clears busy from hanging a
;  game; hx_move_stuck says it fired.
; ---------------------------------------------------------------
.accu 8
.index 16
hx_mv_stub_src:
        lda #$01
        sta.l HX_MV_CTRL                 ; start it, from WRAM
        ldy #8
hx_mv_outer:
        ldx #0
hx_mv_inner:
        lda.l HX_MV_CTRL
        and #$01
        beq hx_mv_done
        dex
        bne hx_mv_inner
        dey
        bne hx_mv_outer
        lda #1
        sta.l hx_move_stuck
        rtl
hx_mv_done:
        lda #0
        sta.l hx_move_stuck
        rtl
hx_mv_stub_end:

; ---------------------------------------------------------------
;  void hx_mover_init(void)   -- called by hx_init
; ---------------------------------------------------------------
hx_mover_init:
        php
        sep #$20
.accu 8
        rep #$10
.index 16
        lda #0
        sta.l hx_move_stuck
        ldx #0
-       lda.l hx_mv_stub_src,x
        sta.l hx_mv_stub,x
        inx
        cpx #(hx_mv_stub_end - hx_mv_stub_src)
        bne -
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_move(u32 psram_src, u32 sram_dst, u16 len)
;
;  Copies len bytes (rounded down to even; the source's bit 0 is ignored)
;  from PSRAM byte address psram_src to the cart SRAM at sram_dst, and
;  returns when it is done. A PSRAM byte address is the SNES's: $40:0000
;  is 0x400000, $C0:0000 is 0x000000 (lean-core-architecture.md).
;    after php: 5 src low  7 src high  9 dst low  11 dst high  13 len
; ---------------------------------------------------------------
.accu 16
hx_move:
        php
        rep #$30
.accu 16
.index 16
        lda 5,s
        sta.l HX_MV_REGS+0               ; source low, mid
        lda 9,s
        sta.l HX_MV_REGS+3               ; destination low, mid
        lda 13,s
        sta.l HX_MV_REGS+6               ; length
        sep #$20
.accu 8
        lda 7,s
        sta.l HX_MV_REGS+2               ; source high
        lda 11,s
        sta.l HX_MV_REGS+5               ; destination high
        lda #1
        sta.l hx_in_release              ; the vblank handler stays off PSRAM
        jsl hx_mv_stub
        lda #0
        sta.l hx_in_release
        plp
        rtl

.ENDS
