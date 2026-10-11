; ============================================================
;  dma_window_header.s -- plain LoROM header for the DMA window test.
;
;  carttype $00 (ROM only): it measures the console, so it runs on the
;  stock FXPak core with no bitstream swap.
;
;  Public domain (CC0). No warranty.
; ============================================================

.segment "HDR"

        .byte "HX422 DMA WINDOW     "   ; $FFC0, 21 bytes

        .byte $20               ; $FFD5 map: LoROM
        .byte $00               ; $FFD6 cart type: ROM only
        .byte $07               ; $FFD7 ROM size: 128 KB
        .byte $00               ; $FFD8 SRAM: none
        .byte $01               ; $FFD9 country: NTSC
        .byte $33               ; $FFDA developer
        .byte $00               ; $FFDB version
        .word $FFFF             ; $FFDC checksum complement (patched)
        .word $0000             ; $FFDE checksum            (patched)
