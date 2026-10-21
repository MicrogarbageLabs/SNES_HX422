; ============================================================
;  hdma_siphon.s -- does an HDMA-only H-blank VRAM siphon hold up on every
;  line, on real hardware?
;
;  Each siphon line, HDMA alone (no IRQ, no CPU) does:
;
;      ch0            mode 0 -> $2100   $80          force blank on
;      [ch1]          mode 1 -> $2116   VMADD        (VMADD_CH=1 only)
;      next DATA_CH   mode 5 -> $2118   L,H,L,H      4 VRAM bytes each
;      ch7            mode 0 -> $2100   $0F          force blank off
;
;  This is the hvdma.sfc layout (third-party, Documents/Source), but in
;  repeat mode so it runs on EVERY line of a band instead of one line.
;
;  What's on screen:
;
;    lines 1-40    VERIFY band: the buffer the siphon filled LAST frame.
;                  Correct = rows of solid colour tiles, colours cycling
;                  red..white. Any VRAM byte the siphon missed stays $FF
;                  and shows MAGENTA; a shifted/doubled byte changes a
;                  tile's colour part-way down.
;    SIP_FIRST..   SIPHON band: a static diagonal-stripe BG drawn over the
;    +SIP_LINES    lines that siphon. Black left-edge notches, torn stripes,
;                  or noise at the start of a line = the blank overran the
;                  H-blank into the next line.
;    two sprite    x=8 and x=200, down the siphon band (OBJ=1). Gaps or
;    columns       garbage = forced blank killed the next line's OBJ fetch.
;
;  The two buffers (A = VRAM word $0000, B = $1000) flip each vblank via
;  BG12NBA; the NMI refills the new hidden one with $FF and points VMADD at
;  it, so the verify band always shows exactly one frame's siphon output.
;
;  Line 0 (pre-render, not displayed) is a siphon line too: every HDMA entry
;  transfers on its first line, so the first entry's write lands there.
;  Runs longer than 127 lines need a second entry; the line where it loads
;  (SIP_FIRST+126) costs an extra 8 cycles/channel and is the likely
;  failure line -- build SIP_LINES=127 to compare.
;
;  Build-time knobs (ca65 -D): DATA_CH, VMADD_CH, SIP_FIRST, SIP_LINES, OBJ.
;
;  Public domain (CC0). No warranty.
; ============================================================

.p816
.smart +

.ifndef DATA_CH
    DATA_CH = 5
.endif
.ifndef VMADD_CH
    VMADD_CH = 0
.endif
.ifndef SIP_FIRST
    SIP_FIRST = 48
.endif
.ifndef SIP_LINES
    SIP_LINES = 150
.endif
.ifndef OBJ
    OBJ = 0
.endif

LINE_B       = DATA_CH * 4                  ; VRAM data bytes per siphon line
STREAM_LINES = SIP_LINES + 1                ; +1 = line 0
STREAM_BYTES = STREAM_LINES * LINE_B
CLEAR_BYTES  = (STREAM_BYTES + 31) & $FFE0  ; whole tiles
NRUNS        = (SIP_LINES + 126) / 127     ; repeat entries max out at 127 lines
NCH          = 2 + VMADD_CH + DATA_CH
HBYTES       = 2 + 2 * VMADD_CH + 4 * DATA_CH

.assert DATA_CH >= 1 && DATA_CH <= 6, error, "DATA_CH must be 1..6"
.assert NCH <= 8, error, "blank + VMADD + data + unblank channels exceed 8"
.assert SIP_FIRST >= 1 && SIP_FIRST <= 127, error, "SIP_FIRST must be 1..127"
.assert SIP_FIRST + SIP_LINES <= 224, error, "siphon band runs past line 224"
.assert CLEAR_BYTES <= 5120, error, "stream exceeds the 160-tile verify band"

; HDMA starts ~master cycle 1104 of 1364; 18 + 8/channel + 8/byte.
.out .sprintf("hdma_siphon: %d data ch, VMADD=%d, %d B/line VRAM, %d HDMA bytes, %d ch", DATA_CH, VMADD_CH, LINE_B, HBYTES, NCH)
.out .sprintf("hdma_siphon: est. %d master cycles/line -> ends at %d of 1364 (%d spare)", 18 + 8*NCH + 8*HBYTES, 1104 + 18 + 8*NCH + 8*HBYTES, 1364 - 1104 - 18 - 8*NCH - 8*HBYTES)
.out .sprintf("hdma_siphon: lines %d..%d + line 0, %d bytes/frame", SIP_FIRST, SIP_FIRST + SIP_LINES - 1, STREAM_BYTES)

; ---- registers ----
INIDISP  = $2100
OBSEL    = $2101
OAMADDL  = $2102
OAMADDH  = $2103
OAMDATA  = $2104
BGMODE   = $2105
MOSAIC   = $2106
BG1SC    = $2107
BG2SC    = $2108
BG3SC    = $2109
BG4SC    = $210A
BG12NBA  = $210B
BG34NBA  = $210C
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
MDMAEN   = $420B
HDMAEN   = $420C
MEMSEL   = $420D
RDNMI    = $4210
HVBJOY   = $4212

; ---- VRAM map (words) ----
BUF_A    = $0000        ; BG1 CHR, buffer A (tile 255 kept zero = transparent)
BUF_B    = $1000        ; BG1 CHR, buffer B
BG2_CHR  = $2000
BG1_MAP  = $3000
BG2_MAP  = $3400
OBJ_CHR  = $4000

; ---- direct page ----
DISP     = $00          ; 0 = A displayed (B hidden), 1 = B displayed

; ---- channel assignment ----
CH_BLANK   = 0
CH_VMADD   = 1                      ; only when VMADD_CH
CH_DATA0   = 1 + VMADD_CH
CH_UNBLANK = 7
HDMA_MASK  = $81 | (VMADD_CH * $02) | ((($FF >> (8 - DATA_CH)) << CH_DATA0) & $7E)

; ---- the stream pattern ----
; Byte i of the stream is byte (i mod 32) of 4bpp tile (i / 32), a solid tile
; of colour 1 + tile mod 14. Bytes 0-15 hold planes 0/1 interleaved per row,
; 16-31 planes 2/3, so the plane is 2*(b/16) + (b&1).
.macro SB idx
    .byte (((1 + (((idx) / 32) .mod 14)) >> (((((idx) .mod 32) / 16) * 2) + ((idx) & 1))) & 1) * $FF
.endmacro

; Repeat header = $80 | lines, 1..127. The counter decrements as a whole byte,
; so $80 is NOT "repeat 128": it drops to $7F and transfers only the first line.
.macro RUN_LEN r
    .if SIP_LINES - (r) * 127 >= 127
        .byte $FF
    .else
        .byte $80 | (SIP_LINES - (r) * 127)
    .endif
.endmacro

.macro DATA_LINE ln, k
    .repeat 4, j
        SB (ln) * LINE_B + (k) * 4 + j
    .endrep
.endmacro

; data channel k: line 0 (non-repeat entry spanning the gap), then the band
.macro DATA_TABLE k
    .byte SIP_FIRST
    DATA_LINE 0, k
    .repeat NRUNS, r
        RUN_LEN r
        .repeat 127, l
            .if r * 127 + l < SIP_LINES
                DATA_LINE 1 + r * 127 + l, k
            .endif
        .endrep
    .endrep
    .byte 0
.endmacro

.macro CONST_TABLE val
    .byte SIP_FIRST, val
    .repeat NRUNS, r
        RUN_LEN r
        .repeat 127, l
            .if r * 127 + l < SIP_LINES
                .byte val
            .endif
        .endrep
    .endrep
    .byte 0
.endmacro

.macro VMADD_TABLE base
    .byte SIP_FIRST
    .word base
    .repeat NRUNS, r
        RUN_LEN r
        .repeat 127, l
            .if r * 127 + l < SIP_LINES
                .word base + ((1 + r * 127 + l) * LINE_B) / 2
            .endif
        .endrep
    .endrep
    .byte 0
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

    ; PPU registers $2101-$2133 to known values (no power-on trust)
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
    lda #$FF                        ; BG1/BG2 VOFS = -1 so BG line 0 is screen line 1
    sta $210E
    lda #$03
    sta $210E
    lda #$FF
    sta $2110
    lda #$03
    sta $2110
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
    sta COLDATA                     ; fixed colour = black
    stz SETINI

    ; ---- VRAM: all zero ----
    lda #$80
    sta VMAIN
    ldx #$0000
    stx VMADDL
    ldx #$1809                      ; fixed source, mode 1 -> $2118
    stx $4300
    ldx #.loword(zero_byte)
    stx $4302
    stz $4304
    ldx #$0000                      ; 0 = 65536
    stx $4305
    lda #$01
    sta MDMAEN

    ; ---- both buffers: stream area = $FF (magenta) ----
    ldx #BUF_A
    jsr fill_ff
    ldx #BUF_B
    jsr fill_ff

    ; ---- BG2: diagonal tile 1 ----
    ldx #BG2_CHR + 16
    stx VMADDL
    ldx #$0000
@diag:
    lda diag_tile,x
    sta VMDATAL
    lda diag_tile+1,x
    sta VMDATAL+1
    inx
    inx
    cpx #16
    bne @diag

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

    ; ---- BG1 map: verify band tiles 0..159 (palette 0), rest tile 255 ----
    rep #$20
    .a16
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

    ; ---- BG2 map: all tile 1, palette 1 ----
    ldx #BG2_MAP
    stx VMADDL
    ldx #1024
    lda #$0401
@map2:
    sta VMDATAL
    dex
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
    stz CGDATA                      ; OBJ colour 0 (unused)
    stz CGDATA
    lda #<$03FF                     ; OBJ colour 1 = yellow
    sta CGDATA
    lda #>$03FF
    sta CGDATA

    ; ---- OAM: everything off-screen, then the two columns ----
    stz OAMADDL
    stz OAMADDH
    ldx #128
@oam_off:
    stz OAMDATA                     ; x
    lda #$F0
    sta OAMDATA                     ; y
    stz OAMDATA                     ; tile
    stz OAMDATA                     ; attr
    dex
    bne @oam_off
    ldx #32
@oam_hi:
    stz OAMDATA
    dex
    bne @oam_hi
.if OBJ
    stz OAMADDL
    stz OAMADDH
    ldy #$0000
@col:
    tya                             ; y = SIP_FIRST + 8*n (sprites draw on Y..Y+7)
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
    lda #$01
    sta BGMODE
    lda #(BG1_MAP >> 10) << 2
    sta BG1SC
    lda #(BG2_MAP >> 10) << 2
    sta BG2SC
    lda #((BG2_CHR >> 12) << 4) | (BUF_A >> 12)
    sta BG12NBA
    lda #OBJ_CHR >> 13
    sta OBSEL
    lda #$03 | (OBJ * $10)
    sta TM

    ; ---- HDMA channels ----
    stz $4300 + CH_BLANK * 16       ; mode 0 -> $2100
    stz $4301 + CH_BLANK * 16
    ldx #.loword(tbl_blank)
    stx $4302 + CH_BLANK * 16
    stz $4304 + CH_BLANK * 16
.if VMADD_CH
    lda #$01                        ; mode 1 -> $2116/7
    sta $4300 + CH_VMADD * 16
    lda #$16
    sta $4301 + CH_VMADD * 16
    stz $4304 + CH_VMADD * 16
.endif
.repeat DATA_CH, k
    lda #$05                        ; mode 5 -> $2118,$2119,$2118,$2119
    sta $4300 + (CH_DATA0 + k) * 16
    lda #$18
    sta $4301 + (CH_DATA0 + k) * 16
    ldx #.loword(.ident(.sprintf("tbl_data%d", k)))
    stx $4302 + (CH_DATA0 + k) * 16
    stz $4304 + (CH_DATA0 + k) * 16
.endrep
    jsr arm_unblank

    ; first frame: A displayed, siphon fills B
    stz DISP
    jsr point_hidden

    ; start on a vblank edge so line 0's HDMA init sees all of the above
@vb_out:
    lda HVBJOY
    bmi @vb_out
@vb_in:
    lda HVBJOY
    bpl @vb_in
    lda #$0F
    sta INIDISP
    lda #HDMA_MASK
    sta HDMAEN
    lda RDNMI
    lda #$80
    sta NMITIMEN
@idle:
    wai
    bra @idle

; ============================================================
;  NMI: flip to the buffer the siphon just filled, refill the other with $FF,
;  aim VMADD at it. Channel 7 lends itself to the fill (its siphon run ended
;  at line SIP_FIRST+SIP_LINES-1), then gets its HDMA setup back before
;  line 0 reloads it.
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
    ora #(BG2_CHR >> 12) << 4       ; BUF_A/BUF_B are CHR base 0/1
    sta BG12NBA
    lda DISP
    bne @hid_a
    ldx #BUF_B
    bra @fill
@hid_a:
    ldx #BUF_A
@fill:
    jsr fill_ff
    jsr arm_unblank
    jsr point_hidden
    rep #$30
    ply
    plx
    pla
    rti
.a8                                 ; the code below runs with 8-bit A (the rep above only restored registers)

; X = VRAM word base; fills CLEAR_BYTES with $FF through channel 7
fill_ff:
    lda #$80
    sta VMAIN
    stx VMADDL
    ldx #$1809
    stx $4370
    ldx #.loword(ff_byte)
    stx $4372
    stz $4374
    ldx #CLEAR_BYTES
    stx $4375
    lda #$80
    sta MDMAEN
    rts

arm_unblank:
    stz $4300 + CH_UNBLANK * 16     ; mode 0 -> $2100
    stz $4301 + CH_UNBLANK * 16
    ldx #.loword(tbl_unblank)
    stx $4302 + CH_UNBLANK * 16
    stz $4304 + CH_UNBLANK * 16
    rts

; VMADD (and the VMADD channel's table) -> the hidden buffer, per DISP
point_hidden:
    lda #$80
    sta VMAIN
    lda DISP
    bne @a
    ldx #BUF_B
    stx VMADDL
.if VMADD_CH
    ldx #.loword(tbl_vmadd_b)
    stx $4302 + CH_VMADD * 16
.endif
    rts
@a:
    ldx #BUF_A
    stx VMADDL
.if VMADD_CH
    ldx #.loword(tbl_vmadd_a)
    stx $4302 + CH_VMADD * 16
.endif
    rts

dummy_irq:
    rti
.a8                                 ; the code below runs with 8-bit A (the rep above only restored registers)

; ============================================================
zero_byte:  .byte $00
ff_byte:    .byte $FF

; 4bpp: row r = plane0/plane1 word, then 8 zero words (planes 2/3)
; colour 1 on the diagonal, colour 2 elsewhere
diag_tile:
.repeat 8, r
    .byte $80 >> r, ($80 >> r) ^ $FF
.endrep

palette:                            ; BGR555
    .word $0000                     ; 0  black
    .word $001F, $015F, $02BF, $03FF, $03EF, $03E0, $1FE0
    .word $3FE0, $7FE0, $7EE0, $7C00, $2108, $4210, $7FFF
    .word $7C1F                     ; 15 MAGENTA = byte never written
    .word $0000                     ; 16 (BG2 palette 1)
    .word $5294                     ; 17 diagonal: light grey
    .word $1084                     ; 18 background: dark grey
palette_end:

tbl_blank:      CONST_TABLE $80
tbl_unblank:    CONST_TABLE $0F
.if VMADD_CH
tbl_vmadd_a:    VMADD_TABLE BUF_A
tbl_vmadd_b:    VMADD_TABLE BUF_B
.endif
.repeat DATA_CH, k
.ident(.sprintf("tbl_data%d", k)):
    DATA_TABLE k
.endrep

; ============================================================
.segment "HEADER"
    .byte "HDMA SIPHON TEST     "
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
    ; native: $FFE4 COP, BRK, ABORT, NMI, (unused), IRQ
    .word dummy_irq, dummy_irq, dummy_irq, nmi, dummy_irq, dummy_irq
    .word 0, 0
    ; emulation: $FFF4 COP, (unused), ABORT, NMI, RESET, IRQ/BRK
    .word dummy_irq, dummy_irq, dummy_irq, dummy_irq, reset, dummy_irq
