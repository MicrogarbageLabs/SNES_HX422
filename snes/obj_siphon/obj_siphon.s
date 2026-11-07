; ============================================================
;  obj_siphon.s -- do sprites survive the heavy H-blank siphon?
;
;  The 3D core's display: the HDMA siphon (hs_d6's: 24 VRAM bytes a line,
;  force blank -> 6 x 4 bytes -> unblank, all HDMA, no CPU) on every shown
;  line, 16-207 (192 lines), with the 16-line letterboxes above and below
;  force-blanked. Over it, sprites everywhere, rewritten every vblank:
;
;    FIELD (start)  64 16x16 sprites in an 8 x 8 grid drifting right and
;                   down a pixel a frame (every line, every x, every 32
;                   frames), 8 a line (16 of the 34 slivers), all 8 OBJ
;                   palettes; and 4 32x32 sprites sliding across.
;    LIMIT (A)      17 16x16 sprites in one row = 34 slivers on its lines,
;                   the PPU's exact maximum, sweeping up and down the band.
;
;  Each box: a one-pixel frame (colour 1), both diagonals (colour 3), fill
;  (colour 2). A line missing, doubled or late shows in the frame; a shifted
;  tile fetch bends the diagonals; a sprite gone for a frame flickers.
;
;  The light layer: BG3 (2bpp) is grey columns on the subscreen (none, 1, 2,
;  3 levels, 64 px each, from line ~57 down) added by colour math to BG2 and
;  OBJ, as the 3D core adds its light layer. OBJ palettes 4-7 take colour
;  math, 0-3 don't: palette 4-7 boxes brighten column by column, split
;  exactly at the column's edge; their 0-3 twins (the same fill hues) stay
;  flat.
;
;  STATUS: the background behind the stripes (BG2 colour 18). Dark grey =
;  clean. Latched (B clears):
;    red    the PPU's range-over flag ($213E bit 6: >32 sprites on a line)
;    blue   the PPU's time-over flag (bit 7: >34 slivers on a line)
;    green  OAM read back in vblank differs from what the last vblank wrote
;  Neither layout ever goes over the limits, so red or blue means the
;  siphon disturbed the PPU's count; green means OAM itself got corrupted.
;
;  Top of the band (lines ~17-56): hs_d6's verify band, the siphon's output
;  from last frame (solid tiles cycling red..white; magenta = a byte that
;  never landed; the last tile is always part magenta: the stream ends
;  mid-tile).
;
;  Pad: A toggles FIELD / LIMIT, B clears the status latch.
;
;  Build-time knobs (ca65 -D): DATA_CH (6 = 24 B/line), SIP_FIRST, SIP_LINES,
;  START_MODE (1: start in LIMIT), BANDS (>0: BANDS siphon lines, then BANDS
;  lines with no blank and no data, alternating: the line-skip the 3D core
;  needs for sprites), INI2 (1: blank/unblank through mode 1 to $21FF,$2100
;  with the byte doubled, undisbeliever's fix for 3-chip consoles' object
;  tile corruption from HDMA INIDISP writes).
;
;  Public domain (CC0). No warranty.
; ============================================================

.p816
.smart +

.ifndef DATA_CH
    DATA_CH = 6
.endif
.ifndef SIP_FIRST
    SIP_FIRST = 16
.endif
.ifndef SIP_LINES
    SIP_LINES = 192
.endif
.ifndef START_MODE
    START_MODE = 0                          ; 1: start in LIMIT (obj_siphon_limit.sfc)
.endif
.ifndef BANDS
    BANDS = 0                               ; >0: alternate BANDS siphon lines / BANDS skipped lines
.endif
.ifndef INI2
    INI2 = 0                                ; 1: blank/unblank by mode 1 to $21FF,$2100 (the 3-chip fix)
.endif
.ifndef OBJ_HI
    OBJ_HI = 0                              ; 1: the grid / LIMIT row in OAM 64-127, the large ones in 0-3
.endif
.ifndef NOBLANK
    NOBLANK = 0                             ; 1: the band's blank channel writes $0F (no force blank), same timing
.endif
SIP_BLANK = $80 - NOBLANK * ($80 - $0F)
.assert NOBLANK = 0 || BANDS = 0, error, "NOBLANK is for the full-band build"
GRID_BASE = OBJ_HI * 64
BIG_BASE  = 64 - OBJ_HI * 64

LINE_B       = DATA_CH * 4                  ; VRAM data bytes per siphon line
.if BANDS > 0
    NBANDS = SIP_LINES / BANDS
    .assert NBANDS * BANDS = SIP_LINES && (NBANDS .mod 2) = 0, error, "SIP_LINES must be an even number of BANDS"
    .assert BANDS <= 127, error, "BANDS must be 1..127"
    ; line 0, the siphon bands, and one dropped transfer at the top of each skipped band
    STREAM_LINES = 1 + (NBANDS / 2) * (BANDS + 1)
.else
    STREAM_LINES = SIP_LINES + 1            ; +1 = line 0
.endif
STREAM_BYTES = STREAM_LINES * LINE_B
CLEAR_BYTES  = (STREAM_BYTES + 31) & $FFE0  ; whole tiles
NRUNS        = (SIP_LINES + 126) / 127     ; repeat entries max out at 127 lines
NCH          = 2 + DATA_CH
HBYTES       = 2 + 4 * DATA_CH

.assert DATA_CH >= 1 && DATA_CH <= 6, error, "DATA_CH must be 1..6"
.assert SIP_FIRST >= 1 && SIP_FIRST <= 127, error, "SIP_FIRST must be 1..127"
SHOW_END = 208                              ; the bottom letterbox starts here (the display's band is 16-207)
GAP      = SHOW_END - (SIP_FIRST + SIP_LINES) ; shown lines below the siphon band (no siphon: a control)
.assert GAP >= 0 && GAP <= 127, error, "the siphon band must end at or above line 208, within 127 lines of it"
.assert CLEAR_BYTES <= 5120, error, "stream exceeds the 160-tile verify band"

.out .sprintf("obj_siphon: %d B/line VRAM, %d HDMA bytes, %d ch; lines %d..%d + line 0, %d bytes/frame", LINE_B, HBYTES, NCH, SIP_FIRST, SIP_FIRST + SIP_LINES - 1, STREAM_BYTES)

; ---- registers ----
INIDISP  = $2100
OBSEL    = $2101
OAMADDL  = $2102
OAMADDH  = $2103
BGMODE   = $2105
BG1SC    = $2107
BG2SC    = $2108
BG3SC    = $2109
BG12NBA  = $210B
BG34NBA  = $210C
VMAIN    = $2115
VMADDL   = $2116
VMDATAL  = $2118
M7SEL    = $211A
CGADD    = $2121
CGDATA   = $2122
TM       = $212C
TS       = $212D
CGWSEL   = $2130
CGADSUB  = $2131
COLDATA  = $2132
SETINI   = $2133
OAMDATAREAD = $2138
STAT77   = $213E
NMITIMEN = $4200
WRIO     = $4201
MDMAEN   = $420B
HDMAEN   = $420C
MEMSEL   = $420D
RDNMI    = $4210
HVBJOY   = $4212
JOY1     = $4218

; ---- VRAM map (words) ----
BUF_A    = $0000        ; BG1 CHR, buffer A (tile 255 kept zero = transparent)
BUF_B    = $1000        ; BG1 CHR, buffer B
BG2_CHR  = $2000
BG1_MAP  = $3000
BG2_MAP  = $3400
OBJ_CHR  = $4000        ; OBSEL name base 2
BG3_CHR  = $5000        ; BG34NBA 5
BG3_MAP  = $5800

; ---- WRAM ----
SHADOW   = $0200        ; the OAM image the next vblank writes (544 B)
PREV     = $0500        ; what the last vblank wrote
READBUF  = $0800        ; OAM as read back this vblank

; ---- direct page (words where loaded with 16-bit index registers: high byte stays 0) ----
DISP     = $00          ; 0 = A displayed (B hidden), 1 = B displayed
FX       = $01          ; the field's x drift (0-255)
FY       = $02          ; the field's y drift (0-191)
MODE     = $03          ; 0 FIELD, 1 LIMIT
FLAGS    = $04          ; latched: bit 7 time over, bit 6 range over, bit 0 OAM mismatch
NMICNT   = $05
LASTCNT  = $06
ROWY     = $07          ; LIMIT's row
ROWDIR   = $08
TMP      = $0A          ; word
PAD      = $0C          ; word
PADPREV  = $0E          ; word
I        = $10          ; word (high byte 0)
COL      = $12
ROW      = $14          ; word (high byte 0)
WARM     = $16          ; frames since start or a mode change (compare once >= 3)
NTMP     = $18          ; word: the NMI's own scratch (the main loop's TMP may be live)

; ---- channel assignment ----
CH_BLANK   = 0
CH_DATA0   = 1
CH_UNBLANK = 7
HDMA_MASK  = $81 | ((($FF >> (8 - DATA_CH)) << CH_DATA0) & $7E)

; ---- the stream pattern (hdma_siphon.s's) ----
.macro SB idx
    .byte (((1 + (((idx) / 32) .mod 14)) >> (((((idx) .mod 32) / 16) * 2) + ((idx) & 1))) & 1) * $FF
.endmacro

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

.macro CONST_RUNS val
    .repeat NRUNS, r
        RUN_LEN r
        .repeat 127, l
            .if r * 127 + l < SIP_LINES
                .byte val
            .endif
        .endrep
    .endrep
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
    ldx #$210E                      ; BG1/BG2/BG3 VOFS = -1 so BG line 0 is screen line 1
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
    sta COLDATA                     ; fixed colour = black
    stz SETINI

    ; ---- WRAM direct page vars: zero ----
    ldx #$0000
@dp:
    stz $00,x
    inx
    cpx #$0020
    bne @dp
    lda #60
    sta ROWY
    lda #START_MODE
    sta MODE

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

    ; ---- OBJ tiles (64, the name table's first 4 rows) ----
    ldx #OBJ_CHR
    stx VMADDL
    ldx #$1801                      ; mode 1 -> $2118/9, incrementing source
    stx $4300
    ldx #.loword(obj_chr)
    stx $4302
    stz $4304
    ldx #obj_chr_end - obj_chr
    stx $4305
    lda #$01
    sta MDMAEN

    ; ---- BG3 (2bpp) tiles 1-3: solid colours 1-3 ----
    ldx #BG3_CHR + 8
    stx VMADDL
    ldx #.loword(bg3_chr)
    stx $4302
    ldx #bg3_chr_end - bg3_chr
    stx $4305
    lda #$01
    sta MDMAEN

    ; ---- BG1 map: verify band tiles 0..159 on map rows 2-6, the rest tile 255 ----
    rep #$20
    .a16
    ldx #BG1_MAP
    stx VMADDL
    ldx #$0000
@map1:
    txa
    sec
    sbc #64
    bcc @blank1
    cmp #160
    bcc @put1
@blank1:
    lda #255
@put1:
    sta VMDATAL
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

    ; ---- BG3 map: rows 0-6 none; below, columns of light 0-3 (64 px each), palette 5 ----
    ldx #BG3_MAP
    stx VMADDL
    ldx #$0000
@map3:
    txa
    cmp #7 * 32
    bcc @none3
    and #$001F
    lsr
    lsr
    lsr
    ora #$1400
    bra @put3
@none3:
    lda #$0000
@put3:
    sta VMDATAL
    inx
    cpx #1024
    bne @map3
    sep #$20
    .a8

    ; ---- CGRAM: BG colours 0-23, then the 8 OBJ palettes ----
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
    ldx #$0000
@opal:
    lda obj_palette,x
    sta CGDATA
    inx
    cpx #obj_palette_end - obj_palette
    bne @opal

    ; ---- OAM: the first image, written now and kept as PREV ----
    jsr clear_shadow
    jsr build_field
    jsr copy_prev
    stz OAMADDL
    stz OAMADDH
    stz $4300                       ; mode 0 -> $2104
    lda #$04
    sta $4301
    ldx #SHADOW
    stx $4302
    stz $4304
    ldx #544
    stx $4305
    lda #$01
    sta MDMAEN

    ; ---- PPU setup ----
    lda #$01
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
    lda #$60 | (OBJ_CHR >> 13)      ; 16x16 small, 32x32 large
    sta OBSEL
    lda #$13                        ; main: BG1, BG2, OBJ
    sta TM
    lda #$04                        ; sub: BG3 (the light)
    sta TS
    lda #$02                        ; add the subscreen
    sta CGWSEL
    lda #$12                        ; to BG2 and OBJ (palettes 4-7)
    sta CGADSUB

    ; ---- HDMA channels ----
.if INI2
    lda #$01                        ; mode 1 -> $21FF, $2100 (the same byte twice)
    sta $4300 + CH_BLANK * 16
    lda #$FF
    sta $4301 + CH_BLANK * 16
.else
    stz $4300 + CH_BLANK * 16       ; mode 0 -> $2100
    stz $4301 + CH_BLANK * 16
.endif
    ldx #.loword(tbl_blank)
    stx $4302 + CH_BLANK * 16
    stz $4304 + CH_BLANK * 16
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

    ; start on a vblank edge so line 0's HDMA init sees all of the above;
    ; the screen stays force-blanked until the band's first unblank
@vb_out:
    lda HVBJOY
    bmi @vb_out
@vb_in:
    lda HVBJOY
    bpl @vb_in
    lda #$80
    sta INIDISP
    lda #HDMA_MASK
    sta HDMAEN
    lda RDNMI
    lda #$81                        ; NMI + auto joypad
    sta NMITIMEN

; ============================================================
;  The main loop, once a frame after the NMI (in the active display, the CPU
;  sharing the bus with the siphon's HDMA): the pad, the OAM check, the next
;  frame's sprites.
; ============================================================
main:
    sep #$20
    rep #$10
    .a8
    .i16
@wait:
    lda NMICNT
    cmp LASTCNT
    beq @wait
    sta LASTCNT

@joy:
    lda HVBJOY
    and #$01
    bne @joy
    rep #$20
    .a16
    lda JOY1
    sta PAD
    lda PADPREV
    eor #$FFFF
    and PAD
    sta TMP                         ; newly pressed
    lda PAD
    sta PADPREV
    sep #$20
    .a8
    lda TMP
    and #$80                        ; A
    beq @noa
    lda MODE
    eor #$01
    sta MODE
    stz WARM
@noa:
    lda TMP+1
    and #$80                        ; B
    beq @nob
    stz FLAGS
@nob:

    ; OAM as read back this vblank against what the vblank before wrote
    lda WARM
    cmp #3
    bcc @nocmp
    rep #$20
    .a16
    ldx #$0000
@cmp:
    lda READBUF,x
    cmp PREV,x
    bne @bad
    inx
    inx
    cpx #544
    bne @cmp
    sep #$20
    .a8
    bra @nocmp
@bad:
    sep #$20
    .a8
    lda FLAGS
    ora #$01
    sta FLAGS
@nocmp:
    lda WARM
    cmp #$FF
    beq :+
    inc WARM
:
    jsr copy_prev                   ; PREV = what this vblank wrote

    ; the next frame's sprites
    jsr clear_shadow
    lda MODE
    bne @limit
    jsr build_field
    bra @step
@limit:
    jsr build_limit
@step:
    inc FX
    lda FY
    inc
    cmp #192
    bcc :+
    lda #0
:   sta FY
    jmp @wait

; ---- SHADOW: every sprite off (small, y 240: below the screen) ----
clear_shadow:
    .a8
    .i16
    ldx #$0000
@c:
    stz SHADOW,x
    lda #$F0
    sta SHADOW+1,x
    stz SHADOW+2,x
    stz SHADOW+3,x
    inx
    inx
    inx
    inx
    cpx #512
    bne @c
@h:
    stz SHADOW,x
    inx
    cpx #544
    bne @h
    rts

; ---- PREV = SHADOW ----
copy_prev:
    .a8
    .i16
    rep #$20
    .a16
    ldx #$0000
@cp:
    lda SHADOW,x
    sta PREV,x
    inx
    inx
    cpx #544
    bne @cp
    sep #$20
    .a8
    rts

; ---- FIELD: the 8 x 8 grid and the 4 large ones ----
build_field:
    .a8
    .i16
    stz I
    stz I+1
    stz ROW+1
@f:
    lda I
    and #$07
    sta COL
    lda I
    lsr
    lsr
    lsr
    sta ROW
    rep #$20
    .a16
    lda I
.if OBJ_HI
    clc
    adc #GRID_BASE
.endif
    asl
    asl
    tax                             ; X = OAM offset
    sep #$20
    .a8
    lda COL                         ; x = col * 32 + FX
    asl
    asl
    asl
    asl
    asl
    clc
    adc FX
    sta SHADOW,x
    ldy ROW                         ; y = 16 + (row * 24 + FY) mod 192
    lda rowtab,y
    clc
    adc FY
    bcs @wrap
    cmp #192
    bcc @ok
@wrap:
    sec
    sbc #192
@ok:
    clc
    adc #SIP_FIRST
    sta SHADOW+1,x
    stz SHADOW+2,x                  ; tile 0: the 16x16 box
    lda COL                         ; palette (row + col) & 7, priority 3
    clc
    adc ROW
    and #$07
    asl
    ora #$30
    sta SHADOW+3,x
    inc I
    lda I
    cmp #64
    bne @f

    stz I                           ; the large ones: sprites 64-67 (OBJ_HI: 0-3)
@L:
    rep #$20
    .a16
    lda I
    clc
    adc #BIG_BASE
    asl
    asl
    tax
    sep #$20
    .a8
    lda I                           ; x = FX * 2 + i * 64
    asl
    asl
    asl
    asl
    asl
    asl
    sta TMP
    lda FX
    asl
    clc
    adc TMP
    sta SHADOW,x
    ldy I
    lda bigy,y
    sta SHADOW+1,x
    lda #2                          ; tile 2: the 32x32 box
    sta SHADOW+2,x
    lda I                           ; palettes 4-7
    clc
    adc #4
    asl
    ora #$30
    sta SHADOW+3,x
    inc I
    lda I
    cmp #4
    bne @L
    lda #$AA                        ; the 4 large ones: size bits set
    sta SHADOW + 512 + BIG_BASE / 4
    rts

; ---- LIMIT: 17 in a row (34 slivers), sweeping the band ----
build_limit:
    .a8
    .i16
    lda ROWDIR
    bne @up
    inc ROWY
    lda ROWY
    cmp #SHOW_END - 32
    bcc @moved
    lda #1
    sta ROWDIR
    bra @moved
@up:
    dec ROWY
    lda ROWY
    cmp #60
    bcs @moved
    stz ROWDIR
@moved:
    stz I
    stz I+1
@r:
    rep #$20
    .a16
    lda I
.if OBJ_HI
    clc
    adc #GRID_BASE
.endif
    asl
    asl
    tax
    sep #$20
    .a8
    ldy I
    lda limx,y
    sta SHADOW,x
    lda ROWY
    sta SHADOW+1,x
    stz SHADOW+2,x
    lda I
    and #$07
    asl
    ora #$30
    sta SHADOW+3,x
    inc I
    lda I
    cmp #17
    bne @r
    rts

; ============================================================
;  NMI: the PPU's flags, the flip, OAM read back then written, the hidden
;  buffer refilled with $FF, the status colour. Channel 7 lends itself to
;  the DMAs, then gets its HDMA setup back before line 0 reloads it.
; ============================================================
nmi:
    rep #$30
    pha
    phx
    phy
    sep #$20
    .a8
    lda RDNMI
    lda STAT77                      ; the frame just shown: bit 7 time over, bit 6 range over
    and #$C0
    ora FLAGS
    sta FLAGS
    lda DISP
    eor #$01
    sta DISP
    ora #(BG2_CHR >> 12) << 4       ; BUF_A/BUF_B are CHR base 0/1
    sta BG12NBA

    ; OAM -> READBUF
    stz OAMADDL
    stz OAMADDH
    lda #$80                        ; B -> A, mode 0
    sta $4370
    lda #<OAMDATAREAD
    sta $4371
    ldx #READBUF
    stx $4372
    stz $4374
    ldx #544
    stx $4375
    lda #$80
    sta MDMAEN
    ; SHADOW -> OAM
    stz OAMADDL
    stz OAMADDH
    stz $4370                       ; A -> B, mode 0
    lda #$04
    sta $4371
    ldx #SHADOW
    stx $4372
    stz $4374
    ldx #544
    stx $4375
    lda #$80
    sta MDMAEN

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

    ; the status colour: BG2 colour 18 from the latch
    lda FLAGS
    and #$01
    sta NTMP
    lda FLAGS
    and #$40
    beq :+
    lda NTMP
    ora #$02
    sta NTMP
:   lda FLAGS
    bpl :+
    lda NTMP
    ora #$04
    sta NTMP
:   lda #18
    sta CGADD
    rep #$20
    .a16
    lda NTMP
    and #$0007
    asl
    tax
    lda status_col,x
    sep #$20
    .a8
    sta CGDATA
    xba
    sta CGDATA

    inc NMICNT
    rep #$30
    ply
    plx
    pla
    rti
.a8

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
.if INI2
    lda #$01                        ; mode 1 -> $21FF, $2100
    sta $4300 + CH_UNBLANK * 16
    lda #$FF
    sta $4301 + CH_UNBLANK * 16
.else
    stz $4300 + CH_UNBLANK * 16     ; mode 0 -> $2100
    stz $4301 + CH_UNBLANK * 16
.endif
    ldx #.loword(tbl_unblank)
    stx $4302 + CH_UNBLANK * 16
    stz $4304 + CH_UNBLANK * 16
    rts

; VMADD -> the hidden buffer, per DISP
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
.a8

; ============================================================
zero_byte:  .byte $00
ff_byte:    .byte $FF

rowtab:     .byte 0, 24, 48, 72, 96, 120, 144, 168
bigy:       .byte SIP_FIRST + 16, SIP_FIRST + 64, SIP_FIRST + 112, SIP_FIRST + 160
limx:
.repeat 17, n
    .byte n * 15
.endrep

; status colours: index bit 2 time over (blue), bit 1 range over (red), bit 0 OAM mismatch (green)
status_col:
.repeat 8, n
    .word (4 + 10 * ((n >> 1) & 1)) | ((4 + 10 * (n & 1)) << 5) | ((4 + 10 * ((n >> 2) & 1)) << 10)
.endrep

; 4bpp: row r = plane0/plane1 word, then 8 zero words (planes 2/3)
; colour 1 on the diagonal, colour 2 elsewhere
diag_tile:
.repeat 8, r
    .byte $80 >> r, ($80 >> r) ^ $FF
.endrep

; 2bpp tiles 1-3, solid colours 1-3 (the light levels)
bg3_chr:
.repeat 3, c
    .repeat 8
        .byte ((c + 1) & 1) * $FF, (((c + 1) >> 1) & 1) * $FF
    .endrep
.endrep
bg3_chr_end:

palette:                            ; BGR555
    .word $0000                     ; 0  black
    .word $001F, $015F, $02BF, $03FF, $03EF, $03E0, $1FE0
    .word $3FE0, $7FE0, $7EE0, $7C00, $2108, $4210, $7FFF
    .word $7C1F                     ; 15 MAGENTA = byte never written
    .word $0000                     ; 16 (BG2 palette 1)
    .word $3DEF                     ; 17 diagonal: grey 15
    .word $1084                     ; 18 background: dark grey 4 (the STATUS colour)
    .word $0000                     ; 19
    .word $0000                     ; 20 BG3 palette 5: 0 transparent
    .word $1084, $2108, $318C       ; 21-23 the light: +4, +8, +12 grey
palette_end:

; OBJ palettes 0-7 (CGRAM 128-255): 1 frame, 2 fill (hue by palette & 3, so 0-3 and 4-7 match), 3 marks
.define FILL(p) (((p) & 3) = 0) * ($0C0E) + (((p) & 3) = 1) * ($0DC3) + (((p) & 3) = 2) * ($40C3) + (((p) & 3) = 3) * ($0DCE)
obj_palette:
.repeat 8, p
    .word $0000, $4E73, FILL(p), $0842
    .repeat 12
        .word $0000
    .endrep
.endrep
obj_palette_end:

.include "obj_chr.inc"

.macro IBYTE v                      ; an INIDISP value: twice in mode 1 ($21FF, $2100)
    .byte v
    .if INI2
        .byte v
    .endif
.endmacro

.if BANDS > 0
; BANDS mode: even bands siphon (repeat entries, as below); odd bands are skipped:
; one non-repeat entry each, so a channel transfers once on the band's first line
; (INIDISP $0F: no blank; the data byte write is made unblanked, so it's dropped)
; and then sits idle for the rest of the band.
.macro BAND_CONST b, siphon_val, skip_val
    .if ((b) .mod 2) = 0
        .byte $80 | BANDS
        .repeat BANDS
            IBYTE siphon_val
        .endrep
    .else
        .byte BANDS
        IBYTE skip_val
    .endif
.endmacro
tbl_blank:
    .byte SIP_FIRST
    IBYTE $80
.repeat NBANDS, b
    BAND_CONST b, $80, $0F
.endrep
    .byte 1                         ; the bottom letterbox
    IBYTE $80
    .byte 0
tbl_unblank:
    .byte SIP_FIRST
    IBYTE $80
.repeat NBANDS, b
    BAND_CONST b, $0F, $0F
.endrep
    .byte 0
.macro BAND_DATA k
    .byte SIP_FIRST
    DATA_LINE 0, k
    .repeat NBANDS, b
        .if (b .mod 2) = 0
            .byte $80 | BANDS
            .repeat BANDS, l
                DATA_LINE 1 + (b / 2) * (BANDS + 1) + l, k
            .endrep
        .else
            .byte BANDS
            DATA_LINE 1 + (b / 2) * (BANDS + 1) + BANDS, k
        .endif
    .endrep
    .byte 0
.endmacro
.repeat DATA_CH, k
.ident(.sprintf("tbl_data%d", k)):
    BAND_DATA k
.endrep

.else
.macro CONST_RUNS_I val
    .repeat NRUNS, r
        RUN_LEN r
        .repeat 127, l
            .if r * 127 + l < SIP_LINES
                IBYTE val
            .endif
        .endrep
    .endrep
.endmacro
tbl_blank:                          ; force blank on: line 0, every band line, then the bottom letterbox
    .byte SIP_FIRST
    IBYTE $80
    CONST_RUNS_I SIP_BLANK
.if GAP > 0
    .byte GAP                       ; below a short band: shown, no siphon
    IBYTE $0F
.endif
    .byte 1
    IBYTE $80
    .byte 0
tbl_unblank:                        ; force blank off every band line (line 0 stays blank: the top letterbox)
    .byte SIP_FIRST
    IBYTE $80
    CONST_RUNS_I $0F
    .byte 0
.repeat DATA_CH, k
.ident(.sprintf("tbl_data%d", k)):
    DATA_TABLE k
.endrep
.endif

; ============================================================
.segment "HEADER"
    .byte "OBJ SIPHON TEST      "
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
