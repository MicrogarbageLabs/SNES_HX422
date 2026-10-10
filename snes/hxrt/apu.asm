; ============================================================
;  apu.asm — wake the SNES APU so cartridge audio is heard (T7).
;
;  The console leaves its audio output muted until the APU's DSP is
;  brought up, and that mute takes the cartridge's audio with it. A cart
;  that makes its own sound therefore has to boot the APU even though it
;  wants nothing else from it. HX-421 lost a day to this; the handshake
;  below is its verified routine, ported to wla-65816.
;
;  hx_apu_init uploads a small SPC-700 program to APU address $0200 and
;  runs it. The program silences the DSP, clears all 128 of its registers
;  -- which come up undefined, and the IPL ROM clears none of them -- then
;  unmutes and sets both main volumes, and loops forever so the SPC keeps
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

; The SPC-700 payload, loaded at $0200 and run there.
;
;  The DSP comes up with 128 undefined registers and the IPL ROM clears
;  none of them, so voices can be keyed on, at random pitches, pointing at
;  a random sample directory, with the noise generator enabled. Setting
;  both main volumes to maximum and lifting the mute -- which is all this
;  used to do -- lets whatever that produces straight out. That is the
;  ticking heard on the cart.
;
;  So: silence first, clear everything, and only then unmute.
;
;   off  bytes       instruction        what for
;   +00  8F 6C F2    MOV $F2,#$6C       DSP address = FLG
;   +03  8F E0 F3    MOV $F3,#$E0       soft reset, mute, echo writes off
;   +06  8F 5C F2    MOV $F2,#$5C       DSP address = KOFF
;   +09  8F FF F3    MOV $F3,#$FF       key every voice off
;   +0C  E8 00       MOV A,#$00
;   +0E  CD 00       MOV X,#$00
;   +10  D8 F2       MOV $F2,X    loop  DSP address = X
;   +12  C8 6C       CMP X,#$6C
;   +14  F0 02       BEQ +2             leave FLG alone: it is holding the
;   +16  C4 F3       MOV $F3,A          mute and the echo-write disable
;   +18  3D          INC X        skip
;   +19  C8 80       CMP X,#$80
;   +1B  D0 F3       BNE loop
;   +1D  8F 6C F2    MOV $F2,#$6C       FLG again
;   +20  8F 20 F3    MOV $F3,#$20       running, not muted, echo writes off
;   +23  8F 0C F2    MOV $F2,#$0C       MVOL_L
;   +26  8F 7F F3    MOV $F3,#$7F
;   +29  8F 1C F2    MOV $F2,#$1C       MVOL_R
;   +2C  8F 7F F3    MOV $F3,#$7F
;  G4 (lean-audio): voice 0 is set up to loop a 220 Hz sine, but NOT keyed
;  on -- every ROM that only wants the APU awake hears nothing. The
;  program then waits for the 65816 to write $77 to $2140 (hx_apu_tone)
;  and keys it on.
;   +2F  8F 5D F2 / 8F 03 F3   DIR = $03: the sample directory at $0300
;   +35  8F 00 F2 / 8F 30 F3   V0 VOL L
;   +3B  8F 01 F2 / 8F 30 F3   V0 VOL R
;   +41  8F 02 F2 / 8F 85 F3   V0 PITCH L  } $0385: 32 samples a cycle at
;   +47  8F 03 F2 / 8F 03 F3   V0 PITCH H  } 32 kHz x 901/4096 = 220 Hz
;   +4D  8F 04 F2 / 8F 00 F3   V0 SRCN = 0 (ADSR1 = 0 from the sweep: GAIN)
;   +53  8F 07 F2 / 8F 7F F3   V0 GAIN = $7F, direct
;   +59  E4 F4       MOV A,$F4    wait  port 0 from the 65816
;   +5B  68 77       CMP A,#$77
;   +5D  D0 FA       BNE wait
;   +5F  8F 4C F2 / 8F 01 F3   KON = voice 0
;   +65  2F FE       BRA *              stay running
;  $0300: the directory (start $0304, loop $0304); $0304: two BRR blocks,
;  one 32-sample sine cycle, range 12, the second marked loop + end.
;
;  The sweep runs upward, so every voice's volume is already zero by the
;  time it reaches KOFF at $5C and releases the key-off. Echo writes stay
;  disabled throughout, because a garbage echo address would otherwise
;  have the DSP writing into APU RAM -- possibly over this program.
hx_apu_prog:
        .db $8F,$6C,$F2
        .db $8F,$E0,$F3
        .db $8F,$5C,$F2
        .db $8F,$FF,$F3
        .db $E8,$00
        .db $CD,$00
        .db $D8,$F2
        .db $C8,$6C
        .db $F0,$02
        .db $C4,$F3
        .db $3D
        .db $C8,$80
        .db $D0,$F3
        .db $8F,$6C,$F2
        .db $8F,$20,$F3
        .db $8F,$0C,$F2
        .db $8F,$7F,$F3
        .db $8F,$1C,$F2
        .db $8F,$7F,$F3
        .db $8F,$5D,$F2, $8F,$03,$F3
        .db $8F,$00,$F2, $8F,$30,$F3
        .db $8F,$01,$F2, $8F,$30,$F3
        .db $8F,$02,$F2, $8F,$85,$F3
        .db $8F,$03,$F2, $8F,$03,$F3
        .db $8F,$04,$F2, $8F,$00,$F3
        .db $8F,$07,$F2, $8F,$7F,$F3
        .db $E4,$F4
        .db $68,$77
        .db $D0,$FA
        .db $8F,$4C,$F2, $8F,$01,$F3
        .db $2F,$FE
        .dsb 153, $00                    ; to $0300
        .db $04,$03, $04,$03             ; directory: sample 0 starts and loops at $0304
        .db $C0,$01,$34,$56,$67,$77,$66,$54,$31
        .db $C3,$0F,$DC,$BA,$A9,$99,$AA,$BC,$DF
hx_apu_prog_end:

; ---------------------------------------------------------------
;  void hx_apu_tone(void)   key on the APU's 220 Hz test tone (G4)
; ---------------------------------------------------------------
hx_apu_tone:
        php
        sep #$20
.accu 8
        lda #$77
        sta.l APUIO0
        plp
        rtl

.ENDS
