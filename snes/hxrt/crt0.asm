; ============================================================
;  crt0.asm — HX-422 start-up code.
;
;  Derived from PVSnesLib's crt0_snes.asm (Copyright (C) 2012-2024
;  Alekmaul, DigiDwrf; zlib licence, notice kept below). Changes:
;
;    - it does NOT call consoleInit, which would turn NMI back on with
;      PVSnesLib's own handler. The HX-422 game owns the NMI.
;    - no malloc_init: nothing here uses the heap yet.
;    - it calls hx_init before main, so the signature check and the
;      command window are up before any game code runs.
;    - the map only: the .SNESHEADER and the vectors belong to the C
;      object, whose generated assembly includes hdr.asm.
;
;  What it keeps, because the C compiler needs it: the tcc register page
;  at direct page $0000, the memcpy/memmove stubs, the .data copy and
;  the .bss clear.
;
;  ---------------------------------------------------------------
;  Copyright (C) 2012-2024 Alekmaul, DigiDwrf
;
;  This software is provided 'as-is', without any express or implied
;  warranty.  In no event will the authors be held liable for any
;  damages arising from the use of this software.
;
;  Permission is granted to anyone to use this software for any
;  purpose, including commercial applications, and to alter it and
;  redistribute it freely, subject to the following restrictions:
;
;  1. The origin of this software must not be misrepresented; you
;     must not claim that you wrote the original software. If you use
;     this software in a product, an acknowledgment in the product
;     documentation would be appreciated but is not required.
;  2. Altered source versions must be plainly marked as such, and
;     must not be misrepresented as being the original software.
;  3. This notice may not be removed or altered from any source
;     distribution.
;  ---------------------------------------------------------------
; ============================================================

.include "memmap.asm"

; The tcc imaginary registers must start at $00:0000. The vblank handler
; (T4) will use a second page so it can't clobber these.
.RAMSECTION ".registers" BANK 0 SLOT 1 ORGA 0 FORCE PRIORITY 1000
tcc__registers dsb 0
tcc__r0 dsb 2
tcc__r0h dsb 2
tcc__r1 dsb 2
tcc__r1h dsb 2
tcc__r2 dsb 2
tcc__r2h dsb 2
tcc__r3 dsb 2
tcc__r3h dsb 2
tcc__r4 dsb 2
tcc__r4h dsb 2
tcc__r5 dsb 2
tcc__r5h dsb 2
tcc__r9 dsb 2
tcc__r9h dsb 2
tcc__r10 dsb 2
tcc__r10h dsb 2
tcc__f2 dsb 2
tcc__f2h dsb 2
tcc__f3 dsb 2
tcc__f3h dsb 2
move_insn dsb 4                         ; 3 bytes mvn + 1 byte rts
move_backwards_insn dsb 4               ; 3 bytes mvp + 1 byte rts
tcc__a0 dsb 2                           ; fastcall / regparm parameter slots (816-tcc fork)
tcc__a1 dsb 2
tcc__a2 dsb 2
tcc__a3 dsb 2
tcc__l0 dsb 2                           ; locals kept in the direct page, callee-saved (816-tcc fork)
tcc__l1 dsb 2
tcc__l2 dsb 2
tcc__l3 dsb 2                           ; the page is 64 bytes: the vblank callback's own page is too
.ENDS

; Initialised globals live in ROM ("glob.data") and are copied to WRAM
; ("globram.data") at start-up. Both sections must exist even when empty.
;
; Cart RAM (the build's -CartRam, the compiler's -mcartram): assembled with
; HX_CARTRAM = a PSRAM bank ($C8) and HX_CARTRAM_SIZE = the bytes from its
; start the globals may use ($10000), the C globals live there instead:
; this file's anchors take every object's .bss and the initialised copy,
; DB points at the bank (C reaches its own globals DB-relative, at FastROM
; speed), and start-up clears the area before copying the initial values
; in. Slot 3 is any bank's $0000-$FFFF: a new slot would break the memory
; map libtcc.obj must share. What must stay in WRAM is HX_WRAM (hx422.h).
.IFDEF HX_CARTRAM
.IFNDEF HX_CARTRAM_SIZE
.DEFINE HX_CARTRAM_SIZE $10000
.ENDIF
.RAMSECTION "globram.data" BANK HX_CARTRAM SLOT 3 KEEP
.ENDS
.RAMSECTION "cartram.bss" BANK HX_CARTRAM SLOT 3 KEEP
.ENDS
.ELSE
.RAMSECTION "globram.data" BANK $7f SLOT 3 KEEP
.ENDS
.ENDIF

.BANK 0
.BASE $C0

.SECTION "glob.data" SEMIFREE ORG ORG_0 KEEP
.ENDS

.EMPTYFILL $00                          ; unused space is BRK, which stops a runaway PC

; ---------------------------------------------------------------
;  Everything in one section: a jsr between these routines can then
;  never cross a bank boundary.
; ---------------------------------------------------------------
.SECTION "hx_crt0" SEMIFREE ORG ORG_0

; Interrupt stubs, used only until hx_init arms the BRAM vector table
; (T4). RESET always comes from the ROM's own vectors.
hx_nmi_stub:
        pha                             ; same width in and out: M is unchanged
        lda.l $004210                   ; acknowledge, so the flag can't stick
        pla
        rti

hx_irq_stub:
        rti

; ---------------------------------------------------------------
;  SNES power-on state: PPU registers to a known state, FastROM on.
;  Runs in forced blank; the caller unblanks once it has drawn.
; ---------------------------------------------------------------
hx_snesinit:
        rep #$10                        ; X/Y 16 bit
        sep #$20                        ; A 8 bit

        lda #$8F
        sta $2100                       ; forced blank, full brightness
        stz $2101                       ; OBJ size and base
        stz $2102                       ; OAM address
        stz $2103

        ldx.w #$2105
-       stz $0000,x                     ; $2105-$210C: modes, tilemap and CHR bases
        inx
        cpx #$210d
        bne -

-       stz $0000,x                     ; $210D-$2114: scroll registers, two writes each
        stz $0000,x
        inx
        cpx #$2115
        bne -

        lda #$80
        sta $2115                       ; VRAM address increments after $2119
        stz $2116
        stz $2117
        stz $211A                       ; mode 7 setup
        stz $211B
        lda #$01
        sta $211B                       ; mode 7 matrix A = 1.0

        ldx.w #$211c
-       stz $0000,x
        stz $0000,x
        inx
        cpx.w #$211e
        bne -

        stz $0000,x                     ; matrix D = 1.0
        sta $0000,x
        stz $0001,x                     ; centre X
        stz $0001,x
        stz $0002,x                     ; centre Y
        stz $0002,x
        stz $0003,x                     ; CGRAM address

        ldx.w #$2123
-       stz $0000,x                     ; window masks and logic
        inx
        cpx.w #$212c
        bne -

        sta $0000,x                     ; main screen: nothing enabled yet
        stz $0001,x                     ; sub screen
        stz $0002,x                     ; window mask, main
        stz $0003,x                     ; window mask, sub

        lda #$30
        sta $2130                       ; colour math off
        stz $2131
        lda #$E0
        sta $2132                       ; fixed colour black
        stz $2133
        stz $4200                       ; NMI, IRQ and auto-joypad all off
        lda #$FF
        sta $4201                       ; I/O port high

        ldx.w #$4202
-       stz $0000,x                     ; multiply/divide, DMA enables, timers
        inx
        cpx.w #$420d
        bne -

        lda #$01
        sta $420d                       ; FastROM
        rts

; ---------------------------------------------------------------
;  Entry point
; ---------------------------------------------------------------
.accu 16
.index 16
.16bit

hx_start:
        sei
        clc
        xce                             ; native mode
        jml hx_fast                     ; re-enter through bank $C0: FastROM speed

hx_fast:
        ; the window register outlives a reset: back to the range's own memory
        sep #$20
.accu 8
        lda #1
        sta.l $003CD0
.accu 16
        rep #$18                        ; binary mode, X/Y 16 bit
        ldx #$1FFF
        txs                             ; stack at $1FFF

        ; DB = $00 so hx_snesinit's absolute writes land on the I/O page.
        ; NOT phk/plb: after the jml above the program bank is $C0, so that
        ; aims the data bank at ROM. Every PPU write then goes nowhere and
        ; the registers keep their power-on values, which showed up on the
        ; cart as a dull, vertically interlaced picture (SETINI and the
        ; colour-math registers never cleared).
.accu 8                                 ; tell wla too, or it sizes the immediate
        lda #$00                        ; A is 8 bits here: rep #$18 left M set
        pha
        plb
.accu 16
        jsr hx_snesinit

        rep #$30                        ; A/X/Y 16 bit

        lda.w #tcc__registers
        tad                             ; direct page = the tcc register page

.IFNDEF HX_CARTRAM
        ; copy initialised globals from ROM to WRAM
        jsr copy_globals
.ENDIF

        ; clear .bss: ALL of slot 2, $7E:2000-$FFFF (about 70 ms). Every C
        ; object has its own .bss section, so SECTIONSTART_/SECTIONEND_.bss
        ; name one of several and cleared a few bytes: the rest kept what
        ; WRAM held ($55 at power-on on the cart). A3 saw its globals read
        ; $5555 and gave the player a junk frame; the command code's own
        ; .bss (pending, sequence, status) was left the same way. Initialised
        ; data is in $7F (globram), so nothing here needs keeping.
        pea $7e7e
        plb
        plb                             ; data bank = $7E
        ldx #$E000
-       dex
        dex
        stz.w $2000, x
        bne -

.IFDEF HX_CARTRAM
        ; cart RAM: DB = its bank from here on (C expects it), the area
        ; cleared (.bss; PSRAM holds whatever it held), then the initialised
        ; globals copied in. 64 KB is about 0.1 s.
        pea (HX_CARTRAM << 8) | HX_CARTRAM
        plb
        plb
        ldx #0
-       stz.w $0000, x
        inx
        inx
        cpx #(HX_CARTRAM_SIZE & $FFFF)
        bne -
        jsr copy_globals
.ENDIF

        ; the stubs memcpy and memmove call
        lda #$0054                      ; mvn + first byte
        sta.b move_insn
        lda #$6000                      ; second byte + rts
        sta.b move_insn + 2
        lda #$0044                      ; mvp + first byte
        sta.b move_backwards_insn
        lda #$6000
        sta.b move_backwards_insn + 2

        stz.b tcc__r0
        stz.b tcc__r1

        jsl hx_init                     ; signature check and command window
        jsl main

        ; main returned: park with interrupts off rather than running into
        ; whatever follows.
        sei
-       wai
        bra -


; copy the initialised globals, glob.data (ROM) to globram.data, byte by
; byte and only as many as there are. The old word loop copied 2 bytes
; even when there were none, and one past an odd count: with cart RAM,
; where globram.data starts where .bss does, that put ROM bytes in the
; first .bss variable after it was cleared (T2's errs read $C208). Last in
; the section: its .accu directives must not change how the code after it
; assembles (hx_snesinit's lda #imm is 8 bit).
copy_globals:
        sep #$20
.accu 8
        ldx #0
        bra ++
-       lda.l SECTIONSTART_glob.data,x
        sta.l SECTIONSTART_globram.data,x
        inx
++      cpx #(SECTIONEND_glob.data-SECTIONSTART_glob.data)
        bcc -
        rep #$20
.accu 16
        rts
.ENDS
