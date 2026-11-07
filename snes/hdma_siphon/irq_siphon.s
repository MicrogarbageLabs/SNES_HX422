; ============================================================
;  irq_siphon.s -- the H-blank VRAM siphon with H-IRQ timing + one GP-DMA
;  trigger per line, swept live from the joypad.
;
;  Each siphon line, one write of $07 to MDMAEN runs three channels back to
;  back with no CPU in between:
;
;      ch0  fixed, mode 0 -> $2100   1 byte  $80     force blank on
;      ch1  mode 1        -> $2118   N bytes         VRAM data
;      ch2  fixed, mode 0 -> $2100   1 byte  $0F     force blank off
;
;  The CPU only decides WHEN. Interrupts stay masked (sei) the whole time;
;  the H-IRQ is used as a flag, never vectored. Two trigger modes:
;
;      W  wai, then sta MDMAEN       wakes a fixed few cycles after HTIME
;      S  spin on TIMEUP ($4211)     up to one poll loop (~42-52 master) late
;
;  The band's first line comes from an H+V IRQ at (SIP_FIRST, HTIME); the
;  rest from the every-line H-IRQ.
;
;  Joypad (live):
;      Left/Right   HTIME -/+ 2        L/R    HTIME -/+ 8
;      Up/Down      bytes/line +/- 2   (2..32)
;      A            trigger mode W <-> S
;      Select       image placement L (flush left) <-> C (centred)
;
;  Bottom line reads e.g.  H264 B20 W L  (decimal HTIME, bytes/line).
;
;  What's on screen:
;
;    lines 1-40    VERIFY band: last frame's siphon output. Solid colour
;                  tiles = good; MAGENTA = a byte that never landed; colour
;                  change part-way down a tile = shifted/doubled byte; BLACK
;                  = past this setting's byte count (not tested).
;    band          SIP_FIRST..+SIP_LINES-1: diagonal stripes, 240 px wide
;                  with WHITE edge markers in its first and last pixel
;                  columns. Left-edge notches/noise = blank ran into the
;                  next line (too late / too many bytes). Missing RIGHT
;                  marker = blank started inside the image (HTIME too early).
;    sprites       OBJ=1: columns at x=8 and x=200 (solid 8x8).
;                  OBJ=2: a grid of outlined 8x8 boxes (yellow frame, blue
;                  fill) down the band, 6 columns at x = 8, 48 .. 208: with
;                  the blank moved earlier (Left / L), watch which columns
;                  and rows of boxes come back whole. A missing sliver is a
;                  box gone on that line; a broken frame a part-fetched one.
;
;  Build-time knobs (ca65 -D): SIP_FIRST, SIP_LINES, OBJ.
;
;  Public domain (CC0). No warranty.
; ============================================================

.p816
.smart +

.ifndef SIP_FIRST
    SIP_FIRST = 48
.endif
.ifndef SIP_LINES
    SIP_LINES = 150
.endif
.ifndef OBJ
    OBJ = 0
.endif

MAX_B      = 32
STREAM_MAX = SIP_LINES * MAX_B
BUF_BYTES  = 5120                   ; 160 tiles: the verify band

.assert SIP_LINES >= 2, error, "SIP_LINES must be >= 2"
.assert SIP_FIRST + SIP_LINES <= 216, error, "band runs into the status line"
.assert STREAM_MAX <= BUF_BYTES, error, "SIP_LINES * 32 exceeds the verify band"

; ---- registers ----
INIDISP  = $2100
OBSEL    = $2101
OAMADDL  = $2102
OAMADDH  = $2103
OAMDATA  = $2104
BGMODE   = $2105
BG1SC    = $2107
BG2SC    = $2108
BG3SC    = $2109
BG12NBA  = $210B
BG34NBA  = $210C
BG2HOFS  = $210F
VMAIN    = $2115
VMADDL   = $2116
VMDATAL  = $2118
M7SEL    = $211A
CGADD    = $2121
CGDATA   = $2122
TM       = $212C
COLDATA  = $2132
SETINI   = $2133
NMITIMEN = $4200
WRIO     = $4201
WRMPYA   = $4202
WRMPYB   = $4203
HTIMEL   = $4207
VTIMEL   = $4209
MDMAEN   = $420B
HDMAEN   = $420C
MEMSEL   = $420D
RDNMI    = $4210
TIMEUP   = $4211
HVBJOY   = $4212
RDMPYL   = $4216
JOY1L    = $4218

; ---- VRAM map (words) ----
BUF_A    = $0000
BUF_B    = $1000
BG2_CHR  = $2000
BG1_MAP  = $3000
BG2_MAP  = $3400
BG3_MAP  = $3800
OBJ_CHR  = $4000
BG3_CHR  = $6000

TEXT_ROW = 27
TEXT_COL = 2
TEXT_LEN = 12
TXT      = $3000                    ; BG3 map: palette 4 (CGRAM 16-19) + priority

; ---- direct page ----
DISP     = $00          ; 0 = A displayed (B hidden), 1 = B displayed
NMI_DONE = $01
MODE     = $02          ; 0 = wai, 1 = spin
ALIGN    = $03          ; 0 = flush left, 1 = centred
HT       = $04          ; 16: HTIME
LB       = $06          ; 16: bytes/line
PAD      = $08          ; 16: last frame's joypad
EDGE     = $0A          ; 16: newly pressed
USED     = $0C          ; 16: LB * SIP_LINES rounded to whole tiles
TAIL     = $0E          ; 16: BUF_BYTES - USED (cleared to black)
LINES    = $10          ; band lines left after the first
DIG      = $12          ; 3 x 16: hundreds, tens, ones
TMP      = $18
TEXT     = $20          ; TEXT_LEN words

; ---- joypad bits (JOY1L/H as one word) ----
PAD_B      = $8000
PAD_SELECT = $2000
PAD_UP     = $0800
PAD_DOWN   = $0400
PAD_LEFT   = $0200
PAD_RIGHT  = $0100
PAD_A      = $0080
PAD_L      = $0020
PAD_R      = $0010

HT_MIN   = 180
HT_MAX   = 339

; ---- the stream pattern (same as hdma_siphon.s) ----
; byte i = byte (i mod 32) of solid 4bpp tile (i / 32), colour 1 + tile mod 14
.macro SB idx
    .byte (((1 + (((idx) / 32) .mod 14)) >> (((((idx) .mod 32) / 16) * 2) + ((idx) & 1))) & 1) * $FF
.endmacro

.segment "CODE"

; ============================================================
reset:
    sei
    clc
    xce
    rep #$38
    .a16
    .i16
    ldx #$1FFF
    txs
    lda #$0000
    tcd
    sep #$20
    .a8
    phk
    plb

    lda #$8F
    sta INIDISP
    stz NMITIMEN
    stz HDMAEN
    stz MDMAEN
    stz MEMSEL
    lda #$FF
    sta WRIO

    ; PPU registers $2101-$2133 to known values
    ldx #$2101
@zero1:
    stz a:$0000,x
    inx
    cpx #$210D
    bne @zero1
@scroll:                            ; $210D-$2114 write-twice: 0,0
    stz a:$0000,x
    stz a:$0000,x
    inx
    cpx #$2115
    bne @scroll
    ldx #$210E                      ; BG1/2/3 VOFS = -1: BG line 0 on screen line 1
@vofs:
    lda #$FF
    sta a:$0000,x
    lda #$03
    sta a:$0000,x
    inx
    inx
    cpx #$2114
    bne @vofs
    stz M7SEL
    ldx #$211B
@m7:
    stz a:$0000,x
    stz a:$0000,x
    inx
    cpx #$2121
    bne @m7
    ldx #$2123
@zero2:
    stz a:$0000,x
    inx
    cpx #$2134
    bne @zero2
    lda #$E0
    sta COLDATA
    stz SETINI

    ; ---- VRAM: all zero ----
    lda #$80
    sta VMAIN
    ldx #$0000
    stx VMADDL
    ldx #$1809
    stx $4300
    ldx #.loword(zero_byte)
    stx $4302
    stz $4304
    ldx #$0000
    stx $4305
    lda #$01
    sta MDMAEN

    ; ---- BG2 CHR: tile 1 stripes, 2 + right marker, 3 + left marker ----
    ldx #BG2_CHR + 16
    stx VMADDL
    ldx #$0000
@chr2:
    lda bg2_tiles,x
    sta VMDATAL
    lda bg2_tiles+1,x
    sta VMDATAL+1
    inx
    inx
    cpx #bg2_tiles_end - bg2_tiles
    bne @chr2

    ; ---- BG3 CHR: font, tiles 1..16, 2bpp plane 0 only ----
    ldx #BG3_CHR + 8
    stx VMADDL
    ldx #$0000
@font:
    lda font,x
    sta VMDATAL
    stz VMDATAL+1
    inx
    cpx #font_end - font
    bne @font

    ; ---- OBJ tile 0: solid colour 1 ----
    ldx #OBJ_CHR
    stx VMADDL
    ldy #8
@obj:
    lda #$FF
    sta VMDATAL
    stz VMDATAL+1
    dey
    bne @obj
.if OBJ = 2
    ; ---- OBJ tile 1: an outlined box, colour 1 frame, colour 2 fill (OBJ=2) ----
    ldx #OBJ_CHR + 16
    stx VMADDL
    ldx #$0000
@box:
    lda box_tile,x
    sta VMDATAL
    lda box_tile+1,x
    sta VMDATAL+1
    inx
    inx
    cpx #16
    bne @box
.endif

    rep #$20
    .a16
    ; ---- BG1 map: verify band tiles 0..159 (palette 0), rest tile 255 ----
    ldx #BG1_MAP
    stx VMADDL
    ldx #$0000
@map1:
    txa
    cpx #160
    bcc :+
    lda #255
:   sta VMDATAL
    inx
    cpx #1024
    bne @map1

    ; ---- BG2 map: rows 5..25 = 240 px image (cols 0-29), rest blank ----
    ldx #BG2_MAP
    stx VMADDL
    ldx #$0000
@map2:
    txa
    lsr
    lsr
    lsr
    lsr
    lsr                             ; row
    cmp #5
    bcc @blank
    cmp #26
    bcs @blank
    txa
    and #31                         ; col
    beq @left
    cmp #29
    beq @right
    bcs @blank
    lda #$0401                      ; stripes, palette 1
    bra @put
@left:
    lda #$0403
    bra @put
@right:
    lda #$0402
    bra @put
@blank:
    lda #$0000
@put:
    sta VMDATAL
    inx
    cpx #1024
    bne @map2
    sep #$20
    .a8

    ; ---- CGRAM ----
    stz CGADD
    ldx #$0000
@pal:
    lda palette,x
    sta CGDATA
    inx
    cpx #palette_end - palette
    bne @pal
    lda #128
    sta CGADD
    stz CGDATA
    stz CGDATA
    lda #<$03FF                     ; OBJ colour 1 = yellow
    sta CGDATA
    lda #>$03FF
    sta CGDATA
.if OBJ = 2
    lda #<$5000                     ; OBJ colour 2 = dark blue (the boxes' fill)
    sta CGDATA
    lda #>$5000
    sta CGDATA
.endif

    ; ---- OAM ----
    stz OAMADDL
    stz OAMADDH
    ldx #128
@oam_off:
    stz OAMDATA
    lda #$F0
    sta OAMDATA
    stz OAMDATA
    stz OAMDATA
    dex
    bne @oam_off
    ldx #32
@oam_hi:
    stz OAMDATA
    dex
    bne @oam_hi
.if OBJ = 2
    ; the grid: 6 columns (x = 8 + 40 c) x the band's rows of 8 lines, tile 1
    stz OAMADDL
    stz OAMADDH
    ldy #$0000                      ; row
@grow:
    ldx #$0000                      ; column
@gcol:
    lda gridx,x
    sta OAMDATA
    tya
    asl
    asl
    asl
    clc
    adc #SIP_FIRST
    sta OAMDATA
    lda #1
    sta OAMDATA
    lda #$30
    sta OAMDATA
    inx
    cpx #6
    bne @gcol
    iny
    cpy #SIP_LINES / 8
    bne @grow
.elseif OBJ
    stz OAMADDL
    stz OAMADDH
    ldy #$0000
@col:
    tya
    asl
    asl
    asl
    clc
    adc #SIP_FIRST
    pha
    lda #8
    sta OAMDATA
    pla
    pha
    sta OAMDATA
    stz OAMDATA
    lda #$30
    sta OAMDATA
    lda #200
    sta OAMDATA
    pla
    sta OAMDATA
    stz OAMDATA
    lda #$30
    sta OAMDATA
    iny
    cpy #(SIP_LINES + 7) / 8
    bne @col
.endif

    ; ---- PPU setup ----
    lda #$09                        ; mode 1, BG3 priority
    sta BGMODE
    lda #(BG1_MAP >> 10) << 2
    sta BG1SC
    lda #(BG2_MAP >> 10) << 2
    sta BG2SC
    lda #(BG3_MAP >> 10) << 2
    sta BG3SC
    lda #((BG2_CHR >> 12) << 4) | (BUF_A >> 12)
    sta BG12NBA
    lda #BG3_CHR >> 12
    sta BG34NBA
    lda #OBJ_CHR >> 13
    sta OBSEL
    lda #$07 | ((OBJ <> 0) * $10)
    sta TM

    ; ---- the three siphon channels (fixed parts) ----
    lda #$08                        ; ch0: fixed source, mode 0 -> $2100
    sta $4300
    stz $4301
    ldx #.loword(byte_80)
    stx $4302
    stz $4304
    lda #$01                        ; ch1: mode 1 -> $2118/9
    sta $4310
    lda #$18
    sta $4311
    stz $4314
    lda #$08                        ; ch2: fixed source, mode 0 -> $2100
    sta $4320
    stz $4321
    ldx #.loword(byte_0F)
    stx $4322
    stz $4324

    ; ---- defaults ----
    stz MODE
    stz ALIGN
    ldx #264
    stx HT
    ldx #20
    stx LB
    ldx #$FFFF                      ; ignore anything held at power-on
    stx PAD
    jsr settings

    ; first frame: A displayed, siphon fills B
    stz DISP
    stz NMI_DONE
    ldx #BUF_A
    jsr fill_buf
    ldx #BUF_B
    jsr fill_buf
    jsr nmi_text
    jsr point_hidden

@vb_out:
    lda HVBJOY
    bmi @vb_out
@vb_in:
    lda HVBJOY
    bpl @vb_in
    lda #$0F
    sta INIDISP
    lda RDNMI
    lda #$81                        ; NMI + auto-joypad
    sta NMITIMEN

; ============================================================
;  frame loop
; ============================================================
frame:
    lda NMI_DONE
    beq frame
    stz NMI_DONE

@joy:                               ; auto-read done?
    lda HVBJOY
    lsr
    bcs @joy
    jsr do_pad

    ; ---- arm the band ----
    ldx #.loword(stream)
    stx $4312
    ldx #1
    stx $4305
    stx $4325
    ldy LB
    sty $4315
    lda #SIP_LINES - 1
    sta LINES
    rep #$20
    .a16
    lda HT
    sta HTIMEL
    lda #SIP_FIRST
    sta VTIMEL
    sep #$20
    .a8
    bit TIMEUP                      ; drop any stale flag
    lda MODE
    bne spin_band

; ---- W: wai ----
    lda #$B1                        ; NMI + H/V IRQ (one shot at the band top) + joypad
    sta NMITIMEN
    lda #$07
    wai
    sta MDMAEN
    bit TIMEUP
    lda #$91                        ; NMI + H-IRQ every line + joypad
    sta NMITIMEN
    lda #$07
    stx $4305
    stx $4325
    sty $4315
@wl:
    wai
    sta MDMAEN
    bit TIMEUP
    stx $4305
    stx $4325
    sty $4315
    dec LINES
    bne @wl
    bra band_done

; ---- S: spin on TIMEUP ----
spin_band:
    lda #$B1
    sta NMITIMEN
    lda #$07
@sf:
    bit TIMEUP
    bpl @sf
    sta MDMAEN
    lda #$91
    sta NMITIMEN
    lda #$07
    stx $4305
    stx $4325
    sty $4315
@sl:
    bit TIMEUP
    bpl @sl
    sta MDMAEN
    stx $4305
    stx $4325
    sty $4315
    dec LINES
    bne @sl

band_done:
    lda #$81
    sta NMITIMEN
    jmp frame

; ============================================================
;  joypad -> settings
; ============================================================
do_pad:
    rep #$20
    .a16
    lda JOY1L
    sta TMP
    lda PAD
    eor #$FFFF
    and TMP
    sta EDGE
    lda TMP
    sta PAD

    lda EDGE
    bit #PAD_RIGHT
    beq :+
    lda #2
    jsr ht_add
:   lda EDGE
    bit #PAD_LEFT
    beq :+
    lda #$FFFE
    jsr ht_add
:   lda EDGE
    bit #PAD_R
    beq :+
    lda #8
    jsr ht_add
:   lda EDGE
    bit #PAD_L
    beq :+
    lda #$FFF8
    jsr ht_add
:   lda EDGE
    bit #PAD_UP
    beq :+
    lda LB
    cmp #MAX_B
    bcs :+
    inc a
    inc a
    sta LB
:   lda EDGE
    bit #PAD_DOWN
    beq :+
    lda LB
    cmp #3
    bcc :+
    dec a
    dec a
    sta LB
:   sep #$20
    .a8
    lda EDGE
    bit #<PAD_A
    beq :+
    lda MODE
    eor #$01
    sta MODE
:   lda EDGE+1
    bit #>PAD_SELECT
    beq :+
    lda ALIGN
    eor #$01
    sta ALIGN
:   ; fall through

; USED/TAIL + status text from the current settings (A8 in, A8 out)
settings:
    lda LB
    sta WRMPYA
    lda #SIP_LINES
    sta WRMPYB
    nop                             ; 8 cycles for the multiplier
    nop
    nop
    nop
    rep #$20
    .a16
    lda RDMPYL
    clc
    adc #31
    and #$FFE0
    sta USED
    lda #BUF_BYTES
    sec
    sbc USED
    sta TAIL

    lda #11 | TXT                   ; H
    sta TEXT
    lda HT
    jsr to_dec
    lda DIG
    jsr digit
    sta TEXT+2
    lda DIG+2
    jsr digit
    sta TEXT+4
    lda DIG+4
    jsr digit
    sta TEXT+6
    stz TEXT+8
    lda #12 | TXT                   ; B
    sta TEXT+10
    lda LB
    jsr to_dec
    lda DIG+2
    jsr digit
    sta TEXT+12
    lda DIG+4
    jsr digit
    sta TEXT+14
    stz TEXT+16
    ldx #13 | TXT                   ; W
    lda MODE
    and #$00FF
    beq :+
    ldx #14 | TXT                   ; S
:   stx TEXT+18
    stz TEXT+20
    ldx #15 | TXT                   ; L
    lda ALIGN
    and #$00FF
    beq :+
    ldx #16 | TXT                   ; C
:   stx TEXT+22
    sep #$20
    .a8
    rts

; A16: HT += A, clamped to HT_MIN..HT_MAX
.a16
ht_add:
    clc
    adc HT
    cmp #HT_MIN
    bcs :+
    lda #HT_MIN
:   cmp #HT_MAX + 1
    bcc :+
    lda #HT_MAX
:   sta HT
    rts

; A16 value -> DIG (hundreds), DIG+2 (tens), DIG+4 (ones)
to_dec:
    ldx #0
@h: cmp #100
    bcc @t
    sbc #100
    inx
    bra @h
@t: stx DIG
    ldx #0
@t2:
    cmp #10
    bcc @o
    sbc #10
    inx
    bra @t2
@o: stx DIG+2
    sta DIG+4
    rts

; A16 digit -> BG3 map entry (font tiles 1..10 = '0'..'9')
digit:
    inc a
    ora #TXT
    rts
.a8

; ============================================================
;  NMI: flip, refill the new hidden buffer, status text, aim VMADD
; ============================================================
nmi:
    rep #$30
    pha
    phx
    phy
    sep #$20
    .a8
    lda RDNMI
    lda DISP
    eor #$01
    sta DISP
    ora #(BG2_CHR >> 12) << 4
    sta BG12NBA
    lda ALIGN                       ; centred = HOFS 248 (image at x 8..247)
    beq :+
    lda #$F8
:   sta BG2HOFS
    stz BG2HOFS
    lda DISP
    bne @hid_a
    ldx #BUF_B
    bra @fill
@hid_a:
    ldx #BUF_A
@fill:
    jsr fill_buf
    jsr nmi_text
    jsr point_hidden
    lda #$01
    sta NMI_DONE
    rep #$30
    ply
    plx
    pla
    rti
.a8                                 ; the code below runs with 8-bit A (the rep above only restored registers)

; X = buffer base: USED bytes of $FF (magenta until written), TAIL of $00
fill_buf:
    lda #$80
    sta VMAIN
    stx VMADDL
    ldx #$1809
    stx $4370
    ldx #.loword(ff_byte)
    stx $4372
    stz $4374
    ldx USED
    stx $4375
    lda #$80
    sta MDMAEN
    ldx TAIL
    beq :+
    ldx #.loword(zero_byte)
    stx $4372
    ldx TAIL
    stx $4375
    lda #$80
    sta MDMAEN
:   rts

nmi_text:
    lda #$80
    sta VMAIN
    ldx #BG3_MAP + TEXT_ROW * 32 + TEXT_COL
    stx VMADDL
    rep #$20
    .a16
    ldx #$0000
@t: lda TEXT,x
    sta VMDATAL
    inx
    inx
    cpx #TEXT_LEN * 2
    bne @t
    sep #$20
    .a8
    rts

point_hidden:
    lda #$80
    sta VMAIN
    lda DISP
    bne @a
    ldx #BUF_B
    stx VMADDL
    rts
@a:
    ldx #BUF_A
    stx VMADDL
    rts

dummy_irq:
    rti
.a8                                 ; the code below runs with 8-bit A (the rep above only restored registers)

; ============================================================
zero_byte:  .byte $00
ff_byte:    .byte $FF
byte_80:    .byte $80
byte_0F:    .byte $0F

; BG2 4bpp, tiles 1-3: row r = plane0/plane1, then planes 2/3 zero.
; colour 1 diagonal, colour 2 background, colour 3 edge marker.
bg2_tiles:
.repeat 8, r
    .byte $80 >> r, ($80 >> r) ^ $FF
.endrep
.res 16, 0
.repeat 8, r
    .byte ($80 >> r) | $01, (($80 >> r) ^ $FF) | $01
.endrep
.res 16, 0
.repeat 8, r
    .byte ($80 >> r) | $80, (($80 >> r) ^ $FF) | $80
.endrep
.res 16, 0
bg2_tiles_end:

font:   ; 0-9, H, B, W, S, L, C
    .byte $3C,$66,$6E,$76,$66,$66,$3C,$00
    .byte $18,$38,$18,$18,$18,$18,$7E,$00
    .byte $3C,$66,$06,$0C,$30,$60,$7E,$00
    .byte $3C,$66,$06,$1C,$06,$66,$3C,$00
    .byte $0C,$1C,$3C,$6C,$7E,$0C,$0C,$00
    .byte $7E,$60,$7C,$06,$06,$66,$3C,$00
    .byte $3C,$60,$7C,$66,$66,$66,$3C,$00
    .byte $7E,$06,$0C,$18,$30,$30,$30,$00
    .byte $3C,$66,$66,$3C,$66,$66,$3C,$00
    .byte $3C,$66,$66,$3E,$06,$0C,$38,$00
    .byte $66,$66,$66,$7E,$66,$66,$66,$00
    .byte $7C,$66,$66,$7C,$66,$66,$7C,$00
    .byte $63,$63,$63,$6B,$7F,$77,$63,$00
    .byte $3E,$60,$60,$3C,$06,$06,$7C,$00
    .byte $60,$60,$60,$60,$60,$60,$7E,$00
    .byte $3C,$66,$60,$60,$60,$66,$3C,$00
font_end:

.if OBJ = 2
box_tile:                           ; 2bpp planes 0/1 per row (planes 2/3 stay zero)
    .byte $FF, $00
.repeat 6
    .byte $81, $7E
.endrep
    .byte $FF, $00
gridx:  .byte 8, 48, 88, 128, 168, 208
.endif

palette:                            ; BGR555
    .word $0000                     ; 0  black
    .word $001F, $015F, $02BF, $03FF, $03EF, $03E0, $1FE0
    .word $3FE0, $7FE0, $7EE0, $7C00, $2108, $4210, $7FFF
    .word $7C1F                     ; 15 MAGENTA = byte never written
    .word $0000                     ; 16 (BG2 palette 1 / BG3 palette 4)
    .word $5294                     ; 17 stripes / text: light grey
    .word $1084                     ; 18 stripe background: dark grey
    .word $7FFF                     ; 19 edge markers: white
palette_end:

stream:
.repeat STREAM_MAX, i
    SB i
.endrep

; ============================================================
.segment "HEADER"
    .byte "IRQ SIPHON TEST      "
    .byte $20                       ; LoROM, SlowROM
    .byte $00                       ; ROM only
    .byte $05                       ; 32 KB
    .byte $00                       ; no SRAM
    .byte $01                       ; NTSC
    .byte $00                       ; developer
    .byte $00                       ; version
    .word $FFFF                     ; complement (patched)
    .word $0000                     ; checksum   (patched)

.segment "VECTORS"
    .word dummy_irq, dummy_irq, dummy_irq, nmi, dummy_irq, dummy_irq
    .word 0, 0
    .word dummy_irq, dummy_irq, dummy_irq, dummy_irq, reset, dummy_irq
