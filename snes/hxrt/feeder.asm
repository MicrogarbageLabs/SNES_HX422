; ============================================================
;  feeder.asm -- the PSRAM sound effects' feed pass (core rev 0.42;
;  docs/sram-collision-sfx.md, step 3), hx_vw, and the handle page.
;
;  A PSRAM sound effect plays its head from the data region, then a 4 KB
;  ring in the cart SRAM: voice v (4-15) has the ring at $2D000 +
;  (v - 4) * $1000. The core keeps each fed voice's state (a play sets it
;  up) and tops the rings up from PSRAM itself, in a feed pass: for each
;  voice it reads the voice's place, works out the room, has the mover copy
;  that much and publishes W7 (hx_mix.v; mix_ref.c's feed_pass is the
;  definition). The pass reads PSRAM, so the 65816 waits it out in WRAM:
;  hx_feed, once a frame from hx_frame_begin, starts it from a small WRAM
;  routine and polls until it is done (a short release with no ARM round
;  trip, as the mover's). Nothing fed: no release at all.
;
;  (Revs 0.40-0.41 fed the rings from here, on the 65816: about 200 us of
;  bookkeeping a voice, 2.5 ms a frame with twelve. The core does it now.)
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

.DEFINE MX_VA     $003C90
.DEFINE MX_D      $003C91
.DEFINE TG_FEED   $003C64                 ; W bit 0: a feed pass; R bit 0 running, bit 1 a voice is fed

; The handle page as a symbol, for C (hx_psfx.h's hx_tg): 816-tcc stores to a
; symbol with one sta.l, but to a cast address through a pointer register
; (about a dozen instructions), as actor.asm's hx_act.
.DEFINE hx_tg     $003C60
.EXPORT hx_tg

.BASE $00
.RAMSECTION ".hx_feed_vars" BANK 0 SLOT 1
hx_fp_stub     dsb 40                     ; start-and-wait, copied here at init
hx_feed_stuck  dsb 1                      ; 1 = a pass never reported finished
.ENDS

.BASE $C0
.SECTION "hx_feed_rt" SEMIFREE ORG ORG_0

; ---------------------------------------------------------------
;  The routine, run from WRAM: A 8 bit, X/Y 16 bit. The watchdog (~2 s)
;  keeps a core that never finishes from hanging a game.
; ---------------------------------------------------------------
.accu 8
.index 16
hx_fp_stub_src:
        lda #$01
        sta.l TG_FEED                     ; the pass, from WRAM
        ldy #8
hx_fp_outer:
        ldx #0
hx_fp_inner:
        lda.l TG_FEED
        and #$01
        beq hx_fp_done
        dex
        bne hx_fp_inner
        dey
        bne hx_fp_outer
        lda #1
        sta.l hx_feed_stuck
        rtl
hx_fp_done:
        lda #0
        sta.l hx_feed_stuck
        rtl
hx_fp_stub_end:

; ---------------------------------------------------------------
;  void hx_feed_init(void)   -- called by hx_init (low RAM isn't cleared)
; ---------------------------------------------------------------
hx_feed_init:
        php
        sep #$20
.accu 8
        rep #$10
.index 16
        lda #0
        sta.l hx_feed_stuck
        ldx #0
-       lda.l hx_fp_stub_src,x
        sta.l hx_fp_stub,x
        inx
        cpx #(hx_fp_stub_end - hx_fp_stub_src)
        bne -
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_feed(void)   -- a feed pass, if a voice is being fed
; ---------------------------------------------------------------
hx_feed:
        php
        sep #$20
.accu 8
        rep #$10
.index 16
        lda.l TG_FEED
        and #$02
        beq +
        lda #1
        sta.l hx_in_release               ; the vblank handler stays off PSRAM
        jsl hx_fp_stub
        lda #0
        sta.l hx_in_release
+       plp
        rtl

; ---------------------------------------------------------------
;  void hx_vw(u16 voice, u16 word, u32 value)   -- one mixer voice word
;    after php: 5,s voice  7,s word  9,s value low  11,s value high
;
;  The library's C version took milliseconds a call in 816-tcc (32-bit
;  shifts), which a burst of plays in one frame turned into lag frames.
; ---------------------------------------------------------------
.accu 16
.index 16
hx_vw:
        php
        rep #$30
        lda 5,s
        asl a
        asl a
        asl a
        asl a
        ora 7,s
        sep #$20
.accu 8
        sta.l MX_VA                       ; {voice, word}
        rep #$20
.accu 16
        lda 9,s
        sta.l MX_D                        ; bytes 0, 1
        lda 11,s
        sep #$20
.accu 8
        sta.l MX_D+2                      ; byte 2
        xba
        sta.l MX_D+3                      ; byte 3: writes the word
        plp
        rtl

.ENDS
