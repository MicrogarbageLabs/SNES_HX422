; ============================================================
;  memmap.asm — the ROM layout every HX-422 object is assembled against.
;
;  Split out from the header on purpose, the way PVSnesLib splits its
;  library header from a project's: EVERY object needs the memory map,
;  but exactly ONE object may carry the .SNESHEADER and the vectors, or
;  they would be defined twice at link time. Here that one object is the
;  C file's, because the compiler emits `.include "hdr.asm"` at the top
;  of its assembly output.
;
;  HiROM, 64 KB banks. The lean core maps $C0-$FF to PSRAM 0-4 MB, so
;  bank 0 of the image is $C0:0000-$FFFF and its upper half is what the
;  $00-$3F mirror serves. Code and interrupt handlers therefore live at
;  $8000 and up, which is why every section here uses ORG $8000.
;
;  Public domain (CC0). No warranty.
; ============================================================

; Every object must record the same architecture or wlalink refuses the
; link ("object files are compiled for different memory architectures").
; PVSnesLib's libtcc.obj is built HiROM + FastROM:
;   - .FASTROM is the speed directive its build emits (there is no .HIROM
;     directive: HiROM comes from the map below and the header's keyword)
;   - the slot list has to match the library's exactly, SRAM slot included,
;     even though nothing here uses it
.FASTROM

.MEMORYMAP
  SLOTSIZE $10000
  DEFAULTSLOT 0
  SLOT 0 $0000                  ; ROM bank: HiROM, $C0:0000-$FFFF
  SLOT 1 $0 $2000               ; low RAM, $00:0000-$1FFF
  SLOT 2 $2000 $E000            ; WRAM,    $7E:2000-$FFFF
  SLOT 3 $0 $10000              ; WRAM,    $7F:0000-$FFFF
  SLOT 4 $6000                  ; SRAM window, as in PVSnesLib's map
.ENDME

.ROMBANKSIZE $10000             ; HiROM: 64 KB banks
; 128 KB unless devkit\build.ps1 -RomSize says otherwise. HX_ROMSIZE is the
; header's size byte for it: hdr.asm's ROMSIZE, 2^n KB.
.IFNDEF HX_ROM_BANKS
.DEFINE HX_ROM_BANKS 2
.ENDIF
.IFNDEF HX_ROMSIZE
.DEFINE HX_ROMSIZE $07
.ENDIF
.ROMBANKS HX_ROM_BANKS

.DEFINE ORG_0 $8000             ; where code sections start inside a bank

; The video queue's chains (gfx.asm), which map.asm patches directly.
; What animation may take of a vblank, in bytes, at 26 a DMA for setting it up:
; the 3 KB block and a DMA, or with hx_vblank_extend(4) 21 lone tiles, which the
; cart has run with the whole palette beside them
.DEFINE HA_BUDGET   3098
.DEFINE HA_BUDGET_E 3780

.DEFINE VQ_L_SIZE  24
.DEFINE VQ_L_TAIL  8*VQ_L_SIZE
.DEFINE VQ_C_BASE  VQ_L_TAIL+3
.DEFINE VQ_C_SIZE  25
.DEFINE VQ_C_TAIL  VQ_C_BASE+6*VQ_C_SIZE
.DEFINE VQ_S_BASE  VQ_C_TAIL+9
.DEFINE VQ_S_SIZE  19
.DEFINE VQ_S_TAIL  VQ_S_BASE+80*VQ_S_SIZE
.DEFINE VQ_CODE    VQ_S_TAIL+1
