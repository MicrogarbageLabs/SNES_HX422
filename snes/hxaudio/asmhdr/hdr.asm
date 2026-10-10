; ============================================================
;  hdr.asm for the hxaudio library's C files.
;
;  816-tcc puts `.include "hdr.asm"` at the top of every C file's
;  assembly. A project's own hdr.asm carries the ROM header and vectors,
;  which must exist once, so the library's files are assembled with this
;  directory first on the include path: the memory map, nothing else.
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"
