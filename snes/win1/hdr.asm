; ============================================================
;  hdr.asm -- the ROM header and vectors.
;
;  816-tcc puts `.include "hdr.asm"` into main.c's assembly, so this is
;  the one place the .SNESHEADER and the vector tables are defined. Change
;  NAME (exactly 21 characters); leave the rest: map $31 (HiROM + FastROM)
;  and carttype $E3 are what make the firmware load the HX-422 core, and
;  the vectors are the runtime's (hxrt), which run the game's interrupt
;  work for it.
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

.SNESHEADER
  ID "SNES"

  ;    "123456789012345678901"  ; exactly 21 bytes
  NAME "HX422 WIN1           "

  HIROM
  FASTROM

  CARTRIDGETYPE $E3             ; ROM + coprocessor, no cart RAM: the HX-422 marker
  ROMSIZE HX_ROMSIZE            ; from build.ps1 -RomSize (memmap.asm)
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
