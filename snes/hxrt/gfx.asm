; ============================================================
;  gfx.asm — DMA into the PPU's memories.
;
;  Both run the transfer at once, on channel 1 (the vblank handler has 0
;  and 7), so call them while the PPU is idle: in forced blank, or in
;  vblank for as much as vblank holds. With the screen on and rendering,
;  VRAM ignores the writes. The source can be ROM, PSRAM or WRAM, but not a
;  region a release has taken: they're not for use from the release stub.
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

; The video queue's chains. PSRAM runs them at FastROM speed; without cart
; RAM they're in WRAM, which runs them about a quarter slower.
.IFDEF HX_CARTRAM
.RAMSECTION ".hx_vq_code" BANK HX_CARTRAM SLOT 3
.ELSE
.RAMSECTION ".hx_vq_code" BANK $7F SLOT 3
.ENDIF
hx_vq_code        dsb VQ_CODE
.ENDS

.BASE $C0
.SECTION "hx_gfx" SEMIFREE ORG ORG_0

.accu 16
.index 16

; ---------------------------------------------------------------
;  void hx_vram(u16 vaddr, u32 src, u16 len)
;
;  len bytes from src to VRAM word address vaddr, a word at a time.
;    after php: 5,s vaddr   7,s src low   9,s src high   11,s len
; ---------------------------------------------------------------
hx_vram:
        php
        rep #$30
        lda 5,s
        sta.l $002116                    ; VRAM address, both bytes
        lda 7,s
        sta.l $004312                    ; source
        lda 11,s
        sta.l $004315                    ; length
        sep #$20
.accu 8
        lda 9,s
        sta.l $004314                    ; source bank
        lda #$80
        sta.l $002115                    ; step after the high byte, by a word
        lda #$01
        sta.l $004310                    ; A to B, two registers
        lda #$18
        sta.l $004311                    ; $2118/$2119
        lda #$02
        sta.l $00420B
        plp
        rtl

.accu 16
; ---------------------------------------------------------------
;  void hx_vram_zero(u16 vaddr, u16 len)
;
;  len bytes of zero to VRAM at word address vaddr, by DMA, in forced blank.
;    after php: 5,s vaddr   7,s len
; ---------------------------------------------------------------
hx_vram_zero:
        php
        rep #$30
        lda 5,s
        sta.l $002116
        lda #hx_zero_word
        sta.l $004312
        lda 7,s
        sta.l $004315
        sep #$20
.accu 8
        lda #:hx_zero_word
        sta.l $004314
        lda #$80
        sta.l $002115
        lda #$09                         ; a fixed source, two registers
        sta.l $004310
        lda #$18
        sta.l $004311
        lda #$02
        sta.l $00420B
        plp
        rtl

hx_zero_word:
        .dw 0

.accu 16
; ---------------------------------------------------------------
;  void hx_cgram(u16 index, u32 src, u16 len)
;
;  len bytes from src to the palette at colour index (2 bytes a colour).
;    after php: 5,s index   7,s src low   9,s src high   11,s len
; ---------------------------------------------------------------
hx_cgram:
        php
        rep #$30
        lda 7,s
        sta.l $004312
        lda 11,s
        sta.l $004315
        sep #$20
.accu 8
        lda 9,s
        sta.l $004314
        lda 5,s
        sta.l $002121                    ; colour index
        lda #$00
        sta.l $004310                    ; A to B, one register
        lda #$22
        sta.l $004311                    ; $2122
        lda #$02
        sta.l $00420B
        ; the shadow takes them too, if it's what's sent
        rep #$20
.accu 16
        lda.l hx_pal_bytes
        cmp #25
        bcc hx_cgram_out
        lda 5,s
        asl a
        clc
        adc #hx_palette
        sta.l $002181                    ; WRAM, by $2180
        lda 7,s
        sta.l $004312
        lda 11,s
        sta.l $004315
        sep #$20
.accu 8
        lda #0
        sta.l $002183
        sta.l $004310
        lda 9,s
        sta.l $004314
        lda #$80
        sta.l $004311
        lda #$02
        sta.l $00420B
hx_cgram_out:
        plp
        rtl

.accu 16
; ---------------------------------------------------------------
;  The video queue: DMAs the handler runs at the next waited vblank,
;  straight after OAM.
;
;    if (!hx_vq_begin()) { hx_vq_add(...); hx_vq_scroll(...); hx_vq_arm(); }
;
;  Setting a DMA's registers costs vblank time, so that's done from unrolled
;  code with the values written into its load-immediates during game logic:
;  about a third of the cycles of reading them from a list. Each of the three
;  chains below runs on into a fixed end, and fills from there backwards, so
;  N entries means entering N slots before the end. Nothing is patched in or
;  put back to stop it, and the slots above the entry point never run: a
;  DMA of length 0 would be 64 KB.
;
;    large    8 slots  256 bytes and up, so it sets the length's high byte
;    column   6 slots  $2115 = $81, for a column of a tilemap: three layers,
;                      each up to two where it wraps
;    small   80 slots  everything else
;
;  They run in that order, and within a chain the last one added goes first.
; ---------------------------------------------------------------
; ldx #src : stx $02 : ldx #bank|len<<8 : stx $04 ...
.MACRO VQ_HEAD
        .db $A2, 0, 0, $86, $02, $A2, 0, 0, $86, $04
.ENDM
; ... ldx #vram : stx $2116 : sta $420B
.MACRO VQ_TAIL
        .db $A2, 0, 0, $8E, $16, $21, $8D, $0B, $42
.ENDM

hx_vq_tmpl:
.REPT 8
        VQ_HEAD
        .db $A2, 0, 0, $86, $06          ; ldx #len>>8 : stx $06
        VQ_TAIL
.ENDR
        .db $DC                          ; jml [hx_vq_e_col]
        .dw hx_vq_e_col
.REPT 6
        .db $A2, $81, 0, $8E, $15, $21   ; ldx #$81 : stx $2115
        VQ_HEAD
        VQ_TAIL
.ENDR
        .db $A2, $80, 0, $8E, $15, $21   ; ldx #$80 : stx $2115
        .db $DC                          ; jml [hx_vq_e_small]
        .dw hx_vq_e_small
.REPT 80
        VQ_HEAD
        VQ_TAIL
.ENDR
        .db $6B                          ; rtl
hx_vq_tmpl_end:

; ---------------------------------------------------------------
;  u16 hx_vq_begin(void)   0, or 1 when the last list is still waiting
;                          (a release held it), so it can't be rebuilt yet
; ---------------------------------------------------------------
hx_vq_begin:
        php
        rep #$30
        lda.l hx_vq_go
        and #$00FF
        beq +
        lda #1
        sta.b tcc__r0
        plp
        rtl
+       sep #$20
.accu 8
        lda.l hx_vq_ready
        bne hx_vq_copied
        ldx #0
-       lda.l hx_vq_tmpl,x
        sta.l hx_vq_code,x
        inx
        cpx #VQ_CODE
        bne -
        lda #:hx_vq_code
        sta.l hx_vq_e_large+2
        sta.l hx_vq_e_col+2
        sta.l hx_vq_e_small+2
        lda #1
        sta.l hx_vq_ready
hx_vq_copied:
        lda #0
        sta.l hx_vq_opts
        rep #$21                         ; and carry clear
.accu 16
        lda #VQ_L_TAIL                   ; every chain empty: enter at its end
        sta.l hx_vq_o
        adc #hx_vq_code
        sta.l hx_vq_e_large
        lda #VQ_C_TAIL
        sta.l hx_vq_o+2
        clc
        adc #hx_vq_code
        sta.l hx_vq_e_col
        lda #VQ_S_TAIL
        sta.l hx_vq_o+4
        clc
        adc #hx_vq_code
        sta.l hx_vq_e_small
        lda #0
        sta.b tcc__r0
        plp
        rtl

; ---------------------------------------------------------------
;  u16 hx_vq_add(u16 vaddr, u32 src, u16 len, u16 vmain)
;
;  One DMA: len bytes from src to VRAM. vmain: HX_VQ_WORDS, or HX_VQ_COLUMN
;  to step by 32 for a column of a tilemap (under 256 bytes). Returns 0, or 1
;  when its chain is full or len is 0.
;    after php: 5,s vaddr   7,s src low   9,s src high   11,s len   13,s vmain
; ---------------------------------------------------------------
hx_vq_add:
        php
        rep #$30
        lda 11,s
        beq hx_vq_full
        lda 13,s
        and #$00FF
        cmp #$0081
        beq hx_vq_add_col
        lda 11,s
        cmp #256
        bcs hx_vq_add_large

        lda.l hx_vq_o+4
        cmp #VQ_S_BASE
        beq hx_vq_full
        sec
        sbc #VQ_S_SIZE
        sta.l hx_vq_o+4
        tax
        clc
        adc #hx_vq_code
        sta.l hx_vq_e_small
hx_vq_patch:
        jsr hx_vq_head
        lda 5,s
        sta.l hx_vq_code+11,x
hx_vq_ok:
        lda #0
        sta.b tcc__r0
        plp
        rtl

hx_vq_full:
        lda #1
        sta.b tcc__r0
        plp
        rtl

hx_vq_add_col:
        lda.l hx_vq_o+2
        cmp #VQ_C_BASE
        beq hx_vq_full
        sec
        sbc #VQ_C_SIZE
        sta.l hx_vq_o+2
        tax
        clc
        adc #hx_vq_code
        sta.l hx_vq_e_col
        txa
        clc
        adc #6                           ; past its write to $2115
        tax
        bra hx_vq_patch

hx_vq_add_large:
        lda.l hx_vq_o
        beq hx_vq_full
        sec
        sbc #VQ_L_SIZE
        sta.l hx_vq_o
        tax
        clc
        adc #hx_vq_code
        sta.l hx_vq_e_large
        jsr hx_vq_head
        lda 12,s                         ; the length's high byte, and the next
        and #$00FF
        sta.l hx_vq_code+11,x
        lda 5,s
        sta.l hx_vq_code+16,x
        bra hx_vq_ok

; the source and the bank and low length, the same in every slot. Called with
; two more bytes on the stack: 7,s vaddr, 9,s src low, 11,s src high, 13,s len
hx_vq_head:
        lda 9,s
        sta.l hx_vq_code+1,x
        lda 13,s
        xba
        and #$FF00
        sta.b tcc__r0
        lda 11,s
        and #$00FF
        ora.b tcc__r0
        sta.l hx_vq_code+6,x
        rts

; ---------------------------------------------------------------
;  void hx_vq_scroll(u16 bg1h, u16 bg1v, u16 bg2h, u16 bg2v)
;
;  Scroll to write after this list's DMAs.
;    after php: 5,s bg1h   7,s bg1v   9,s bg2h   11,s bg2v
; ---------------------------------------------------------------
hx_vq_scroll:
        php
        sep #$20
.accu 8
        lda 5,s
        sta.l hx_vq_sc_l
        lda 6,s
        sta.l hx_vq_sc_h
        lda 7,s
        sta.l hx_vq_sc_l+1
        lda 8,s
        sta.l hx_vq_sc_h+1
        lda 9,s
        sta.l hx_vq_sc_l+2
        lda 10,s
        sta.l hx_vq_sc_h+2
        lda 11,s
        sta.l hx_vq_sc_l+3
        lda 12,s
        sta.l hx_vq_sc_h+3
        lda #0                           ; BG3 stays still: 0, and -1 for the top line
        sta.l hx_vq_sc_l+4
        sta.l hx_vq_sc_h+4
        lda #$FF
        sta.l hx_vq_sc_l+5
        lda #$03
        sta.l hx_vq_sc_h+5
        lda #$02
        sta.l hx_vq_opts
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_vq_arm(void)     last: the handler takes it from here
;  u16  hx_vq_end_line(void)  the scanline the last list finished on
; ---------------------------------------------------------------
.accu 16
hx_vq_arm:
        php
        sep #$20
.accu 8
        lda.l hx_vq_opts
        ora #$01
        sta.l hx_vq_go
        plp
        rtl

.accu 16
hx_vq_end_line:
        php
        rep #$30
        lda.l hx_vq_line
        sta.b tcc__r0
        plp
        rtl

.ENDS
