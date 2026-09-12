; ============================================================
;  hx422_memtest_header.s -- HiROM header declaring the HX-422 core.
;
;  The lean core's map is fixed and HiROM-shaped (reset vector from PSRAM
;  0x00FFFC), so its ROMs put the header at file $FFC0 with map $31. The
;  HX-422 firmware maps  map $31 + carttype $E3  to /sd2snes/fpga_hx422.bi3.
;  The build patches the checksum.
;
;  Public domain (CC0). No warranty.
; ============================================================

.segment "HDR"

        ; $FFC0: 21-byte title, space padded
        .byte "HX422 MEMTEST        "

        .byte $31               ; $FFD5 map mode: HiROM + FastROM
        .byte $E3               ; $FFD6 cart type: HX-422  <-- selects fpga_hx422.bi3
        .byte $06               ; $FFD7 ROM size: 2^6 KB = 64 KB
        .byte $00               ; $FFD8 SRAM size: none
        .byte $01               ; $FFD9 country: NTSC
        .byte $33               ; $FFDA developer id
        .byte $00               ; $FFDB version
        .word $FFFF             ; $FFDC checksum complement (patched)
        .word $0000             ; $FFDE checksum            (patched)
