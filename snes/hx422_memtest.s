; ============================================================
;  hx422_memtest.s -- PSRAM test for the HX-422 lean core.
;
;  The lean core maps PSRAM into the SNES address space with a fixed
;  HiROM-style map and allows SNES writes everywhere except the low 512 KB
;  (the code region). This ROM checks that, from the 65816's side:
;
;    1. ZERO WRITE   every word of the writable range <- 0
;    2. ZERO CHECK   every word reads back 0
;    3. PATT WRITE   every word <- offset ^ (bank:bank ^ $5AA5)
;    4. PATT CHECK   every word reads back its pattern
;    5. WRITE PROTECT  a write into the low 512 KB must not stick
;    6. HIROM MIRROR   $08-$3F/$88-$BF:8000-FFFF must alias $C8-$FF
;
;  Range: banks $C8-$FF (PSRAM 0x080000-0x3FFFFF) and $40-$7D (PSRAM
;  0x400000-0x7DFFFF), 7.375 MB. The pattern depends on every address bit,
;  including the bank, so an address line that is stuck or shorted makes
;  two locations alias and the later write shows up as a mismatch at the
;  earlier one. The zero pass catches data bits stuck at 1; the pattern
;  catches bits stuck at 0.
;
;  The loops run from the FastROM mirror (bank $80, MEMSEL=1). A run takes
;  about 90 seconds. The first failure (bank:offset, got, want) and a
;  saturating error count are shown.
;
;  Build variants (-D EMU=n), for checking this program in an emulator:
;    EMU=0  the real test (header $31/$E3 -> fpga_hx422.bi3)
;    EMU=1  tests WRAM bank $7F instead: every pass should say OK
;    EMU=2  tests ROM bank $C1: writes are ignored, so the checks must FAIL
;
;  Public domain (CC0). No warranty.
; ============================================================

.p816
.smart +

.ifndef EMU
EMU = 0
.endif

PTR      = $00          ; 3 bytes: target of [PTR],y (bank in PTR+2)
BANKPAT  = $04          ; pattern key for the current bank
ERRS     = $06          ; error count, saturates at 65535
FAILED   = $08          ; nonzero once the first failure is captured
F_BANK   = $0A
F_OFF    = $0C
F_GOT    = $0E
F_WANT   = $10
EXP      = $12          ; expected word, for record_err
TMPGOT   = $14
PASSVEC  = $16          ; per-bank routine of the current pass
CURBANK  = $18          ; 8-bit
REGPTR   = $1A          ; index into the region table
PASSERR  = $1C          ; set by record_err, cleared per pass
PASSROW  = $1E          ; screen row of the current pass
SIG      = $20          ; 8 bytes read from $00:2800
TMPA     = $28
WP_OK    = $2A
MIR_OK   = $2C
ISLEAN   = $2E

STATUS_COL = 16

.segment "CODE"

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
        lda #$8F
        sta $2100               ; forced blank
        stz $4200               ; NMI/IRQ off; vblank is polled
        stz $420C
        stz $212C
        stz $212D
        stz $2130
        stz $2131
        stz $2133
        lda #$01
        sta $420D               ; FastROM: $80-$FF run at 3.58 MHz
        jml f:FAST_ENTRY        ; continue in the FastROM mirror of this code
fast:
FAST_ENTRY = $800000 | fast
        phk
        plb                     ; DBR = $80: ROM mirror, I/O and low WRAM

        rep #$30
.a16
.i16
        ldx #$0000
@clr:   stz $00,x               ; clear our direct-page variables
        inx
        inx
        cpx #$30
        bne @clr

        ; ---- signature: which core is this? -------------------------
        sep #$20
.a8
        ldx #$0000
@rs:    lda f:$002800,x
        sta SIG,x
        inx
        cpx #8
        bne @rs
        lda #1
        sta ISLEAN
        ldx #$0000
@cs:    lda SIG,x
        cmp sig_want,x
        beq :+
        stz ISLEAN
:       inx
        cpx #8
        bne @cs

        ; ---- static screen --------------------------------------------
        rep #$30
.a16
.i16
        jsr tm_setup

        lda #.loword(str_title)
        ldx #(2 | (1 << 8))
        jsr tm_print_str
        lda #.loword(str_sig)
        ldx #(2 | (3 << 8))
        jsr tm_print_str
        ldy #$0000              ; the eight signature bytes in hex
@sb:    tya                     ; column = 6 + 3*y
        sta TMPA
        asl
        clc
        adc TMPA
        clc
        adc #6
        ora #(3 << 8)
        sta z:TM_CURX           ; sets TM_CURX and TM_CURY together
        sep #$20
.a8
        lda SIG,y
        jsr print_hex8
        rep #$20
.a16
        iny
        cpy #8
        bne @sb

        lda ISLEAN
        and #$00FF
        beq @notlean
        lda #.loword(str_lean)
        bra @coremsg
@notlean:
        lda #.loword(str_notlean)
@coremsg:
        ldx #(2 | (4 << 8))
        jsr tm_print_str

        lda #.loword(str_range)
        ldx #(2 | (6 << 8))
        jsr tm_print_str
        lda #.loword(str_zw)
        ldx #(2 | (8 << 8))
        jsr tm_print_str
        lda #.loword(str_zc)
        ldx #(2 | (9 << 8))
        jsr tm_print_str
        lda #.loword(str_pw)
        ldx #(2 | (10 << 8))
        jsr tm_print_str
        lda #.loword(str_pc)
        ldx #(2 | (11 << 8))
        jsr tm_print_str
        lda #.loword(str_wp)
        ldx #(2 | (12 << 8))
        jsr tm_print_str
        lda #.loword(str_mir)
        ldx #(2 | (13 << 8))
        jsr tm_print_str
        lda #.loword(str_bank)
        ldx #(2 | (15 << 8))
        jsr tm_print_str
        lda #.loword(str_errs)
        ldx #(2 | (16 << 8))
        jsr tm_print_str
        lda #.loword(str_time)
        ldx #(2 | (25 << 8))
        jsr tm_print_str

        sep #$20
.a8
        lda #$01
        sta $212C               ; BG1 on
        lda #$0F
        sta $2100               ; screen on

.if EMU = 0
        lda ISLEAN
        bne run_tests
spin_notlean:
        bra spin_notlean        ; wrong core: writing would test nothing
.endif

run_tests:
        rep #$30
.a16
.i16
        lda #.loword(zero_bank)
        ldx #8
        jsr do_pass
        lda #.loword(check_zero_bank)
        ldx #9
        jsr do_pass
        lda #.loword(patt_bank)
        ldx #10
        jsr do_pass
        lda #.loword(check_patt_bank)
        ldx #11
        jsr do_pass

        ; ---- write protect: the low 512 KB ignores SNES writes --------
        lda f:$C7FFF0
        sta TMPA
        eor #$FFFF
        sta f:$C7FFF0
        lda f:$C7FFF0
        cmp TMPA
        bne :+
        lda #1
        sta WP_OK
:
        ; ---- HiROM mirror: upper halves of $08-$3F/$88-$BF alias $C8+ --
.if EMU = 0
        lda #$1234
        sta f:$089000           ; write via the mirror ...
        lda f:$C89000           ; ... read via the full bank
        cmp #$1234
        bne :+
        lda #$ABCD
        sta f:$C8A000           ; write via the full bank ...
        lda f:$88A000           ; ... read via the FastROM mirror
        cmp #$ABCD
        bne :+
        lda #1
        sta MIR_OK
:
.endif

        ; ---- results --------------------------------------------------
        jsr vbl_wait
        ldx #12
        stx PASSROW
        lda WP_OK
        beq @wpbad
        lda #.loword(str_ok)
        bra @wpshow
@wpbad: lda #.loword(str_err)
@wpshow:
        jsr status_at

        ldx #13
        stx PASSROW
.if EMU = 0
        lda MIR_OK
        beq @mbad
        lda #.loword(str_ok)
        bra @mshow
@mbad:  lda #.loword(str_err)
@mshow:
.else
        lda #.loword(str_skip)
.endif
        jsr status_at

        lda FAILED
        beq @nofail
        jsr vbl_wait
        lda #.loword(str_at)
        ldx #(2 | (18 << 8))
        jsr tm_print_str
        ldx #(5 | (18 << 8))
        stx TM_CURX
        sep #$20
.a8
        lda F_BANK
        jsr print_hex8
        rep #$20
.a16
        lda F_OFF
        jsr print_hex16
        lda #.loword(str_got)
        ldx #(14 | (18 << 8))
        jsr tm_print_str
        ldx #(18 | (18 << 8))
        stx TM_CURX
        lda F_GOT
        jsr print_hex16
        jsr vbl_wait
        lda #.loword(str_want)
        ldx #(2 | (19 << 8))
        jsr tm_print_str
        ldx #(7 | (19 << 8))
        stx TM_CURX
        lda F_WANT
        jsr print_hex16
@nofail:

        ; PASS needs no errors, write protect holding, and (on hardware) the mirror
        jsr vbl_wait
        lda ERRS
        ora FAILED
        bne @fail
        lda WP_OK
        beq @fail
.if EMU = 0
        lda MIR_OK
        beq @fail
.endif
        lda #.loword(str_pass)
        bra @verdict
@fail:  lda #.loword(str_fail)
@verdict:
        ldx #(2 | (22 << 8))
        jsr tm_print_str

done:   bra done


; ---- do_pass: A = per-bank routine, X = screen row (a16 i16) ---------------
do_pass:
.a16
.i16
        sta PASSVEC
        stx PASSROW
        stz PASSERR
        jsr vbl_wait
        lda #.loword(str_run)
        jsr status_at
        ldx #$0000
        stx REGPTR
@region:
        sep #$20
.a8
        ldx REGPTR
        lda regions,x           ; start bank; 0 ends the table
        beq @passdone
        sta CURBANK
@bank:  jsr one_bank
        lda CURBANK
        inc a
        sta CURBANK
        ldx REGPTR
        cmp regions+1,x         ; end bank, exclusive ($00 = past $FF)
        bne @bank
        inx
        inx
        stx REGPTR
        bra @region
@passdone:
        rep #$20
.a16
        jsr vbl_wait
        lda PASSERR
        bne @bad
        lda #.loword(str_ok)
        bra status_at
@bad:   lda #.loword(str_err)
        ; fall through

; ---- status_at: print A (string) at STATUS_COL of row PASSROW ---------------
status_at:
.a16
.i16
        pha
        lda PASSROW
        xba
        ora #STATUS_COL
        tax
        pla
        jmp tm_print_str


; ---- one_bank: run PASSVEC over bank CURBANK, then show progress (a8 i16) ----
one_bank:
.a8
        lda CURBANK
        sta PTR+2
        xba
        lda CURBANK             ; C = bank:bank
        rep #$20
.a16
        eor #$5AA5
        sta BANKPAT
        stz PTR
        ldx #$0000
        jsr (PASSVEC,x)         ; pointer read from PBR $80 = low WRAM
        jsr vbl_wait
        sep #$20
.a8
        ldx #(8 | (15 << 8))
        stx TM_CURX
        lda CURBANK
        jsr print_hex8
        rep #$20
.a16
        lda ERRS
        ldx #(8 | (16 << 8))
        jsr tm_print_dec5
        sep #$20
.a8
        rts


; ---- per-bank passes: [PTR],y over all 32768 words (a16 i16) -----------------
zero_bank:
.a16
.i16
        lda #$0000
        tay
@l:     sta [PTR],y
        iny
        iny
        bne @l
        rts

check_zero_bank:
.a16
.i16
        ldy #$0000
@l:     lda [PTR],y
        bne @bad
@n:     iny
        iny
        bne @l
        rts
@bad:   stz EXP
        jsr record_err
        bra @n

patt_bank:
.a16
.i16
        ldy #$0000
@l:     tya
        eor BANKPAT
        sta [PTR],y
        iny
        iny
        bne @l
        rts

check_patt_bank:
.a16
.i16
        ldy #$0000
@l:     tya
        eor BANKPAT
        cmp [PTR],y
        bne @bad
@n:     iny
        iny
        bne @l
        rts
@bad:   sta EXP
        lda [PTR],y
        jsr record_err
        bra @n

; ---- record_err: A = got, EXP = want, Y = offset; keeps Y (a16 i16) ---------
record_err:
.a16
.i16
        sta TMPGOT
        lda #1
        sta PASSERR
        lda ERRS
        inc a
        beq :+                  ; saturate at 65535
        sta ERRS
:       lda FAILED
        bne @out
        inc FAILED
        lda TMPGOT
        sta F_GOT
        lda EXP
        sta F_WANT
        sty F_OFF
        lda PTR+2
        and #$00FF
        sta F_BANK
@out:   rts


; ---- vbl_wait: return at the START of vblank, so a whole vblank remains ------
vbl_wait:
        php
        sep #$20
.a8
@out:   lda $4212
        bmi @out                ; leave any vblank we are in
@in:    lda $4212
        bpl @in                 ; wait for the next one to begin
        plp
        rts


; ---- hex output at TM_CURX/TM_CURY, advancing the cursor --------------------
print_hex16:                    ; A = value (a16 i16)
.a16
.i16
        pha
        xba
        sep #$20
.a8
        jsr print_hex8          ; high byte
        rep #$20
.a16
        pla
        sep #$20
.a8
        jsr print_hex8          ; low byte
        rep #$20
.a16
        rts

print_hex8:                     ; A = value (a8 i16)
.a8
.i16
        pha
        lsr
        lsr
        lsr
        lsr
        jsr hexchar
        jsr tm_put_char
        inc TM_CURX
        pla
        and #$0F
        jsr hexchar
        jsr tm_put_char
        inc TM_CURX
        rts

hexchar:
.a8
        cmp #10
        bcc :+
        adc #('A' - 10 - 1)     ; carry is set here
        rts
:       adc #'0'                ; carry is clear here
        rts


; ---- data ------------------------------------------------------------------
sig_want:   .byte 'H', 'X', '4', '2', '2', 0, 2, $A5

.if EMU = 0
regions:    .byte $C8, $00, $40, $7E, $00
str_range:  .byte "RANGE 080000 TO 7DFFFF", 0
.elseif EMU = 1
regions:    .byte $7F, $80, $00
str_range:  .byte "EMU TEST  WRAM BANK 7F", 0
.else
regions:    .byte $C1, $C2, $00
str_range:  .byte "EMU TEST  ROM BANK C1  MUST FAIL", 0
.endif

str_title:  .byte "HX422 LEAN CORE MEMTEST", 0
str_sig:    .byte "SIG", 0
str_lean:   .byte "LEAN CORE REV 0 2", 0
str_notlean:.byte "NOT THE LEAN CORE  STOPPED", 0
str_zw:     .byte "ZERO WRITE", 0
str_zc:     .byte "ZERO CHECK", 0
str_pw:     .byte "PATT WRITE", 0
str_pc:     .byte "PATT CHECK", 0
str_wp:     .byte "WRITE PROTECT", 0
str_mir:    .byte "HIROM MIRROR", 0
str_bank:   .byte "BANK", 0
str_errs:   .byte "ERRORS", 0
str_run:    .byte "RUN ", 0
str_ok:     .byte "OK  ", 0
str_err:    .byte "ERR ", 0
str_skip:   .byte "SKIP", 0
str_at:     .byte "AT", 0
str_got:    .byte "GOT", 0
str_want:   .byte "WANT", 0
str_pass:   .byte "MEMTEST PASS", 0
str_fail:   .byte "MEMTEST FAIL", 0
str_time:   .byte "TAKES ABOUT 90 SECONDS", 0

.include "textmode.inc"


; ---- vectors -----------------------------------------------------------------
stop:   bra stop

.segment "VECTORS"
        .word stop, stop, stop, stop, stop, stop, stop, stop
        .word stop, stop, stop, stop
        .word reset             ; $FFFC RESET
        .word stop
