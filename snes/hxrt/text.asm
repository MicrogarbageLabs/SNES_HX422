; ============================================================
;  text.asm — BG1 text: the runtime's hx_text_* calls and hx_fail.
;
;  Mode 0, BG1 2bpp, an 8x8 font of printable ASCII ($20-$7E). Started
;  as the ca65 textmode.inc used by the memtest, with C-callable entry
;  points.
;
;  BG1 tilemap at VRAM word $0000, CHR at word $1000 (95 tiles, to
;  $12F7), palette 0. Call hx_text_init in forced blank, print, then
;  hx_text_screen_on.
;
;  SHADOW MODE (hx_text_shadow_on, lean-audio cores): printing goes to a 2 KB
;  copy of the tilemap in FastROM PSRAM at $FF:0000 (writable: P >= 512 KB,
;  shown by the memtest), and each print arms the vblank handler to DMA
;  the whole copy into VRAM. Nothing touches VRAM mid-frame, so the screen
;  never has to be blanked to print -- the old way, which flickered.
;
;  Two 65816 details this file has to respect:
;    - stz has no long-addressing form, so every zero store through a
;      bank is lda #0 + sta.l
;    - everything lives in ONE section, so the jsr between routines can
;      never end up crossing a bank boundary
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

.DEFINE HX_TEXT_MAP_W $0000
.DEFINE HX_TEXT_CHR_W $1000
.DEFINE HX_TEXT_GLYPHS 95
.DEFINE HX_TEXT_SHADOW $DFF800                ; the shadow tilemap, 2 KB of PSRAM, under the window
.IFGR HX_ROM_BANKS 16
.REDEFINE HX_TEXT_SHADOW $FF0000              ; a 2M ROM fills that bank, and has no window
.ENDIF

.BASE $00
.RAMSECTION ".text_vars" BANK 0 SLOT 1
hx_text_col      dsb 1
hx_text_row      dsb 1
hx_text_tmp      dsb 2
hx_text_shadow   dsb 1                       ; 1 = print to the shadow tilemap
hx_text_tile     dsb 1                       ; shadow mode: the tile being put
.ENDS

.BASE $C0
.SECTION "hx_text" SEMIFREE ORG ORG_0

; ---------------------------------------------------------------
;  void hx_text_init(void)   — forced blank required
; ---------------------------------------------------------------
hx_text_init:
        php
        rep #$10
        sep #$20
.accu 8
.index 16
        lda #0
        sta.l $2105                     ; BGMODE 0
        sta.l $2107                     ; BG1SC: tilemap at word 0, 32x32
        lda #$01
        sta.l $210B                     ; BG1 CHR base = word $1000

        lda #0
        sta.l $2121                     ; CGRAM address 0
        sta.l $2122                     ; colour 0, low
        lda #$14
        sta.l $2122                     ; colour 0, high: dark blue backdrop
        lda #$FF
        sta.l $2122                     ; colour 1, low
        lda #$7F
        sta.l $2122                     ; colour 1, high: white

        lda #$80
        sta.l $2115                     ; VRAM address increments after $2119
        lda #0
        sta.l $2116
        sta.l $2117

        rep #$20
.accu 16
        ldx #0
        lda #0
-       sta.l $2118                     ; clear the tilemap to tile 0
        inx
        cpx #1024
        bne -

        lda #HX_TEXT_CHR_W
        sta.l $2116
        ldx #0
-       sep #$20
.accu 8
        lda.l hx_text_font,x                 ; one 1bpp row
        sta.l $2118                     ; plane 0
        lda #0
        sta.l $2119                     ; plane 1: set pixels become colour 1
        rep #$20
.accu 16
        inx
        cpx #(HX_TEXT_GLYPHS * 8)
        bne -

        sep #$20
.accu 8
        lda #0
        sta.l hx_text_col
        sta.l hx_text_row
        sta.l hx_text_shadow                 ; direct to VRAM until hx_text_shadow_on
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_text_shadow_on(void)   clears the shadow; prints go there from now
; ---------------------------------------------------------------
hx_text_shadow_on:
        php
        rep #$30
.accu 16
.index 16
        ldx #0
        lda #0
-       sta.l HX_TEXT_SHADOW,x
        inx
        inx
        cpx #2048
        bne -
        sep #$20
.accu 8
        lda #1
        sta.l hx_text_shadow
        jsr hx_text_arm
        plp
        rtl

; arm the vblank handler to copy the whole shadow into VRAM
.accu 8
hx_text_arm:
        rep #$20
.accu 16
        lda #HX_TEXT_MAP_W
        sta.l hx_stage_vram
        lda #(HX_TEXT_SHADOW & $FFFF)
        sta.l hx_stage_src
        lda #2048
        sta.l hx_stage_len
        sep #$20
.accu 8
        lda #(HX_TEXT_SHADOW >> 16)
        sta.l hx_stage_bank
        lda #1
        sta.l hx_stage_ready
        rts

; ---------------------------------------------------------------
;  void hx_text_screen_on(void)
; ---------------------------------------------------------------
hx_text_screen_on:
        php
        sep #$20
.accu 8
        lda #$01
        sta.l $212C                     ; main screen: BG1
        lda #0
        sta.l $212D                     ; sub screen: nothing
        lda #$0F
        sta.l $2100                     ; screen on, full brightness
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_text_print(u16 x, u16 y, const char *s)
;    after php: 5,s x   7,s y   9,s string low word   11,s string bank
; ---------------------------------------------------------------
hx_text_print:
        php
        rep #$30
.accu 16
.index 16
        lda 5,s                         ; x
        sep #$20
.accu 8
        sta.l hx_text_col
        rep #$20
.accu 16
        lda 7,s                         ; y
        sep #$20
.accu 8
        sta.l hx_text_row
        rep #$20
.accu 16
        lda 9,s                         ; string, low word
        sta.b tcc__r9
        lda 11,s                        ; string, bank
        sta.b tcc__r9h

        ldy #0
-       sep #$20
.accu 8
        lda [tcc__r9],y
        beq +
        jsr hx_text_putc
        rep #$20
.accu 16
        iny
        bra -
+       plp
        rtl

; ---------------------------------------------------------------
;  void hx_text_hex16(u16 x, u16 y, u16 value)   four hex digits
;  void hx_text_hex8 (u16 x, u16 y, u16 value)   two hex digits
;  void hx_text_dec2 (u16 x, u16 y, u16 value)   two decimal digits
;    after php: 5,s x   7,s y   9,s value
; ---------------------------------------------------------------
hx_text_hex16:
        php
        rep #$30
.accu 16
.index 16
        lda 5,s
        sep #$20
.accu 8
        sta.l hx_text_col
        rep #$20
.accu 16
        lda 7,s
        sep #$20
.accu 8
        sta.l hx_text_row
        rep #$20
.accu 16
        lda 9,s
        xba                             ; high byte first
        sep #$20
.accu 8
        jsr hx_text_hexbyte
        rep #$20
.accu 16
        lda 9,s
        sep #$20
.accu 8
        jsr hx_text_hexbyte
        plp
        rtl

hx_text_hex8:
        php
        rep #$30
.accu 16
.index 16
        lda 5,s
        sep #$20
.accu 8
        sta.l hx_text_col
        rep #$20
.accu 16
        lda 7,s
        sep #$20
.accu 8
        sta.l hx_text_row
        rep #$20
.accu 16
        lda 9,s
        sep #$20
.accu 8
        jsr hx_text_hexbyte
        plp
        rtl

hx_text_dec2:
        php
        rep #$30
.accu 16
.index 16
        lda 5,s
        sep #$20
.accu 8
        sta.l hx_text_col
        rep #$20
.accu 16
        lda 7,s
        sep #$20
.accu 8
        sta.l hx_text_row
        rep #$20
.accu 16
        lda 9,s
        and #$00FF
        ldx #0
-       cmp #10
        bcc +
        sec
        sbc #10
        inx
        bra -
+       sep #$20
.accu 8
        pha                             ; units
        txa                             ; tens
        clc
        adc #'0'
        jsr hx_text_putc
        pla
        clc
        adc #'0'
        jsr hx_text_putc
        plp
        rtl

; ---------------------------------------------------------------
;  Internal: put one character.
;    A (8 bit) = ASCII, at hx_text_col/hx_text_row. Advances hx_text_col, preserves A.
; ---------------------------------------------------------------
.accu 8
.index 16
hx_text_putc:
        pha
        jsr hx_text_char_to_tile             ; A = tile index
        pha

        lda.l hx_text_shadow
        beq hx_text_putc_vram
        pla                             ; shadow: the tile off the stack FIRST
        sta.l hx_text_tile                   ; (it was under the saved X: mangled text)
        phx                             ; tile index at (row*32+col)*2
        rep #$20
.accu 16
        lda.l hx_text_row
        and #$00FF
        asl a
        asl a
        asl a
        asl a
        asl a
        sta.l hx_text_tmp
        lda.l hx_text_col
        and #$00FF
        clc
        adc.l hx_text_tmp
        asl a
        tax
        sep #$20
.accu 8
        lda.l hx_text_tile
        sta.l HX_TEXT_SHADOW,x               ; tile index; the high byte stays 0
        jsr hx_text_arm
        plx
        lda.l hx_text_col
        inc a
        sta.l hx_text_col
        pla
        rts

.accu 8
hx_text_putc_vram:
        lda #$80
        sta.l $2115
        rep #$20
.accu 16
        lda.l hx_text_row
        and #$00FF
        asl a
        asl a
        asl a
        asl a
        asl a                           ; row * 32
        sta.l hx_text_tmp
        lda.l hx_text_col
        and #$00FF
        clc
        adc.l hx_text_tmp
        clc
        adc #HX_TEXT_MAP_W
        sta.l $2116                     ; VRAM word address
        sep #$20
.accu 8
        pla
        sta.l $2118                     ; tile index
        lda #0
        sta.l $2119                     ; palette 0, no flip
        lda.l hx_text_col
        inc a
        sta.l hx_text_col
        pla
        rts

; ASCII -> tile: $20-$7E are tiles 0-94; anything else a space.
hx_text_char_to_tile:
        cmp #$7F
        bcs @space
        sec
        sbc #$20
        bcc @space
        rts
@space: lda #0
        rts

; A (8 bit) = byte: prints two hex digits.
hx_text_hexbyte:
        pha
        lsr a
        lsr a
        lsr a
        lsr a
        jsr hx_text_hexdigit
        pla
        and #$0F
hx_text_hexdigit:
        cmp #10
        bcc +
        clc
        adc #'A'-10
        bra ++
+       clc
        adc #'0'
++      jmp hx_text_putc                     ; its rts returns to our caller

; ---------------------------------------------------------------
;  void hx_fail(const char *what, u16 status)   never returns
;    after php: 5,s what low   7,s what bank   9,s status
;
;  Whatever the screen was doing (mode 7, HDMA, an FMV's leftovers, a
;  callback holding it blank), this puts up a plain text screen with what
;  on line 10 and STATUS and four hex digits on line 12, and stops there.
;  Interrupts go off first, so nothing writes the PPU after it: no NMI, no
;  IRQ, no HDMA, no game callback, no staged upload. Sound is left
;  playing. Works without the HX-422 too (no core, no shadow text).
; ---------------------------------------------------------------
hx_fail:
        php
        sep #$20
.accu 8
        rep #$10
.index 16
        lda #$80
        sta.l $002100                    ; forced blank
        lda #0
        sta.l $004200                    ; no NMI, no IRQ
        sta.l hx_nmitimen                ; nor after a release
        sta.l $00420C                    ; no HDMA
        sta.l hx_stage_ready
        sta.l hx_nmi_cb_on
        sta.l $002106                    ; no mosaic
        sta.l $002123                    ; no windows
        sta.l $002124
        sta.l $002125
        sta.l $00212E
        sta.l $00212F
        sta.l $002130                    ; no colour math
        sta.l $002131
        sta.l $002133                    ; no interlace, no overscan
        sta.l $00210D                    ; BG1 scroll 0, written twice each
        sta.l $00210D
        sta.l $00210E
        sta.l $00210E
        jsl hx_text_init                     ; mode 0, the font, the map cleared; direct to VRAM

        rep #$20
.accu 16
        lda 5,s
        sta.b tcc__r9
        lda 7,s
        sta.b tcc__r9h
        sep #$20
.accu 8
        lda #2
        sta.l hx_text_col
        lda #10
        sta.l hx_text_row
        ldy #0
-       lda [tcc__r9],y
        beq +
        jsr hx_text_putc
        iny
        cpy #28                          ; one line at most
        bne -
+
        lda #2
        sta.l hx_text_col
        lda #12
        sta.l hx_text_row
        ldx #0
-       lda.l hx_fail_status,x
        beq +
        jsr hx_text_putc
        inx
        bra -
+       lda 10,s                         ; the status, high byte first
        jsr hx_text_hexbyte
        lda 9,s
        jsr hx_text_hexbyte

        jsl hx_text_screen_on
-       bra -

hx_fail_status:
        .db "STATUS ", 0

; ---------------------------------------------------------------
;  8x8 1bpp font: printable ASCII, $20 (space) to $7E (~); tile = char - $20
; ---------------------------------------------------------------
hx_text_font:
    .db $00,$00,$00,$00,$00,$00,$00,$00   ; space
    .db $18,$18,$18,$18,$18,$00,$18,$00   ; !
    .db $66,$66,$24,$00,$00,$00,$00,$00   ; "
    .db $66,$66,$FF,$66,$FF,$66,$66,$00   ; #
    .db $18,$3E,$60,$3C,$06,$7C,$18,$00   ; $
    .db $62,$66,$0C,$18,$30,$66,$46,$00   ; %
    .db $38,$6C,$38,$76,$DC,$CC,$76,$00   ; &
    .db $18,$18,$30,$00,$00,$00,$00,$00   ; '
    .db $0C,$18,$30,$30,$30,$18,$0C,$00   ; (
    .db $30,$18,$0C,$0C,$0C,$18,$30,$00   ; )
    .db $00,$66,$3C,$FF,$3C,$66,$00,$00   ; *
    .db $00,$18,$18,$7E,$18,$18,$00,$00   ; +
    .db $00,$00,$00,$00,$00,$18,$18,$30   ; ,
    .db $00,$00,$00,$7E,$00,$00,$00,$00   ; -
    .db $00,$00,$00,$00,$00,$18,$18,$00   ; .
    .db $02,$06,$0C,$18,$30,$60,$40,$00   ; /
    .db $3C,$66,$6E,$7E,$76,$66,$3C,$00   ; 0
    .db $18,$38,$18,$18,$18,$18,$7E,$00   ; 1
    .db $3C,$66,$06,$0C,$18,$30,$7E,$00   ; 2
    .db $3C,$66,$06,$1C,$06,$66,$3C,$00   ; 3
    .db $0C,$1C,$3C,$6C,$7E,$0C,$0C,$00   ; 4
    .db $7E,$60,$7C,$06,$06,$66,$3C,$00   ; 5
    .db $1C,$30,$60,$7C,$66,$66,$3C,$00   ; 6
    .db $7E,$06,$0C,$18,$30,$30,$30,$00   ; 7
    .db $3C,$66,$66,$3C,$66,$66,$3C,$00   ; 8
    .db $3C,$66,$66,$3E,$06,$0C,$38,$00   ; 9
    .db $00,$18,$18,$00,$18,$18,$00,$00   ; :
    .db $00,$18,$18,$00,$18,$18,$30,$00   ; ;
    .db $06,$0C,$18,$30,$18,$0C,$06,$00   ; <
    .db $00,$00,$7E,$00,$7E,$00,$00,$00   ; =
    .db $60,$30,$18,$0C,$18,$30,$60,$00   ; >
    .db $3C,$66,$06,$0C,$18,$00,$18,$00   ; ?
    .db $3C,$66,$6E,$6E,$60,$62,$3C,$00   ; @
    .db $3C,$66,$66,$7E,$66,$66,$66,$00   ; A
    .db $7C,$66,$66,$7C,$66,$66,$7C,$00   ; B
    .db $3C,$66,$60,$60,$60,$66,$3C,$00   ; C
    .db $78,$6C,$66,$66,$66,$6C,$78,$00   ; D
    .db $7E,$60,$60,$7C,$60,$60,$7E,$00   ; E
    .db $7E,$60,$60,$7C,$60,$60,$60,$00   ; F
    .db $3C,$66,$60,$6E,$66,$66,$3C,$00   ; G
    .db $66,$66,$66,$7E,$66,$66,$66,$00   ; H
    .db $3C,$18,$18,$18,$18,$18,$3C,$00   ; I
    .db $1E,$0C,$0C,$0C,$0C,$6C,$38,$00   ; J
    .db $66,$6C,$78,$70,$78,$6C,$66,$00   ; K
    .db $60,$60,$60,$60,$60,$60,$7E,$00   ; L
    .db $63,$77,$7F,$6B,$63,$63,$63,$00   ; M
    .db $66,$76,$7E,$6E,$66,$66,$66,$00   ; N
    .db $3C,$66,$66,$66,$66,$66,$3C,$00   ; O
    .db $7C,$66,$66,$7C,$60,$60,$60,$00   ; P
    .db $3C,$66,$66,$66,$6E,$6C,$3A,$00   ; Q
    .db $7C,$66,$66,$7C,$78,$6C,$66,$00   ; R
    .db $3C,$66,$60,$3C,$06,$66,$3C,$00   ; S
    .db $7E,$18,$18,$18,$18,$18,$18,$00   ; T
    .db $66,$66,$66,$66,$66,$66,$3C,$00   ; U
    .db $66,$66,$66,$66,$66,$3C,$18,$00   ; V
    .db $63,$63,$63,$6B,$7F,$77,$63,$00   ; W
    .db $66,$66,$3C,$18,$3C,$66,$66,$00   ; X
    .db $66,$66,$3C,$18,$18,$18,$18,$00   ; Y
    .db $7E,$06,$0C,$18,$30,$60,$7E,$00   ; Z
    .db $3C,$30,$30,$30,$30,$30,$3C,$00   ; [
    .db $40,$60,$30,$18,$0C,$06,$02,$00   ; backslash
    .db $3C,$0C,$0C,$0C,$0C,$0C,$3C,$00   ; ]
    .db $18,$3C,$66,$00,$00,$00,$00,$00   ; ^
    .db $00,$00,$00,$00,$00,$00,$00,$FF   ; _
    .db $30,$18,$08,$00,$00,$00,$00,$00   ; `
    .db $00,$00,$3C,$06,$3E,$66,$3E,$00   ; a
    .db $60,$60,$7C,$66,$66,$66,$7C,$00   ; b
    .db $00,$00,$3C,$60,$60,$60,$3C,$00   ; c
    .db $06,$06,$3E,$66,$66,$66,$3E,$00   ; d
    .db $00,$00,$3C,$66,$7E,$60,$3C,$00   ; e
    .db $1C,$30,$7C,$30,$30,$30,$30,$00   ; f
    .db $00,$00,$3E,$66,$66,$3E,$06,$3C   ; g
    .db $60,$60,$7C,$66,$66,$66,$66,$00   ; h
    .db $18,$00,$38,$18,$18,$18,$3C,$00   ; i
    .db $06,$00,$0E,$06,$06,$06,$66,$3C   ; j
    .db $60,$60,$66,$6C,$78,$6C,$66,$00   ; k
    .db $38,$18,$18,$18,$18,$18,$3C,$00   ; l
    .db $00,$00,$66,$7F,$6B,$6B,$63,$00   ; m
    .db $00,$00,$7C,$66,$66,$66,$66,$00   ; n
    .db $00,$00,$3C,$66,$66,$66,$3C,$00   ; o
    .db $00,$00,$7C,$66,$66,$7C,$60,$60   ; p
    .db $00,$00,$3E,$66,$66,$3E,$06,$06   ; q
    .db $00,$00,$6C,$76,$60,$60,$60,$00   ; r
    .db $00,$00,$3E,$60,$3C,$06,$7C,$00   ; s
    .db $30,$30,$7C,$30,$30,$30,$1C,$00   ; t
    .db $00,$00,$66,$66,$66,$66,$3E,$00   ; u
    .db $00,$00,$66,$66,$66,$3C,$18,$00   ; v
    .db $00,$00,$63,$6B,$6B,$7F,$36,$00   ; w
    .db $00,$00,$66,$3C,$18,$3C,$66,$00   ; x
    .db $00,$00,$66,$66,$66,$3E,$06,$3C   ; y
    .db $00,$00,$7E,$0C,$18,$30,$7E,$00   ; z
    .db $0E,$18,$18,$70,$18,$18,$0E,$00   ; {
    .db $18,$18,$18,$18,$18,$18,$18,$00   ; |
    .db $70,$18,$18,$0E,$18,$18,$70,$00   ; }
    .db $00,$00,$32,$6C,$4C,$00,$00,$00   ; ~

.ENDS
