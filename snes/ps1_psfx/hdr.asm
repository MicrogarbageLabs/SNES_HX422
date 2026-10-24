; ============================================================
;  hdr.asm — ROM header and vectors for the PSRAM sound effects test (PS1).
;
;  Same shape as the T1 header: the compiler emits `.include "hdr.asm"`
;  into every C file's assembly, so this is the one object carrying the
;  .SNESHEADER and the vector tables. Map $31 + carttype $E3 is what the
;  firmware matches to load /sd2snes/fpga_hx422.bi3.
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

.SNESHEADER
  ID "SNES"

  ;    "123456789012345678901"  ; exactly 21 bytes
  NAME "HX422 PS1 PSRAM SFX  "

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
