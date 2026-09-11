; ============================================================
;  hx422_probe.s -- does the FXPak load the HX-422 core, and does a ROM run
;  normally on it?
;
;  The HX-422 core is stock sd2snes_base plus one change: eight cartridge
;  reads at $3F:F000-$F007 are served by the fabric:
;
;      'H' 'X' '4' '2' '2'  <rev major> <rev minor>  $A5
;
;  This 128 KB LoROM leaves that address as $FF filler (bank $3F mirrors to
;  file offset $1F000), so the same ROM reads something different on each
;  core:
;
;      72 88 52 50 50 x y 165   HX-422 core loaded (rev x.y)
;      72 88 52 50 ...          HX-421 core (wrong bitstream in the slot)
;      255 ...                  stock core: firmware not flashed, or the
;                               .bi3 is missing from /sd2snes/
;
;  If the core is ours, the probe then soaks: it executes from ROM and
;  re-reads the window 64 times every frame, counting any read that differs
;  from the first. FRAMES climbing with ERRS at 0 means ROM execution and the
;  window both hold up.
;
;  Header: map $30, carttype $E3 -> /sd2snes/fpga_hx422.bi3 (with the
;  HX-422 firmware). ROM size byte is $07 (128 KB) so the firmware's ROM mask
;  matches the image and the stock case really reads filler.
;
;  Public domain (CC0). No warranty.
; ============================================================

.p816
.smart +

SIG     = $60           ; 8 bytes: first read of the window
VERDICT = $68           ; 0 = stock, 1 = HX-421, 2 = HX-422
FRAMES  = $6A           ; 16-bit, wraps
ERRS    = $6C           ; 16-bit, saturates

.segment "CODE"

reset:
        sei
        clc
        xce
        rep #$38
.a16
.i16
        ldx #$01FF
        txs
        lda #$0000
        tcd
        phk
        plb

        sep #$20
.a8
        lda #$8F
        sta $2100               ; forced blank
        stz $4200               ; NMI and IRQ off: vblank is polled
        stz $420C
        stz $212C
        stz $212D
        stz $2130
        stz $2131
        stz $2133

        ; ---- first read of the window -------------------------------
        ldx #$0000
@rd:    lda f:$3FF000,x
        sta SIG,x
        inx
        cpx #8
        bne @rd

        ; ---- classify ------------------------------------------------
        stz VERDICT
        ldx #$0000
@c421:  lda SIG,x               ; "HX42" = one of our cores
        cmp sig_want,x
        bne @classified
        inx
        cpx #4
        bne @c421
        lda #1
        sta VERDICT
        lda SIG+4               ; '2' + check byte = the HX-422 core
        cmp sig_want+4
        bne @classified
        lda SIG+7
        cmp sig_want+7
        bne @classified
        lda #2
        sta VERDICT
@classified:

        rep #$30
.a16
.i16
        stz FRAMES
        stz ERRS
        jsr tm_setup

        lda #.loword(str_title)
        ldx #(2 | (2 << 8))
        jsr tm_print_str

        ; the eight bytes read, as two rows of four
        lda #.loword(str_read)
        ldx #(2 | (5 << 8))
        jsr tm_print_str
        ldy #$0000
@show:  phy
        lda SIG,y
        and #$00FF
        pha
        tya                     ; column = 8 + 6 * (y & 3), row = 5 + y / 4
        and #$0003
        sta $00
        asl
        clc
        adc $00                 ; *3
        asl                     ; *6
        clc
        adc #8
        sta $00
        tya
        lsr
        lsr
        clc
        adc #5
        xba
        ora $00
        tax
        pla
        jsr tm_print_dec5
        ply
        iny
        cpy #8
        bne @show

        ; ---- verdict -------------------------------------------------
        lda VERDICT
        and #$00FF
        cmp #2
        beq @v422
        cmp #1
        beq @v421
        lda #.loword(str_stock)
        ldx #(2 | (9 << 8))
        jsr tm_print_str
        lda #.loword(str_stock2)
        ldx #(2 | (10 << 8))
        jsr tm_print_str
        bra @screen_on
@v421:  lda #.loword(str_421)
        ldx #(2 | (9 << 8))
        jsr tm_print_str
        bra @screen_on
@v422:  lda #.loword(str_422)
        ldx #(2 | (9 << 8))
        jsr tm_print_str
        lda #.loword(str_rev)
        ldx #(2 | (10 << 8))
        jsr tm_print_str
        lda SIG+5
        and #$00FF
        ldx #(6 | (10 << 8))
        jsr tm_print_dec5
        lda SIG+6
        and #$00FF
        ldx #(12 | (10 << 8))
        jsr tm_print_dec5
        lda #.loword(str_frames)
        ldx #(2 | (13 << 8))
        jsr tm_print_str
        lda #.loword(str_errs)
        ldx #(2 | (14 << 8))
        jsr tm_print_str

@screen_on:
        sep #$20
.a8
        lda #$01
        sta $212C               ; BG1 on the main screen
        lda #$0F
        sta $2100               ; screen on

        lda VERDICT
        cmp #2
        beq soak
spin:   bra spin                ; not our core: nothing more to measure


; ---- soak: execute from ROM, hammer the window, report every frame -------
soak:
.a8
        ; outside vblank: 64 passes over the 8-byte window
        ldy #64
@pass:  ldx #$0000
@chk:   lda f:$3FF000,x
        cmp SIG,x
        beq @ok
        rep #$20
.a16
        lda ERRS
        inc a
        beq :+                  ; saturate at 65535
        sta ERRS
:       sep #$20
.a8
@ok:    inx
        cpx #8
        bne @chk
        dey
        bne @pass

        ; wait for vblank, then update the two counters
:       lda $4212
        bpl :-
        rep #$30
.a16
.i16
        inc FRAMES
        lda FRAMES
        ldx #(10 | (13 << 8))
        jsr tm_print_dec5
        lda ERRS
        ldx #(10 | (14 << 8))
        jsr tm_print_dec5
        sep #$20
.a8
:       lda $4212               ; leave vblank before the next pass
        bmi :-
        bra soak


sig_want:   .byte 'H', 'X', '4', '2', '2', 0, 0, $A5

str_title:  .byte "HX422 CORE PROBE", 0
str_read:   .byte "READ", 0
str_422:    .byte "HX422 CORE LOADED", 0
str_rev:    .byte "REV", 0
str_421:    .byte "HX421 CORE  NOT 422", 0
str_stock:  .byte "STOCK CORE", 0
str_stock2: .byte "FW NOT FLASHED OR NO BI3", 0
str_frames: .byte "FRAMES", 0
str_errs:   .byte "ERRS", 0

.include "textmode.inc"


; ---- vectors -----------------------------------------------------------
stop:   bra stop

.segment "VECTORS"
        .word stop, stop, stop, stop, stop, stop, stop, stop
        .word stop, stop, stop, stop
        .word reset             ; $FFFC RESET
        .word stop
