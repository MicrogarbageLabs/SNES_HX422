; ============================================================
;  dma_window.s -- how many bytes fit in the extended blanking window
;  (FMV bandwidth, D1 + D2).
;
;  The FMV picture is 240 wide and letterboxed top and bottom. Those lines
;  are force-blanked, so the DMA window runs from the end of the picture,
;  through vblank, to the start of the next picture. Two H+V timer IRQs
;  bracket it, each re-arming the other:
;
;    bottom IRQ (V = 224-L, in hblank): force blank, arm the top IRQ, latch
;        H/V, fire the DMA channels armed during the frame (ONE trigger),
;        latch H/V again.
;    top IRQ (V = L, in hblank): unblank, arm the bottom IRQ.
;
;  The CPU is halted while a general DMA runs, so the second latch reads
;  the counters a few cycles after the last byte. That gives the rate (the
;  time between the latches) and the margin (how far the end is ahead of
;  the top IRQ's moment) every frame. A DMA that runs past that moment
;  does not corrupt anything: the top IRQ is pending and fires as soon as
;  the bottom one returns, so the screen just stays blank a little longer.
;  The counters are the only reliable sign of an overrun; a negative
;  margin is counted as one.
;
;  Modes (B):
;    ONE DMA        one channel, the whole size: the raw rate.
;    EIGHT CHAINED  eight channels of size/8, one trigger.
;    FMV CHAIN      the FMV sub-frame shape, one trigger, eight channels:
;                   VRAM address, tiles, VRAM address, tilemap high bytes,
;                   palette address, 256 B palette, BG1SC, BG12NBA. BYTES is
;                   the tile part; the rest adds 521.
;
;    FMV20 FLIP     the 20 fps flip vblank (240x200, a third of a frame per
;                   vblank): VRAM address, tiles, VRAM address, 267 tilemap
;                   high bytes, palette address, palette, OAM address, 544 B
;                   OAM. BYTES is the tile part (8000 for a third); the rest
;                   adds 1074. The CPU writes BG1SC, BG12NBA and the OAM
;                   address after the DMA: eight channels, one trigger.
;
;  Unblank (A):
;    TIMER   the top IRQ unblanks at (V = L, H = 280), as above.
;    DONE    no top IRQ: the bottom handler unblanks as soon as the DMA is
;            done. The top band is black tiles, so the unblank may land
;            anywhere in it; the deadline is the START of line L, which
;            leaves line L (black) to take the first line's glitch and the
;            sprite evaluation for the first picture line. MARGIN is
;            measured to that deadline.
;
;  BG1 V scroll is -(L+1), so tilemap row 0 is the first picture line and
;  the bands show the empty rows 30-31 (black). Row 0 is a solid bar: its
;  top line shows whether the unblank landed clean.
;
;  D2, the chain check, runs once at boot in forced blank: the FMV chain
;  with 1 KB of tiles, then a read-back of the tiles, the tilemap bytes and
;  the palette. The two registers can't be read back, so boot sets them
;  WRONG and only the chain sets them right: if you can read the screen,
;  the register writes landed.
;
;  Every fourth window carries the text instead of a measurement (2 KB
;  from a WRAM shadow), so the numbers update at 15 Hz.
;
;  Plain LoROM, carttype $00: it runs on the stock FXPak core. It measures
;  the console, not the cartridge. The IRQ handler runs from bank $00
;  (2.68 MHz), the speed of WRAM, so its overhead is what an FMV handler
;  in WRAM would pay.
;
;  Public domain (CC0). No warranty.
; ============================================================

.p816
.smart +

; ---- direct page ----
PHASE   = $00           ; byte: 0 = the next IRQ is the bottom one, 1 = the top
TRIG    = $01           ; byte: the $420B value for the next window
KIND    = $02           ; byte: what the next window carries: 1 text, 2 measure
LASTK   = $03           ; byte: what the window just finished carried
FFLAG   = $04           ; byte: the top IRQ sets it, the main loop clears it
SV      = $06           ; word: V latched just before the trigger
SH      = $08           ; word: H latched just before the trigger
EV      = $0A           ; word: V latched just after the DMA
EH      = $0C           ; word: H latched just after the DMA
BOTV    = $0E           ; word: 224 - letterbox
TOPV    = $10           ; word: letterbox
SIZE    = $12           ; word: bytes (tile bytes in FMV mode)
MODE    = $14           ; word: 0 ONE, 1 EIGHT, 2 FMV
LBI     = $16           ; word: letterbox index 0..3
FCOUNT  = $18
PAD     = $1A
PADOLD  = $1C
PNEW    = $1E
HOLD    = $20
CHKRES  = $22           ; word: chain check, 0 = OK, bits 1/2/4 = tiles/tilemap/palette
POSS    = $24
POSE    = $26
ELAP    = $28           ; dots between the two latches
MARG    = $2A           ; signed dots from the DMA's end to the top IRQ's moment
WORST   = $2C           ; signed, the least MARG since the last reset
OVRN    = $2E
MEASN   = $30
TOTAL   = $32
RATE10  = $34           ; bytes per line x10
TOOK10  = $36           ; lines x10
FITS    = $38
T1      = $3A
T2      = $3C
MA      = $3E
MB      = $40
P       = $42           ; 4 bytes
REM     = $46
DV      = $48
STRPTR  = $4A
CURX    = $4C           ; CURX/CURY adjacent: a 16-bit STX sets both
CURY    = $4D
DIGITS  = $4E           ; 5 bytes
LEAD    = $54
PCTMP   = $56
DECTMP  = $58
CHUNK   = $5A
SRC     = $5C
TG      = $60           ; 4 bytes: the first two tile words read back
MG      = $64           ; 4 bytes: the first two tilemap words read back
RBRES   = $68           ; word: CPU-written pattern read back, 0 = OK
RBG     = $6A           ; 4 bytes: its first two words as read
MW      = $6E           ; 4 bytes: the tilemap words expected
RW      = $72           ; 4 bytes: the pattern words expected
DONEM   = $76           ; word: 1 = unblank when the DMA is done, 0 = top IRQ
HTGT    = $78           ; word: the deadline's H (HTIME, or 0 in DONE)

SHADOW  = $0800         ; 2 KB WRAM copy of the tilemap
HTIME   = 280           ; both IRQs fire in hblank (picture dots end ~277)
FONT_GLYPHS = 39        ; space, 0-9, A-Z, period, solid

.segment "CODE"

; ---- one H/V latch into vv/hh (A 8-bit). $4201 bit 7 must be 1. ----
.macro LATCH vv, hh
        lda $213F               ; reset the low/high read flip-flops
        lda $2137               ; latch H and V
        lda $213C
        sta hh
        lda $213C
        and #$01
        sta hh+1
        lda $213D
        sta vv
        lda $213D
        and #$01
        sta vv+1
.endmacro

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
        phk
        plb

        sep #$20
.a8
        lda #$8F
        sta $2100               ; forced blank
        stz $4200               ; NMI, IRQs and auto-joypad off
        stz $420C               ; HDMA off: it would steal cycles from every line
        stz $420B
        lda #$FF
        sta $4201               ; bit 7 high, or $2137 never latches
        stz $420D               ; SlowROM: the handler pays WRAM speed
        stz $2101
        stz $2105               ; mode 0
        stz $2106
        lda #$7C
        sta $2107               ; BG1SC WRONG on purpose: the chain sets it
        lda #$07
        sta $210B               ; BG12NBA WRONG on purpose: the chain sets it
        stz $210D
        stz $210D
        lda #$FF
        sta $210E               ; BG1 V scroll -1 ($3FF): screen line 1 shows
        lda #$03                ; tilemap row 0's first line
        sta $210E
        stz $212C
        stz $212D
        stz $2123
        stz $2124
        stz $2125
        stz $212E
        stz $212F
        lda #$30
        sta $2130
        stz $2131
        stz $2133
        lda #$80
        sta $2115               ; VRAM: +1 word after $2119, everywhere

        jsr clear_vram
        jsr clear_shadow
        jsr load_font
        jsr load_palette
        jsr chain_check

        rep #$30
.a16
.i16
        lda #8000               ; boot into the 20 fps case: a third of
        sta SIZE                ; 240x200, 12/12, unblank when done
        lda #3
        sta MODE
        lda #2
        sta LBI
        jsr set_letterbox
        lda #1
        sta DONEM
        stz HTGT
        jsr reset_stats
        stz FCOUNT
        stz PADOLD
        stz HOLD

        sep #$20
.a8
        stz PHASE
        stz TRIG
        stz KIND
        stz LASTK
        stz FFLAG
        lda #$01
        sta $212C               ; BG1 on the main screen
        lda #<HTIME
        sta $4207
        lda #>HTIME
        sta $4208
        lda BOTV
        sta $4209
        stz $420A
        lda #$31                ; H+V IRQ, auto-joypad, no NMI
        sta $4200
        cli

; ============================================================
;  Main loop: one pass per frame, started by the top IRQ.
; ============================================================
main:
        sep #$20
.a8
@wait:  lda FFLAG
        beq @wait
        stz FFLAG
        rep #$30
.a16
.i16
        lda LASTK
        and #$00FF
        cmp #2
        bne :+
        jsr stats
:       jsr input

        ; arm the next window: text every fourth, a measurement otherwise
        lda FCOUNT
        and #$0003
        bne @meas
        jsr arm_text
        bra @armed
@meas:  lda MODE
        asl
        tax
        jsr (arm_tbl,x)
@armed: lda FCOUNT              ; draw once per four frames, the pass before
        and #$0003              ; the text window is armed: it has a whole
        cmp #3                  ; frame of slack if it runs long
        bne :+
        jsr draw
:       inc FCOUNT
        jmp main

arm_tbl: .word arm_one, arm_eight, arm_fmv, arm_fmv20

; ============================================================
;  IRQ: the two halves of the window (one, in DONE).
; ============================================================
irq:
        rep #$30
        pha
        phx
        phy
        sep #$20
.a8
        lda $4211               ; acknowledge the timer
        lda DONEM
        bne @bottom             ; DONE: every IRQ is the bottom one
        lda PHASE
        beq @bottom

        ; ---- top (TIMER only): unblank, arm the bottom ----
        lda #$0F
        sta $2100
        lda BOTV
        sta $4209
        stz $420A
        stz PHASE
        lda #1
        sta FFLAG
@out:   rep #$30
.a16
.i16
        ply
        plx
        pla
        rti

        ; ---- bottom: blank, (arm the top), fire, measure ----
        ; In TIMER the top IRQ is armed BEFORE the trigger, so nothing has
        ; to run after the DMA: if the DMA overruns the top's moment, the
        ; top IRQ fires as soon as this one returns and the unblank is just
        ; late. In DONE the line register is never touched: the same
        ; bottom IRQ comes round every frame. The latches and the
        ; bookkeeping are the test's own cost.
.a8
@bottom:
        lda #$80
        sta $2100
        lda DONEM
        bne :+
        lda TOPV
        sta $4209
        stz $420A
        inc PHASE
:       LATCH SV, SH
        lda TRIG
        sta $420B               ; the CPU halts until the DMA is done
        LATCH EV, EH
        lda MODE                ; FMV20: the registers the chain left out
        cmp #3
        bne :+
        stz $2107               ; BG1SC: the tilemap flip
        lda #$01
        sta $210B               ; BG12NBA: the tile base flip
        stz $2102               ; OAM address back to 0: the PPU only
        stz $2103               ; reloads it at vblank when not blanked
:       lda DONEM
        beq :++
:       bit $4212               ; DONE: wait for hblank. The rest of the
        bvc :-                  ; line where force blank ends is garbage on
        lda #$0F                ; hardware (no BG fetches), black band or not
        sta $2100               ; unblank, inside the black band
        lda #1
        sta FFLAG
:       lda KIND
        sta LASTK
        stz KIND                ; a window nobody re-armed fires nothing: a
        stz TRIG                ; finished channel's count is 0, i.e. 64 KB
        jmp @out

nmi:    rti

; ============================================================
;  Arming. Every register is rewritten each time: a finished DMA leaves
;  the source advanced and the count at zero.
; ============================================================
.a16
.i16
arm_text:
        lda #$0000
        sta $2116               ; VMADD = 0 (address writes are fine mid-frame)
        lda #$1801
        sta $4300               ; mode 1 -> $2118
        lda #SHADOW
        sta $4302
        sep #$20
.a8
        stz $4304
        rep #$20
.a16
        lda #2048
        sta $4305
        sep #$20
.a8
        lda #1
        sta KIND
        sta TRIG
        rep #$20
.a16
        rts

arm_one:
        lda #$2000
        sta $2116
        lda #$1801
        sta $4300
        lda #$8000              ; our own ROM: the content doesn't matter
        sta $4302
        sep #$20
.a8
        stz $4304
        rep #$20
.a16
        lda SIZE
        sta $4305
        sep #$20
.a8
        lda #2
        sta KIND
        lda #1
        ldx SIZE
        bne :+
        lda #0                  ; a count of 0 would mean 64 KB
:       sta TRIG
        rep #$20
.a16
        rts

arm_eight:
        lda #$2000
        sta $2116
        lda SIZE
        lsr
        lsr
        lsr
        sta CHUNK               ; SIZE is a multiple of 32
        lda #$8000
        sta SRC
        ldx #$0000
@ch:    lda #$1801
        sta $4300,x
        lda SRC
        sta $4302,x
        clc
        adc CHUNK
        sta SRC
        sep #$20
.a8
        stz $4304,x
        rep #$20
.a16
        lda CHUNK
        sta $4305,x
        txa
        clc
        adc #$0010
        tax
        cpx #$0080
        bne @ch
        sep #$20
.a8
        lda #2
        sta KIND
        lda #$FF
        ldx CHUNK
        bne :+
        lda #0
:       sta TRIG
        rep #$20
.a16
        rts

; An FMV vblank: eight channels from a table, then the tile count.
arm_fmv:
        lda #.loword(fmv_tbl)
        bra arm_chain
arm_fmv20:
        lda #.loword(fmv20_tbl)
arm_chain:
        sta SRC
        ldx #$0000
        ldy #$0000
@ch:    lda (SRC),y             ; DMAP + BBAD
        sta $4300,x
        iny
        iny
        lda (SRC),y             ; source
        sta $4302,x
        sep #$20
.a8
        stz $4304,x             ; bank 0
        rep #$20
.a16
        iny
        iny
        lda (SRC),y             ; count
        sta $4305,x
        iny
        iny
        txa
        clc
        adc #$0010
        tax
        cpx #$0080
        bne @ch
        lda SIZE
        sta $4315               ; channel 1: the tiles
        sep #$20
.a8
        lda #2
        sta KIND
        lda #$FF
        sta TRIG
        rep #$20
.a16
        rts

; {DMAP, BBAD} {source} {count} per channel, in the order they run
fmv_tbl:
        .byte $01, $16          ; 0: VRAM address for the tiles
        .word t_vm_chr, 2
        .byte $01, $18          ; 1: tiles (count patched)
        .word $8000, 0
        .byte $01, $16          ; 2: VRAM address for the tilemap
        .word t_vm_tm, 2
        .byte $00, $19          ; 3: tilemap high bytes (palette, tile bits 8-9)
        .word t_tmhi, 260
        .byte $00, $21          ; 4: palette address
        .word t_zero, 1
        .byte $00, $22          ; 5: palette
        .word t_pal, 256
        .byte $00, $07          ; 6: BG1SC (the tilemap flip)
        .word t_bg1sc, 1
        .byte $00, $0B          ; 7: BG12NBA (the tile base flip)
        .word t_nba, 1

; The 20 fps flip vblank: a third of 240x200 (250 tiles) and a third of the
; hidden tilemap's high bytes (25 rows x 32 / 3), the palette, OAM. BG1SC
; and BG12NBA are CPU writes after the DMA, which frees two channels.
fmv20_tbl:
        .byte $01, $16          ; 0: VRAM address for the tiles
        .word t_vm_chr, 2
        .byte $01, $18          ; 1: tiles (count patched)
        .word $8000, 0
        .byte $01, $16          ; 2: VRAM address for the tilemap
        .word t_vm_tm, 2
        .byte $00, $19          ; 3: tilemap high bytes
        .word t_tmhi, 267
        .byte $00, $21          ; 4: palette address
        .word t_zero, 1
        .byte $00, $22          ; 5: palette
        .word t_pal, 256
        .byte $01, $02          ; 6: OAM address ($2102, $2103)
        .word t_oamadd, 2
        .byte $00, $04          ; 7: OAM, 544 B
        .word t_oam, 544

extra_tbl: .word 0, 0, 521, 1074   ; bytes beyond the tiles, per mode

t_vm_chr:  .word $2000
t_vm_tm:   .word $1800          ; scratch: the text tilemap is at 0
t_zero:    .byte 0
t_bg1sc:   .byte $00            ; tilemap at word 0, 32x32
t_nba:     .byte $01            ; BG1 tiles at word $1000
t_oamadd:  .word 0
t_oam:                          ; every sprite off screen (Y = $F0)
.repeat 128
        .byte 0, $F0, 0, 0
.endrep
.repeat 32
        .byte 0
.endrep
t_tmhi:
.repeat 267, I
        .byte <(I * 37 + 11)
.endrep
; colours 0 and 1 are the display's own, so the text survives the FMV mode.
; Colour 0 is black: the bands must look like the real letterbox.
t_pal:  .byte $00, $00, $FF, $7F
.repeat 126, I
        .byte <(I * 29 + 7), <(I * 13 + 5) & $7F
.endrep

; ============================================================
;  Statistics for the window just measured.
; ============================================================
.a16
.i16
stats:
        lda SV
        sec
        sbc BOTV
        bpl :+
        clc
        adc #262
:       sta POSS
        lda EV
        sec
        sbc BOTV
        bpl :+
        clc
        adc #262
:       sta POSE

        ; dots between the latches (340 per line)
        lda POSE
        sec
        sbc POSS
        bpl :+
        lda #0
:       cmp #150
        bcc :+
        lda #150
:       jsr x340
        clc
        adc EH
        sec
        sbc SH
        sta ELAP

        ; margin: from the end to the top IRQ's moment, signed
        lda TOPV
        clc
        adc #262
        sec
        sbc BOTV                ; the top line, counted from the bottom
        sec
        sbc POSE
        jsr clamp90
        jsr x340
        clc
        adc HTGT                ; TIMER: the top IRQ; DONE: line L's start
        sec
        sbc EH
        sta MARG

        inc MEASN
        lda MARG
        bpl :+
        inc OVRN
:       lda MARG
        sec
        sbc WORST
        bvc :+
        eor #$8000
:       bpl :+
        lda MARG
        sta WORST
:
        ; total bytes moved
        lda MODE
        asl
        tax
        lda SIZE
        clc
        adc extra_tbl,x
        sta TOTAL

        ; rate x10 = total * 3400 / dots
        stz RATE10
        lda ELAP
        beq @norate
        lda TOTAL
        sta MA
        lda #3400
        sta MB
        jsr mul16
        lda ELAP
        sta DV
        jsr div32
        lda P
        sta RATE10
@norate:
        ; lines x10 = dots / 34
        lda ELAP
        jsr div34
        sta TOOK10

        ; fits about = total + worst margin's worth of bytes at this rate
        lda TOTAL
        sta FITS
        lda ELAP
        beq @done
        lda WORST
        bpl :+
        eor #$FFFF
        inc a
:       sta MA
        lda TOTAL
        sta MB
        jsr mul16
        lda ELAP
        sta DV
        jsr div32
        lda WORST
        bmi @less
        lda TOTAL
        clc
        adc P
        sta FITS
        rts
@less:  lda TOTAL
        sec
        sbc P
        bcs :+
        lda #0
:       sta FITS
@done:  rts

; A (signed) -> A clamped to -90..90
clamp90:
        cmp #$8000
        bcs @neg
        cmp #91
        bcc @ok
        lda #90
        rts
@neg:   cmp #$FFA6              ; -90
        bcs @ok
        lda #$FFA6
@ok:    rts

; A * 340 (mod 2^16; correct for signed values while |result| < 32768)
x340:
        sta T1
        asl
        asl
        sta T2                  ; x4
        asl
        asl                     ; x16
        clc
        adc T2
        sta T2
        lda T1
        asl
        asl
        asl
        asl
        asl
        asl                     ; x64
        clc
        adc T2
        sta T2
        lda T1
        xba
        and #$FF00              ; x256
        clc
        adc T2
        rts

; A / 34 on the CPU divider (A < 65536, result < 2048 for our values)
div34:
        sta $4204
        sep #$20
.a8
        lda #34
        sta $4206
        rep #$20
.a16
        nop
        nop
        nop
        nop
        nop
        nop
        nop
        nop
        lda $4214
        rts

; P (32) = MA * MB, unsigned. MA is consumed.
mul16:
        stz P
        stz P+2
        ldx #16
@l:     asl P
        rol P+2
        asl MA
        bcc :+
        lda P
        clc
        adc MB
        sta P
        lda P+2
        adc #0
        sta P+2
:       dex
        bne @l
        rts

; P (32) = P / DV, unsigned; REM = remainder
div32:
        stz REM
        ldx #32
@l:     asl P
        rol P+2
        rol REM
        bcs @sub                ; 17-bit remainder: certainly >= DV
        lda REM
        cmp DV
        bcc @n
@sub:   lda REM
        sec
        sbc DV
        sta REM
        inc P                   ; bit 0 is free after the shift
@n:     dex
        bne @l
        rts

reset_stats:
        lda #$7FFF
        sta WORST
        stz OVRN
        stz MEASN
        stz RATE10
        stz TOOK10
        stz FITS
        stz ELAP
        rts

; LBI -> TOPV/BOTV, and the bottom IRQ's line now (we're above it)
set_letterbox:
        lda LBI
        asl
        tax
        lda lb_tbl,x
        sta TOPV
        lda #224
        sec
        sbc TOPV
        sta BOTV
        sep #$20
.a8
        sta $4209
        stz $420A
        rep #$20
.a16
        lda TOPV                ; BG1 V scroll -(L+1): tilemap row 0 is the
        eor #$FFFF              ; first picture line
        and #$03FF
        sep #$20
.a8
        sta $210E
        xba
        sta $210E
        rep #$20
.a16
        rts

; A: TIMER <-> DONE. Both modes leave PHASE 0 and the bottom line armed by
; the time the main loop runs, so the switch is just the flag.
set_unblank:
        lda DONEM
        eor #$0001
        sta DONEM
        lda #HTIME
        ldx DONEM
        beq :+
        lda #0
:       sta HTGT
        rts

lb_tbl: .word 0, 8, 12, 16

; ============================================================
;  Input
; ============================================================
; In DONE this runs wherever the DMA ended. A short window (the text one,
; 2 KB) ends right about where the auto-read starts (line 225), and a read
; of $4218 during it returns half-shifted garbage: phantom presses. So:
; near or in vblank, wait for vblank to end, by which time the auto-read
; is long done.
input:
        sep #$20
.a8
        LATCH T1, T2            ; T1 = V now
        rep #$20
.a16
        lda T1
        cmp #218
        bcc @read               ; the picture: last vblank's read is complete
        sep #$20
.a8
:       bit $4212               ; wait for vblank to start (if not yet)...
        bpl :-
:       bit $4212               ; ...and to end
        bmi :-
        rep #$20
.a16
@read:  lda $4218
        sta PAD
        lda PADOLD
        eor #$FFFF
        and PAD
        sta PNEW
        lda PAD
        sta PADOLD

        ; auto-repeat for up/down
        lda PAD
        and #$0C00
        bne :+
        stz HOLD
        bra @keys
:       inc HOLD
        lda HOLD
        cmp #20
        bcc @keys
        and #$0003
        bne @keys
        lda PAD
        and #$0C00
        ora PNEW
        sta PNEW

@keys:  lda PNEW
        and #$0800              ; up
        beq @dn
        lda #32
        bit PAD                 ; V = bit 14 = Y held
        bvc :+
        lda #512
:       clc
        adc SIZE
        cmp #16385
        bcc :+
        lda #16384
:       sta SIZE
        jsr reset_stats
@dn:    lda PNEW
        and #$0400              ; down
        beq @lr
        lda #32
        bit PAD
        bvc :+
        lda #512
:       sta T1
        lda SIZE
        sec
        sbc T1
        bcs :+
        lda #0
:       sta SIZE
        jsr min_fmv
        jsr reset_stats
@lr:    lda PNEW
        and #$0200              ; left
        beq @rt
        lda LBI
        beq @rt
        dec LBI
        jsr set_letterbox
        jsr reset_stats
@rt:    lda PNEW
        and #$0100              ; right
        beq @b
        lda LBI
        cmp #3
        bcs @b
        inc LBI
        jsr set_letterbox
        jsr reset_stats
@b:     lda PNEW
        and #$8000              ; B
        beq @a
        inc MODE
        lda MODE
        cmp #4
        bcc :+
        stz MODE
:       cmp #3
        bne :+
        lda #8000               ; FMV20: a third of 240x200
        sta SIZE
:       jsr min_fmv
        jsr reset_stats
@a:     lda PNEW
        and #$0080              ; A
        beq @x
        jsr set_unblank
        jsr reset_stats
@x:     lda PNEW
        and #$0040              ; X
        beq @done
        jsr reset_stats
@done:  rts

min_fmv:
        lda MODE
        cmp #2
        bcc :+
        lda SIZE
        cmp #32
        bcs :+
        lda #32
        sta SIZE
:       rts

; ============================================================
;  The screen (all into the WRAM shadow)
; ============================================================
draw:
        lda #.loword(s_bar)     ; the first picture line: shows the unblank
        ldx #(0 | (0 << 8))
        jsr print_str_at
        lda #.loword(s_unb)
        ldx #(2 | (16 << 8))
        jsr print_str_at
        lda #.loword(s_timer)
        ldx DONEM
        beq :+
        lda #.loword(s_done)
:       ldx #(10 | (16 << 8))
        jsr print_str_at

        lda #.loword(s_title)
        ldx #(2 | (3 << 8))
        jsr print_str_at

        lda #.loword(s_lb)
        ldx #(2 | (5 << 8))
        jsr print_str_at
        lda TOPV
        ldx #(12 | (5 << 8))
        jsr print_dec5_at
        lda #.loword(s_window)
        ldx #(18 | (5 << 8))
        jsr print_str_at
        lda TOPV
        asl
        clc
        adc #38
        ldx #(24 | (5 << 8))
        jsr print_dec5_at

        lda #.loword(s_mode)
        ldx #(2 | (6 << 8))
        jsr print_str_at
        lda MODE
        asl
        tax
        lda mode_names,x
        ldx #(7 | (6 << 8))
        jsr print_str_at

        lda #.loword(s_bytes)
        ldx #(2 | (7 << 8))
        jsr print_str_at
        lda SIZE
        ldx #(12 | (7 << 8))
        jsr print_dec5_at
        lda #.loword(s_total)
        ldx #(18 | (7 << 8))
        jsr print_str_at
        lda TOTAL
        ldx #(24 | (7 << 8))
        jsr print_dec5_at

        lda #.loword(s_start)
        ldx #(2 | (9 << 8))
        jsr print_str_at
        lda SV
        ldx #(12 | (9 << 8))
        jsr print_dec5_at
        lda #.loword(s_h)
        ldx #(18 | (9 << 8))
        jsr print_str_at
        lda SH
        ldx #(24 | (9 << 8))
        jsr print_dec5_at

        lda #.loword(s_end)
        ldx #(2 | (10 << 8))
        jsr print_str_at
        lda EV
        ldx #(12 | (10 << 8))
        jsr print_dec5_at
        lda #.loword(s_h)
        ldx #(18 | (10 << 8))
        jsr print_str_at
        lda EH
        ldx #(24 | (10 << 8))
        jsr print_dec5_at

        lda #.loword(s_took)
        ldx #(2 | (11 << 8))
        jsr print_str_at
        lda TOOK10
        ldx #(8 | (11 << 8))
        jsr print_dec1_at
        lda #.loword(s_rate)
        ldx #(17 | (11 << 8))
        jsr print_str_at
        lda RATE10
        ldx #(22 | (11 << 8))
        jsr print_dec1_at

        ; worst margin, in lines x10
        lda WORST
        bmi @over
        lda #.loword(s_margin)
        ldx #(2 | (13 << 8))
        jsr print_str_at
        lda MEASN
        beq :+
        lda WORST
:       jsr div34
        bra @wm
@over:  lda #.loword(s_over)
        ldx #(2 | (13 << 8))
        jsr print_str_at
        lda WORST
        eor #$FFFF
        inc a
        jsr div34
@wm:    ldx #(15 | (13 << 8))
        jsr print_dec1_at
        lda #.loword(s_lines)
        ldx #(23 | (13 << 8))
        jsr print_str_at

        lda #.loword(s_fits)
        ldx #(2 | (14 << 8))
        jsr print_str_at
        lda FITS
        ldx #(15 | (14 << 8))
        jsr print_dec5_at
        lda #.loword(s_bytesw)
        ldx #(21 | (14 << 8))
        jsr print_str_at

        lda #.loword(s_ovr)
        ldx #(2 | (15 << 8))
        jsr print_str_at
        lda OVRN
        ldx #(12 | (15 << 8))
        jsr print_dec5_at
        lda #.loword(s_of)
        ldx #(18 | (15 << 8))
        jsr print_str_at
        lda MEASN
        ldx #(21 | (15 << 8))
        jsr print_dec5_at

        lda #.loword(s_chain)
        ldx #(2 | (17 << 8))
        jsr print_str_at
        lda CHKRES
        bne @bad
        lda #.loword(s_ok)
        ldx #(14 | (17 << 8))
        jsr print_str_at
        bra @help
@bad:   lda #.loword(s_bad)
        ldx #(14 | (17 << 8))
        jsr print_str_at
        lda CHKRES
        ldx #(18 | (17 << 8))
        jsr print_dec5_at

@help:  ; the read-back evidence: tiles, then tilemap, as bytes in VRAM order
        lda #.loword(s_got)
        ldx #(2 | (18 << 8))
        jsr print_str_at
        lda #TG
        ldx #(7 | (18 << 8))
        jsr print_hex4b
        lda #MG
        ldx #(17 | (18 << 8))
        jsr print_hex4b
        lda #.loword(s_want)
        ldx #(2 | (19 << 8))
        jsr print_str_at
        lda #$8000
        ldx #(7 | (19 << 8))
        jsr print_hex4b
        lda #MW
        ldx #(17 | (19 << 8))
        jsr print_hex4b
        lda #.loword(s_rb)
        ldx #(2 | (20 << 8))
        jsr print_str_at
        lda #.loword(s_ok)
        ldx RBRES
        beq :+
        lda #.loword(s_bad)
:       ldx #(11 | (20 << 8))
        jsr print_str_at
        lda #RBG
        ldx #(17 | (20 << 8))
        jsr print_hex4b

        lda #.loword(s_pad)     ; raw pad, this frame and last (PAD, PADOLD)
        ldx #(2 | (21 << 8))
        jsr print_str_at
        lda #PAD
        ldx #(7 | (21 << 8))
        jsr print_hex4b

        lda #.loword(s_help1)
        ldx #(2 | (22 << 8))
        jsr print_str_at
        lda #.loword(s_help2)
        ldx #(2 | (23 << 8))
        jsr print_str_at
        lda #.loword(s_help3)
        ldx #(2 | (24 << 8))
        jsr print_str_at
        rts

; ---- print_hex4b: A = address of 4 bytes (bank 0), X = position ----
print_hex4b:
        sta STRPTR
        stx CURX
        ldy #$0000
@b:     sep #$20
.a8
        lda (STRPTR),y
        pha
        lsr
        lsr
        lsr
        lsr
        jsr hexch
        pla
        and #$0F
        jsr hexch
        rep #$20
.a16
        iny
        cpy #4
        bne @b
        rts

hexch:
.a8
        cmp #10
        bcc :+
        adc #'A'-10-1           ; carry is set here: adds one more
        bra :++
:       adc #'0'                ; carry is clear here
:       jsr put_char
        inc CURX
        rts
.a16

mode_names: .word s_m0, s_m1, s_m2, s_m3

s_bar:    .byte "################################", 0
s_unb:    .byte "UNBLANK", 0
s_pad:    .byte "PAD", 0
s_timer:  .byte "AT TIMER", 0
s_done:   .byte "DMA DONE", 0
s_m3:     .byte "FMV20 FLIP   ", 0

s_title:  .byte "DMA WINDOW TEST", 0
s_lb:     .byte "LETTERBOX", 0
s_window: .byte "LINES", 0
s_mode:   .byte "MODE", 0
s_m0:     .byte "ONE DMA      ", 0
s_m1:     .byte "EIGHT CHAINED", 0
s_m2:     .byte "FMV CHAIN    ", 0
s_bytes:  .byte "BYTES", 0
s_total:  .byte "TOTAL", 0
s_start:  .byte "START V", 0
s_end:    .byte "END   V", 0
s_h:      .byte "H", 0
s_took:   .byte "TOOK", 0
s_rate:   .byte "RATE", 0
s_margin: .byte "WORST MARGIN", 0
s_over:   .byte "WORST OVER  ", 0
s_lines:  .byte "LINES", 0
s_fits:   .byte "FITS ABOUT", 0
s_bytesw: .byte "BYTES", 0
s_ovr:    .byte "OVERRUNS", 0
s_of:     .byte "OF", 0
s_chain:  .byte "CHAIN CHECK", 0
s_ok:     .byte "OK      ", 0
s_bad:    .byte "BAD", 0
s_got:    .byte "GOT", 0
s_want:   .byte "WANT", 0
s_rb:     .byte "READBACK", 0
s_help1:  .byte "UP DOWN SIZE   Y FASTER", 0
s_help2:  .byte "LEFT RIGHT LETTERBOX", 0
s_help3:  .byte "B MODE  A UNBLANK  X RESET", 0

; ---- print_str_at: A = string, X low = column, X high = row ----
print_str_at:
        sta STRPTR
        stx CURX
        ldy #$0000
@next:  sep #$20
.a8
        lda (STRPTR),y
        beq @done
        jsr put_char
        inc CURX
        rep #$20
.a16
        iny
        bra @next
@done:  rep #$20
.a16
        rts

; ---- print_dec1_at: A = value x10, printed as NNNNN.N (7 columns) ----
print_dec1_at:
        stx DECTMP
        sta $4204
        sep #$20
.a8
        lda #10
        sta $4206
        rep #$20
.a16
        nop
        nop
        nop
        nop
        nop
        nop
        nop
        nop
        lda $4216
        pha                     ; tenths
        lda $4214
        ldx DECTMP
        jsr print_dec5_at       ; leaves CURX past the units
        sep #$20
.a8
        lda #'.'
        jsr put_char
        inc CURX
        rep #$20
.a16
        pla
        sep #$20
.a8
        clc
        adc #'0'
        jsr put_char
        rep #$20
.a16
        rts

; ---- print_dec5_at: A = value, X = position; right-aligned in 5 ----
print_dec5_at:
        sta DECTMP
        stx CURX
        ldx #4
@div:   lda DECTMP
        sta $4204
        sep #$20
.a8
        lda #10
        sta $4206
        rep #$20
.a16
        nop
        nop
        nop
        nop
        nop
        nop
        nop
        nop
        lda $4216
        sep #$20
.a8
        sta DIGITS,x
        rep #$20
.a16
        lda $4214
        sta DECTMP
        dex
        bpl @div

        ldx #$0000
        sep #$20
.a8
        lda #1
        sta LEAD
@emit:  lda DIGITS,x
        bne @show
        cpx #4
        beq @show
        lda LEAD
        beq @show0
        lda #' '
        jsr put_char
        bra @adv
@show0: lda DIGITS,x
@show:  stz LEAD
        clc
        adc #'0'
        jsr put_char
@adv:   inc CURX                ; A stays 8-bit across this loop
        inx
        cpx #5
        bne @emit
        rep #$20
.a16
        rts

; ---- put_char: A (8-bit) = ASCII, into the shadow at CURX/CURY ----
put_char:
.a8
        phx
        jsr char_to_tile
        rep #$20
.a16
        and #$00FF
        pha
        lda CURY
        and #$00FF
        asl
        asl
        asl
        asl
        asl
        sta PCTMP
        lda CURX
        and #$00FF
        clc
        adc PCTMP
        asl
        tax
        pla
        sta SHADOW,x            ; tile, palette 0
        sep #$20
.a8
        plx
        rts

; space 0, '0'-'9' 1..10, 'A'-'Z' 11..36, '.' 37, '#' 38 (solid), else 0
char_to_tile:
.a8
        cmp #'#'
        bne :+
        lda #38
        rts
:       cmp #'.'
        bne :+
        lda #37
        rts
:       cmp #'0'
        bcc @space
        cmp #'9'+1
        bcs @alpha
        sec
        sbc #'0'-1
        rts
@alpha: cmp #'A'
        bcc @space
        cmp #'Z'+1
        bcs @space
        sec
        sbc #'A'-11
        rts
@space: lda #0
        rts

; ============================================================
;  Set-up (forced blank)
; ============================================================
.a8
.i16
clear_vram:
        ldx #$0000
        stx $2116
        lda #$09                ; fixed source, mode 1
        sta $4300
        lda #$18
        sta $4301
        ldx #.loword(t_zero2)
        stx $4302
        stz $4304
        ldx #$0000              ; 0 = 65536 bytes
        stx $4305
        lda #$01
        sta $420B
        rts
t_zero2: .word 0

clear_shadow:
        rep #$20
.a16
        ldx #$0000
@l:     stz SHADOW,x
        inx
        inx
        cpx #2048
        bne @l
        sep #$20
.a8
        rts

load_font:
        ldx #$1000
        stx $2116
        ldx #$0000
@row:   lda font,x
        sta $2118
        stz $2119
        inx
        cpx #(FONT_GLYPHS * 8)
        bne @row
        rts

load_palette:
        stz $2121
        ldx #$0000
@l:     lda t_pal,x
        sta $2122
        inx
        cpx #4
        bne @l
        rts

; D2: the FMV chain once with 1 KB of tiles, then read everything back.
chain_check:
        rep #$20
.a16
        lda #1024
        sta SIZE
        jsr arm_fmv
        sep #$20
.a8
        lda #$FF
        sta $420B
        rep #$20
.a16
        stz CHKRES

        ; what the tilemap and the pattern should read back as
        lda t_tmhi              ; [0] in the low byte, [1] in the high
        and #$00FF
        xba
        sta MW                  ; 00, t_tmhi[0]
        lda t_tmhi
        and #$FF00
        sta MW+2                ; 00, t_tmhi[1]
        lda #$FF00
        sta RW                  ; 00 FF
        lda #$FE01
        sta RW+2                ; 01 FE

        ; the first two tile words as read, for the screen
        lda #$2000
        sta $2116
        lda $2139               ; dummy: the first read after VMADD repeats
        lda $2139               ; a 16-bit read: $2139 then $213A
        sta TG
        lda $2139
        sta TG+2

        ; tiles: VRAM $2000.. against ROM $8000..
        lda #$2000
        sta $2116
        lda $2139               ; dummy read (see above)
        ldx #$0000
        sep #$20
.a8
@chr:   lda $2139
        cmp $8000,x
        bne @chrbad
        lda $213A
        cmp $8001,x
        bne @chrbad
        inx
        inx
        cpx #1024
        bne @chr
        bra @tm
@chrbad:
        lda #1
        tsb CHKRES

@tm:    rep #$20
.a16
        lda #$1800
        sta $2116
        lda $2139               ; dummy read
        lda $2139
        sta MG
        lda $2139
        sta MG+2
        lda #$1800
        sta $2116
        lda $2139               ; dummy read
        ldx #$0000
        sep #$20
.a8
@tml:   lda $2139               ; low byte: not written, skip it
        lda $213A
        cmp t_tmhi,x
        bne @tmbad
        inx
        cpx #260
        bne @tml
        bra @pal
@tmbad: lda #2
        tsb CHKRES

@pal:   stz $2121
        ldx #$0000
@pl:    lda $213B
        cmp t_pal,x
        bne @palbad
        inx
        lda $213B
        and #$7F                ; bit 15 of a colour reads as open bus
        cmp t_pal,x
        bne @palbad
        inx
        cpx #256
        bne @pl
        bra @rb
@palbad:
        lda #4
        tsb CHKRES

        ; The read-back method on its own: 64 words the CPU writes at $7000
        ; (lo = i, hi = i xor FF), read back exactly as above. If this fails
        ; too, the chain is innocent and the read-back is wrong.
@rb:    rep #$20
.a16
        lda #$7000
        sta $2116
        ldx #$0000
@rbw:   jsr rb_word
        sta $2118               ; $2118 then $2119
        inx
        cpx #64
        bne @rbw
        lda #$7000
        sta $2116
        lda $2139               ; dummy read
        lda $2139
        sta RBG
        lda $2139
        sta RBG+2
        lda #$7000
        sta $2116
        lda $2139               ; dummy read
        stz RBRES
        ldx #$0000
@rbr:   jsr rb_word
        sta T1
        lda $2139
        cmp T1
        bne @rbbad
        inx
        cpx #64
        bne @rbr
        bra @rbx
@rbbad: lda #1
        sta RBRES
@rbx:   sep #$20
.a8
        rts

; X = i -> A = the pattern word: lo = i, hi = i xor FF
rb_word:
.a16
        txa
        eor #$00FF
        xba
        sta T2
        txa
        ora T2
        rts
.a8

; ---- 8x8 1bpp font: space, 0-9, A-Z, period ----
font:
    .byte $00,$00,$00,$00,$00,$00,$00,$00   ; space
    .byte $3C,$66,$6E,$7E,$76,$66,$3C,$00   ; 0
    .byte $18,$38,$18,$18,$18,$18,$7E,$00   ; 1
    .byte $3C,$66,$06,$0C,$18,$30,$7E,$00   ; 2
    .byte $3C,$66,$06,$1C,$06,$66,$3C,$00   ; 3
    .byte $0C,$1C,$3C,$6C,$7E,$0C,$0C,$00   ; 4
    .byte $7E,$60,$7C,$06,$06,$66,$3C,$00   ; 5
    .byte $1C,$30,$60,$7C,$66,$66,$3C,$00   ; 6
    .byte $7E,$06,$0C,$18,$30,$30,$30,$00   ; 7
    .byte $3C,$66,$66,$3C,$66,$66,$3C,$00   ; 8
    .byte $3C,$66,$66,$3E,$06,$0C,$38,$00   ; 9
    .byte $3C,$66,$66,$7E,$66,$66,$66,$00   ; A
    .byte $7C,$66,$66,$7C,$66,$66,$7C,$00   ; B
    .byte $3C,$66,$60,$60,$60,$66,$3C,$00   ; C
    .byte $78,$6C,$66,$66,$66,$6C,$78,$00   ; D
    .byte $7E,$60,$60,$7C,$60,$60,$7E,$00   ; E
    .byte $7E,$60,$60,$7C,$60,$60,$60,$00   ; F
    .byte $3C,$66,$60,$6E,$66,$66,$3C,$00   ; G
    .byte $66,$66,$66,$7E,$66,$66,$66,$00   ; H
    .byte $3C,$18,$18,$18,$18,$18,$3C,$00   ; I
    .byte $1E,$0C,$0C,$0C,$0C,$6C,$38,$00   ; J
    .byte $66,$6C,$78,$70,$78,$6C,$66,$00   ; K
    .byte $60,$60,$60,$60,$60,$60,$7E,$00   ; L
    .byte $63,$77,$7F,$6B,$63,$63,$63,$00   ; M
    .byte $66,$76,$7E,$6E,$66,$66,$66,$00   ; N
    .byte $3C,$66,$66,$66,$66,$66,$3C,$00   ; O
    .byte $7C,$66,$66,$7C,$60,$60,$60,$00   ; P
    .byte $3C,$66,$66,$66,$6E,$6C,$3A,$00   ; Q
    .byte $7C,$66,$66,$7C,$78,$6C,$66,$00   ; R
    .byte $3C,$66,$60,$3C,$06,$66,$3C,$00   ; S
    .byte $7E,$18,$18,$18,$18,$18,$18,$00   ; T
    .byte $66,$66,$66,$66,$66,$66,$3C,$00   ; U
    .byte $66,$66,$66,$66,$66,$3C,$18,$00   ; V
    .byte $63,$63,$63,$6B,$7F,$77,$63,$00   ; W
    .byte $66,$66,$3C,$18,$3C,$66,$66,$00   ; X
    .byte $66,$66,$3C,$18,$18,$18,$18,$00   ; Y
    .byte $7E,$06,$0C,$18,$30,$60,$7E,$00   ; Z
    .byte $00,$00,$00,$00,$00,$18,$18,$00   ; .
    .byte $FF,$FF,$FF,$FF,$FF,$FF,$FF,$FF   ; solid (#)

stop:   bra stop

.segment "VECTORS"
        .word stop, stop, stop, nmi, stop, irq, stop, stop   ; native: COP BRK ABORT NMI - IRQ - -
        .word stop, stop, stop, stop
        .word reset             ; $FFFC RESET
        .word stop
