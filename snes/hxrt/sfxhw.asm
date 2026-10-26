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
.DEFINE hx_st     $003CE8                 ; steering (rev 0.50), hx_sfx.h's HX_STEER
.EXPORT hx_st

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

; ---------------------------------------------------------------
;  Live voice control: volume, pan and pitch of a playing voice, as a game
;  changes them every frame (a moving sound, an engine's pitch). The C
;  versions took 0.3-0.4 ms a call (32-bit multiplies in 816-tcc); these
;  do their one or two multiplies on the FPGA's multiplier ($3C30, core rev
;  0.35), so they must not be called from an interrupt handler while the
;  game's own code may be using it.
;
;  Writing W3/W4 is all it takes for any voice: an envelope voice's pass
;  takes its step and gains from W21/W22, which the envelope engine works
;  out from W3/W4 every 4 passes (85 us; mix_ref.c).
; ---------------------------------------------------------------
.DEFINE MUL_A     $003C30
.DEFINE MUL_B     $003C32
.DEFINE MUL_P     $003C34                 ; A * B, unsigned, 32 bits

; ---- one voice word from tcc__r0 (low) / tcc__r1 (high); A 16 =
; voice << 4 | word (A/X/Y 16 in and out) ----
hx_vw_r:
        sep #$20
.accu 8
        sta.l MX_VA
        rep #$20
.accu 16
        lda.b tcc__r0
        sta.l MX_D                        ; bytes 0, 1
        lda.b tcc__r1
        sep #$20
.accu 8
        sta.l MX_D+2
        xba
        sta.l MX_D+3                      ; byte 3: writes the word
        rep #$20
.accu 16
        rts

; ---- the gains: A = volume (0-511), X = pan (-128..127) -> tcc__r0 left,
; tcc__r1 right. hx_gains' balance law: the far side turned down by
; (128 - |pan|) / 128 ----
hx_gains_f:
        cmp #512
        bcc +
        lda #511
+       sta.b tcc__r0
        sta.b tcc__r1
        sta.l MUL_A
        txa
        beq _gn_done
        bpl _gn_right
        cmp #$FF80                        ; left: under -128 is -128
        bcs +
        lda #$FF80
+       clc
        adc #128                          ; 128 + pan
        jsr _gn_mul
        sta.b tcc__r1
        rts
_gn_right:
        cmp #128                          ; right: over 127 is 127
        bcc +
        lda #127
+       eor #$FFFF
        sec
        adc #128                          ; 128 - pan
        jsr _gn_mul
        sta.b tcc__r0
_gn_done:
        rts
_gn_mul:                                  ; A = (volume * A) >> 7
        sta.l MUL_B
        lda.l MUL_P                       ; at most 511 * 128: 16 bits
        lsr a
        lsr a
        lsr a
        lsr a
        lsr a
        lsr a
        lsr a
        rts

; ---------------------------------------------------------------
;  u32 hx_gains(u16 vol, s16 pan)    -- a voice's W4
;    after php: 5,s vol  7,s pan
; ---------------------------------------------------------------
hx_gains:
        php
        rep #$30
        lda 7,s
        tax
        lda 5,s
        jsr hx_gains_f
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_voice_mix(u16 voice, u16 vol, s16 pan)
;    after php: 5,s voice  7,s vol  9,s pan
; ---------------------------------------------------------------
hx_voice_mix:
        php
        rep #$30
        lda 5,s
        cmp #16
        bcs +
        lda 9,s
        tax
        lda 7,s
        jsr hx_gains_f
        lda 5,s
        asl a
        asl a
        asl a
        asl a
        ora #4                            ; W4, the gains
        jsr hx_vw_r
+       plp
        rtl

; ---------------------------------------------------------------
;  void hx_voice_pitch(u16 voice, u32 step)   -- W3, 4.16
;    after php: 5,s voice  7,s step low  9,s step high
; ---------------------------------------------------------------
hx_voice_pitch:
        php
        rep #$30
        lda 5,s
        cmp #16
        bcs +
        lda 7,s
        sta.b tcc__r0
        lda 9,s
        sta.b tcc__r1
        lda 5,s
        asl a
        asl a
        asl a
        asl a
        ora #3
        jsr hx_vw_r
+       plp
        rtl

; ---------------------------------------------------------------
;  void hx_voice_bend(u16 voice, u32 step, u16 ratio)
;    W3 = (step * ratio) >> 14, at most $3FFFF (under 4.0, as the FPGA's
;    pitch override): ratio is 2.14, HX_PITCH_ONE = as step says.
;    after php: 5,s voice  7,s step low  9,s step high  11,s ratio
;
;  step is 4.16 (20 bits): (lo * ratio) + (hi * ratio) << 16, two multiplies.
;  t = (step * ratio) >> 16 = P1 >> 16 + P2; W3 = t * 4 + (P1 bits 15-14).
; ---------------------------------------------------------------
hx_voice_bend:
        php
        rep #$30
        lda 5,s
        cmp #16
        bcc +
        brl _vb_out
+       lda 7,s
        sta.l MUL_A
        lda 11,s
        sta.l MUL_B
        lda.l MUL_P
        sta.b tcc__r2                     ; P1 low
        lda.l MUL_P+2
        sta.b tcc__r3                     ; P1 high
        lda 9,s
        and #$000F
        sta.l MUL_A                       ; B is still the ratio
        lda.l MUL_P
        clc
        adc.b tcc__r3
        tax                               ; t low
        lda.l MUL_P+2
        adc #0                            ; t high
        bne _vb_max
        txa
        xba
        and #$00FF
        lsr a
        lsr a
        lsr a
        lsr a
        lsr a
        lsr a
        sta.b tcc__r1                     ; t >> 14
        cmp #4
        bcs _vb_max
        lda.b tcc__r2                     ; P1 bits 15-14
        xba
        and #$00C0
        lsr a
        lsr a
        lsr a
        lsr a
        lsr a
        lsr a
        sta.b tcc__r0
        txa
        asl a
        asl a
        ora.b tcc__r0
        sta.b tcc__r0                     ; (t << 2) | those
        bra _vb_write
_vb_max:
        lda #$FFFF
        sta.b tcc__r0
        lda #$0003
        sta.b tcc__r1
_vb_write:
        lda 5,s
        asl a
        asl a
        asl a
        asl a
        ora #3                            ; W3, the step
        jsr hx_vw_r
_vb_out:
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_steer_list(const hx_steer *list, u16 n)   -- many steers at once
;    after php: 5,s list low  7,s list bank  9,s n
;
;  HX_STEER for each of n 8-byte entries (hx_sfx.h): +0 voice ($FF: skip),
;  +1 handle, +2 volume, +4 ratio, +6 pan. The FPGA does the work; this
;  only makes the five stores an entry, voice last. In C a loop over arrays
;  cost ~105 us a voice (816-tcc's indexing: VC1, rev 0.50), one HX_STEER
;  from plain variables ~22 us.
; ---------------------------------------------------------------
.DEFINE ST_H      $003CE8                 ; the handle
.DEFINE ST_PAN    $003CE9
.DEFINE ST_VOL    $003CEA                 ; +A/+B
.DEFINE ST_RAT    $003CEC                 ; +C/+D
.DEFINE ST_GO     $003CEF                 ; the voice: steers it

hx_steer_list:
        php
        rep #$30
        lda 5,s
        sta.b tcc__r2
        lda 7,s
        sta.b tcc__r2h                    ; [tcc__r2]: the list
        lda 9,s
        beq _sl_done
        tax                               ; entries left
        ldy #0
_sl_loop:
        lda [tcc__r2],y                   ; {handle, voice}
        sta.b tcc__r0
        and #$00FF
        cmp #$00FF
        beq _sl_skip
        lda.b tcc__r0
        xba
        sep #$20
.accu 8
        sta.l ST_H                        ; the handle
        rep #$20
.accu 16
        iny
        iny
        lda [tcc__r2],y
        sta.l ST_VOL                      ; the volume, low then high
        iny
        iny
        lda [tcc__r2],y
        sta.l ST_RAT                      ; the ratio
        iny
        iny
        sep #$20
.accu 8
        lda [tcc__r2],y
        sta.l ST_PAN                      ; the pan
        lda.b tcc__r0
        sta.l ST_GO                       ; the voice, last: the steer
        rep #$20
.accu 16
        iny
        iny
        dex
        bne _sl_loop
        bra _sl_done
_sl_skip:
        tya
        clc
        adc #8
        tay
        dex
        bne _sl_loop
_sl_done:
        plp
        rtl

; ---------------------------------------------------------------
;  u16 hx_semitone_ratio(s16 semis)   -- 2^(semis/12) in 2.14, for
;  hx_voice_bend and HX_SFX_PITCH; -24..24 (outside: the ends), +24 is
;  $FFFF (just under 4.0)
;    after php: 5,s semis
; ---------------------------------------------------------------
hx_semitone_ratio:
        php
        rep #$30
        lda 5,s
        bpl +
        cmp #$FFE8                        ; under -24
        bcs ++
        lda #$FFE8
        bra ++
+       cmp #25
        bcc ++
        lda #24
++      clc
        adc #24
        asl a
        tax
        lda.l hx_semitone_tab,x
        sta.b tcc__r0
        plp
        rtl
hx_semitone_tab:                          ; also HX_SEMITONE(n) in C
        .dw $1000, $10F4, $11F6, $1307, $1429, $155C, $16A1, $17F9, $1966, $1AE9, $1C82, $1E34
        .dw $2000, $21E7, $23EB, $260E, $2851, $2AB7, $2D41, $2FF2, $32CC, $35D1, $3904, $3C68
        .dw $4000, $43CE, $47D6, $4C1C, $50A3, $556E, $5A82, $5FE4, $6598, $6BA2, $7209, $78D1
        .dw $8000, $879C, $8FAD, $9838, $A145, $AADC, $B505, $BFC9, $CB30, $D745, $E412, $F1A2
        .dw $FFFF

.ENDS
