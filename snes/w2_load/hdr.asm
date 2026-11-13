; ============================================================
;  hdr.asm — ROM header and vectors for the W2 ROM (a load from the card into PSRAM while a program runs frames from work RAM).
;
;  The compiler emits `.include "hdr.asm"` at the top of every C file's
;  assembly, so this is the one object that carries the .SNESHEADER and
;  the vector tables. Everything else includes memmap.asm instead.
;
;  The lean core needs map $31 (HiROM + FastROM) and cart type $E3:
;  that pair is what the HX-422 firmware matches to load
;  /sd2snes/fpga_hx422.bi3.
;
;  NMI and IRQ point at return-only stubs in crt0.asm. They are used
;  only until hx_init arms the FPGA's BRAM vector table at T4; RESET
;  always comes from ROM.
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

.SNESHEADER
  ID "SNES"

  ;    "123456789012345678901"  ; exactly 21 bytes
  NAME "HX422 W2 LOAD RUN    "

  HIROM
  FASTROM

  CARTRIDGETYPE $E3             ; ROM + coprocessor, no cart RAM: the HX-422 marker
  ROMSIZE $07                   ; $07 = 1 Mbit = 128 KB
  SRAMSIZE $00
  COUNTRY $01
  LICENSEECODE $00
  VERSION $00
.ENDSNES

.SNESNATIVEVECTOR
  COP hx_irq_stub
  BRK hx_irq_stub
  ABORT hx_irq_stub
  NMI hx_nmi_stub
  IRQ hx_irq_stub
.ENDNATIVEVECTOR

.SNESEMUVECTOR
  COP hx_irq_stub
  ABORT hx_irq_stub
  NMI hx_nmi_stub
  RESET hx_start                ; where execution starts
  IRQBRK hx_irq_stub
.ENDEMUVECTOR

.BASE $C0                       ; HiROM + FastROM: code runs in $C0 and up
