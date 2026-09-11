; ============================================================
;  hx422_header.s -- SNES header declaring the HX-422 core.
;
;  With the HX-422 firmware (firmware/sd2snes-hx422.patch), smc.c picks the
;  per-game FPGA core from map + carttype:
;
;      else if (header->map == 0x30 && header->carttype == 0xe3) {
;          props->has_hx422 = 1;
;          props->fpga_conf = FPGA_HX422;     // /sd2snes/fpga_hx422.bi3
;      }
;
;  $E3 = "ROM + other coprocessor", no cart RAM, which is what HX-422 is. The
;  checksum is patched by build-probe.ps1: sd2snes scores candidate header
;  locations and a valid checksum helps the LoROM one win.
;
;  Public domain (CC0). No warranty.
; ============================================================

.segment "HDR"

        ; $FFC0: 21-byte title, space padded
        .byte "HX422 CORE PROBE     "

        .byte $30               ; $FFD5 map mode: LoROM + FastROM
        .byte $E3               ; $FFD6 cart type: HX-422  <-- selects fpga_hx422.bi3
        .byte $07               ; $FFD7 ROM size: 2^7 KB = 128 KB, matches the image
        .byte $00               ; $FFD8 SRAM size: none
        .byte $01               ; $FFD9 country: NTSC
        .byte $33               ; $FFDA developer id
        .byte $00               ; $FFDB version
        .word $FFFF             ; $FFDC checksum complement (patched)
        .word $0000             ; $FFDE checksum            (patched)
