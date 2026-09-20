; ============================================================
;  engine.asm — the copy engine, scratch and staging (T5).
;
;  The engine moves bytes between PSRAM, the 2 KB scratch and the 8 KB
;  staging window, and fills any of them. Its registers are at $3C10.
;
;  While it runs it owns the PSRAM bus, exactly as the SD DMA does. So a
;  job that touches PSRAM is started from a stub in WRAM, the same trick
;  the bus release uses: the 65816 is provably off PSRAM for as long as
;  the engine has it. A job between scratch and staging touches no PSRAM,
;  so it runs straight from ROM.
;
;  Sharing PSRAM with a running 65816 is T6's job.
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

.DEFINE HX_E_SRC      $003C10            ; +0..2 source byte address
.DEFINE HX_E_DST      $003C13            ; +0..2 destination
.DEFINE HX_E_LEN      $003C16            ; +0..1 length in bytes
.DEFINE HX_E_SPACES   $003C18            ; bits 1:0 source, 3:2 destination
.DEFINE HX_E_FILL     $003C19
.DEFINE HX_E_CMD      $003C1A            ; 1 = copy, 2 = fill
.DEFINE HX_E_STATUS   $003C1B            ; bit 0 = busy

.BASE $00
.RAMSECTION ".hx_engine_vars" BANK 0 SLOT 1
hx_eng_stub    dsb 192                   ; start-and-wait, copied here at init
hx_eng_stuck   dsb 1                     ; 1 = a job never reported finished
.ENDS

.BASE $C0
.SECTION "hx_engine_rt" SEMIFREE ORG ORG_0

; ---------------------------------------------------------------
;  The stub. A (8 bit) holds the command. Runs from WRAM, so the
;  engine may take PSRAM the moment it starts.
; ---------------------------------------------------------------
.accu 8
.index 16
hx_eng_stub_src:
        ; Say we got here at all: pure blue. CGRAM only takes during
        ; blanking, so wait for vblank first -- writing it mid-frame
        ; simply does nothing, which cost a cart run to learn.
        pha
-       lda.l $004212
        bmi -
-       lda.l $004212
        bpl -
        lda #0
        sta.l $002121
        lda #$00
        sta.l $002122
        lda #$7C
        sta.l $002122
        pla
        sta.l HX_E_CMD                   ; start it
        ldy #8                           ; watchdog: a full 64 KB job is ~3 ms
hx_eng_outer:
        ldx #0
hx_eng_inner:
        lda.l HX_E_STATUS
        and #$01
        beq hx_eng_done
        dex
        bne hx_eng_inner
        dey
        bne hx_eng_outer

        ; The engine never said it was finished. Returning to ROM now would
        ; run straight into whatever it is doing to the PSRAM bus, so stay
        ; here in WRAM and say so: a pure blue screen, frozen.
        lda #1
        sta.l hx_eng_stuck
-       lda.l $004212                    ; wait for vblank to touch CGRAM
        bmi -
-       lda.l $004212
        bpl -
        lda #0
        sta.l $002121
        lda #$1F
        sta.l $002122
        lda #$7C
        sta.l $002122                    ; magenta: never reported finished
-       bra -

hx_eng_done:
        lda #0
        sta.l hx_eng_stuck

        ; The engine says it has finished. Before returning to ROM, prove
        ; the PSRAM bus really is the SNES's again by reading a known
        ; marker out of it: returning into a bus the engine still holds
        ; means fetching garbage, which looks like a crash with no clue
        ; attached. hx_rom_mark is "HXOK" in ROM (release.asm).
        ldy #16
hx_eng_bouter:
        ldx #0
hx_eng_binner:
        rep #$20
.accu 16
        lda.l hx_rom_mark
        cmp #$5848                       ; "HX"
        bne hx_eng_notyet
        lda.l hx_rom_mark+2
        cmp #$4B4F                       ; "OK"
        beq hx_eng_back
hx_eng_notyet:
        sep #$20
.accu 8
        dex
        bne hx_eng_binner
        dey
        bne hx_eng_bouter

        ; It never came back: say so and stay here rather than run garbage.
-       lda.l $004212
        bmi -
-       lda.l $004212
        bpl -
        lda #0
        sta.l $002121
        lda #$FF
        sta.l $002122
        lda #$7F
        sta.l $002122                    ; white: the bus never came back
-       bra -

.accu 16
hx_eng_back:
        sep #$20
.accu 8
        rtl
hx_eng_stub_end:

; ---------------------------------------------------------------
;  void hx_engine_init(void)   — called by hx_init
; ---------------------------------------------------------------
hx_engine_init:
        php
        sep #$20
.accu 8
        rep #$10
.index 16
        ldx #0
-       lda.l hx_eng_stub_src,x
        sta.l hx_eng_stub,x
        inx
        cpx #(hx_eng_stub_end - hx_eng_stub_src)
        bne -
        plp
        rtl

; ---------------------------------------------------------------
;  Starts the command in A (8 bit) and waits. X/Y 16 bit.
;  Any job touching PSRAM goes through the WRAM stub.
; ---------------------------------------------------------------
hx_engine_run:
        pha
        lda.l HX_E_SPACES
        and #$03
        beq +                            ; source is PSRAM
        lda.l HX_E_SPACES
        and #$0C
        bne ++                           ; neither side is PSRAM
+       pla
        jsl hx_eng_stub                  ; off PSRAM while the engine has it
        rts
++      pla
        sta.l HX_E_CMD
-       lda.l HX_E_STATUS                ; scratch <-> staging only: safe here
        and #$01
        bne -
        rts

; ---------------------------------------------------------------
;  void hx_copy(u16 dst_space, u32 dst, u16 src_space, u32 src, u16 len)
;    after php: 5 dst_space  7 dst low  9 dst high  11 src_space
;              13 src low   15 src high  17 len
;  Spaces: 0 PSRAM, 1 scratch, 2 staging. PSRAM addresses and lengths
;  are rounded down to even; scratch and staging are byte addressed.
; ---------------------------------------------------------------
hx_copy:
        php
        rep #$30
.accu 16
.index 16
        lda 13,s                         ; source
        sta.l HX_E_SRC
        lda 15,s
        sep #$20
.accu 8
        sta.l HX_E_SRC+2
        rep #$20
.accu 16
        lda 7,s                          ; destination
        sta.l HX_E_DST
        lda 9,s
        sep #$20
.accu 8
        sta.l HX_E_DST+2
        rep #$20
.accu 16
        lda 17,s                         ; length
        sta.l HX_E_LEN
        lda 5,s                          ; spaces: destination in bits 3:2
        asl a
        asl a
        ora 11,s
        sep #$20
.accu 8
        sta.l HX_E_SPACES
        lda #1                           ; copy
        jsr hx_engine_run
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_fill(u16 dst_space, u32 dst, u16 value, u16 len)
;    after php: 5 dst_space  7 dst low  9 dst high  11 value  13 len
; ---------------------------------------------------------------
hx_fill:
        php
        rep #$30
.accu 16
.index 16
        lda 7,s
        sta.l HX_E_DST
        lda 9,s
        sep #$20
.accu 8
        sta.l HX_E_DST+2
        rep #$20
.accu 16
        lda 13,s
        sta.l HX_E_LEN
        lda 5,s
        asl a
        asl a                            ; a fill reads nothing, so the
        sep #$20                         ; source space is left at PSRAM
.accu 8
        sta.l HX_E_SPACES
        lda 11,s
        sta.l HX_E_FILL
        lda #2                           ; fill
        jsr hx_engine_run
        plp
        rtl

.ENDS
