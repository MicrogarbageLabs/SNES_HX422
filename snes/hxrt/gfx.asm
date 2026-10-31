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
        plp
        rtl

.accu 16
.ENDS
