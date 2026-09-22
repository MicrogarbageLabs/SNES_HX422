; ============================================================
;  apu.asm — wake the SNES APU so cartridge audio is heard (T7).
;
;  The console leaves its audio output muted until the APU's DSP is
;  brought up, and that mute takes the cartridge's audio with it. A cart
;  that makes its own sound therefore has to boot the APU even though it
;  wants nothing else from it. HX-421 lost a day to this; the handshake
;  below is its verified routine, ported to wla-65816.
;
;  hx_apu_init uploads a 20-byte SPC-700 program to APU address $0200 and
;  runs it. The program clears the DSP's soft-reset and mute bits, sets
;  both main volumes to maximum, and then loops forever so the SPC keeps
;  running. Nothing else ever talks to the APU.
;
;  The upload follows the IPL ROM's protocol, the same one PVSnesLib's
;  spcBoot uses: wait for $AA/$BB, post the address and $CC, then send
;  each byte with a counter the SPC echoes back.
;
;  Note: LDX and LDY have no long-addressing form on the 65816 (only LDA
;  does), so this sets the data bank to $00 for the duration and uses
;  plain absolute addressing for the APU ports.
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

.DEFINE APUIO0 $002140
.DEFINE APUIO1 $002141
.DEFINE APUIO2 $002142
.DEFINE APUIO3 $002143

.BASE $C0
.SECTION "hx_apu" SEMIFREE ORG ORG_0

; ---------------------------------------------------------------
;  void hx_apu_init(void)
;
;  Blocks until the APU has taken the program. If no APU answers, the
;  waits below never end, so this is called once at start-up and never
;  from anything time-critical.
; ---------------------------------------------------------------
hx_apu_init:
        php
        phb
        sep #$20
.accu 8
        rep #$10
.index 16
        lda #0
        pha
        plb                              ; DB = $00: the APU ports are there

        ; wait for the IPL's ready signal: $2141:$2140 = $BB:$AA
-       ldx APUIO0
        cpx #$BBAA
        bne -
        stx APUIO1                     ; port1 = $AA: a non-zero "kind"
        ldx #$0200
        stx APUIO2                     ; port2/3 = the transfer address
        lda #$CC
        sta APUIO0                     ; port0 = $CC: begin
-       cmp APUIO0                     ; wait for the SPC to echo it
        bne -

        ; first byte: counter 0, data = byte 0, source index 1
        lda.l hx_apu_prog
        xba                              ; B = the data byte
        lda #$00                         ; A = the counter
        ldx #$0001
        bra hx_apu_send

hx_apu_next:
        xba                              ; A = previous data, B = counter
        lda.l hx_apu_prog,x
        inx
        xba                              ; A = counter, B = next data
-       cmp APUIO0                     ; the SPC acks the previous counter
        bne -
        inc a
hx_apu_send:
        rep #$20
.accu 16
        sta APUIO0                     ; port0 = counter, port1 = data
        sep #$20
.accu 8
        cpx #(hx_apu_prog_end - hx_apu_prog)
        bcc hx_apu_next

        ; everything sent: terminate and jump to $0200
-       cmp APUIO0
        bne -
        inc a
        inc a                            ; counter + 2 runs the program
        stz APUIO1                       ; port1 = 0, and A keeps the counter
        ldx #$0200
        stx APUIO2                       ; port2/3 = the entry point
        sta APUIO0                       ; port0 = the terminator
-       cmp APUIO0
        bne -
        stz APUIO0
        plb
        plp
        rtl

; The SPC-700 payload, loaded at $0200 and run there:
;   MOV $F2,#$6C / MOV $F3,#$20   DSP FLG: not muted, not reset, echo off
;   MOV $F2,#$0C / MOV $F3,#$7F   MVOL_L = maximum
;   MOV $F2,#$1C / MOV $F3,#$7F   MVOL_R = maximum
;   BRA *                          stay running
hx_apu_prog:
        .db $8F,$6C,$F2
        .db $8F,$20,$F3
        .db $8F,$0C,$F2
        .db $8F,$7F,$F3
        .db $8F,$1C,$F2
        .db $8F,$7F,$F3
        .db $2F,$FE
hx_apu_prog_end:

.ENDS
