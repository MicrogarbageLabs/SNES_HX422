;============================================================
;  sfxhw.asm -- the handle page as a symbol, and hx_vw.
;
;  The handle page (and the effects page) as symbols, for C (hx_sfx.h's hx_tg,
;  hx_fx.h's hx_fxr): 816-tcc stores to a
;  symbol with one sta.l, but to a cast address through a pointer register
;  (about a dozen instructions), as actor.asm's hx_act.
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

.DEFINE MX_VA     $003C90
.DEFINE MX_D      $003C91

.DEFINE hx_tg     $003C60
.EXPORT hx_tg
.DEFINE hx_fxr    $003CE0                 ; the effects page (rev 0.49), hx_fx.h
.EXPORT hx_fxr

.BASE $C0
.SECTION "hx_sfxhw_rt" SEMIFREE ORG ORG_0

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
