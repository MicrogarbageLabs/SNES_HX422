; ============================================================
;  release.asm — the bus release (T2).
;
;  The 65816 hands PSRAM to the FPGA and the ARM for a bounded window:
;
;    1. ROM code fills the command block and bumps the sequence byte.
;    2. It jsl's into a stub that was copied into WRAM at init.
;    3. The stub — now provably off PSRAM — writes BUSY to the sentinel.
;       Only then may the ARM take the bus. Posting BUSY from ROM would
;       race the ARM's SD DMA against the CPU's own last ROM fetches.
;    4. The ARM runs the command, restores the bus, and posts DONE last.
;    5. The stub sees DONE and rtl's back into ROM. The return address is
;       on the stack in WRAM, so returning needs no PSRAM either.
;
;  Two explicit sentinel values: anything that is neither BUSY nor DONE
;  means keep waiting, so open bus or a stale byte can't end a release.
;
;  Interrupts are off for the whole release: until T4 the vectors still
;  point into ROM, which is exactly what isn't there.
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

.DEFINE HX_CMD_ADDR   $002B00
.DEFINE HX_SENTINEL   $002B0E            ; +14
.DEFINE HX_BUSY       $A5
.DEFINE HX_DONE       $5A
.DEFINE HX_OP_LOAD    2

.BASE $00
.RAMSECTION ".hx_release_vars" BANK 0 SLOT 1
hx_stub        dsb 48                    ; the spin stub, copied here at init
hx_rel_timeout dsb 1                     ; 1 = the watchdog fired
hx_nmitimen    dsb 1                     ; $4200 saved across the release
.ENDS

.BASE $C0
.SECTION "hx_release" SEMIFREE ORG ORG_0

; ---------------------------------------------------------------
;  void hx_release_init(void)   — called by hx_init
;
;  Copies the stub into low RAM. It is written position-independently
;  (long addressing and relative branches only), so it runs anywhere.
; ---------------------------------------------------------------
hx_release_init:
        php
        sep #$20
.accu 8
        rep #$10
.index 16
        ldx #0
-       lda.l hx_stub_src,x
        sta.l hx_stub,x
        inx
        cpx #(hx_stub_end - hx_stub_src)
        bne -
        lda #0
        sta.l hx_rel_timeout
        plp
        rtl

; ---------------------------------------------------------------
;  The stub template. Runs from WRAM; touches only the command block
;  (FPGA fabric) and its own stack.
; ---------------------------------------------------------------
.accu 8
.index 16
hx_stub_src:
        sep #$20                         ; A 8 bit
        rep #$10                         ; X/Y 16 bit
        lda #HX_BUSY
        sta.l HX_SENTINEL                ; parked: the ARM may take the bus now

        ldy #40                          ; watchdog, about 13 seconds
-       ldx #0
--      lda.l HX_SENTINEL
        cmp #HX_DONE
        beq +
        dex
        bne --
        dey
        bne -
        lda #1                           ; gave up: the ARM never posted DONE
        sta.l hx_rel_timeout
        rtl
+       lda #0
        sta.l hx_rel_timeout
        rtl
hx_stub_end:

; ---------------------------------------------------------------
;  u16 hx_load(const char *path, hx_addr dst, u32 len)
;
;  Asks the ARM to copy len bytes of a file into PSRAM at dst, inside a
;  release. Returns 0 on success; hx_cmd_status carries the detail.
;    after php: 5,s path low   7,s path bank
;              9,s dst low    11,s dst high
;             13,s len low    15,s len high
; ---------------------------------------------------------------
hx_load:
        php
        rep #$30
.accu 16
.index 16

        ; path -> block +32, NUL terminated, 63 characters at most
        lda 5,s
        sta.b tcc__r9
        lda 7,s
        sta.b tcc__r9h
        ; Y walks the string, X the destination: the 65816 has absolute
        ; long indexed by X only, there is no long,Y form.
        ldy #0
        ldx #0
-       sep #$20
.accu 8
        lda [tcc__r9],y
        sta.l HX_CMD_ADDR+32,x
        beq +
        rep #$20
.accu 16
        iny
        inx
        cpy #63
        bne -
        sep #$20
.accu 8
        lda #0
        sta.l HX_CMD_ADDR+32+63          ; always terminated
+       rep #$30
.accu 16
.index 16

        lda #0
        sta.l HX_CMD_ADDR+4              ; file offset, 32 bits
        sta.l HX_CMD_ADDR+6

        lda 9,s                          ; destination, 24 bits
        sta.l HX_CMD_ADDR+8
        lda 11,s
        sep #$20
.accu 8
        sta.l HX_CMD_ADDR+10
        rep #$20
.accu 16

        lda 13,s                         ; length, 24 bits
        sta.l HX_CMD_ADDR+11
        lda 15,s
        sep #$20
.accu 8
        sta.l HX_CMD_ADDR+13

        lda #0
        sta.l HX_CMD_ADDR+3              ; status: the ARM sets it
        sta.l HX_CMD_ADDR+14             ; sentinel: neither BUSY nor DONE
        lda #HX_OP_LOAD
        sta.l HX_CMD_ADDR+1

        ; interrupts off: the vectors still live in ROM until T4
        sei
        lda.l $004200
        sta.l hx_nmitimen
        lda #0
        sta.l $004200

        lda.l hx_seq                     ; bumping the sequence submits it
        inc a
        sta.l hx_seq
        sta.l HX_CMD_ADDR+0

        jsl hx_stub                      ; parks in WRAM until DONE

        lda.l hx_nmitimen
        sta.l $004200

        lda.l hx_rel_timeout
        beq +
        lda #1                           ; timed out
        bra ++
+       lda.l HX_CMD_ADDR+3              ; status from the ARM
++      sta.l hx_cmd_status
        rep #$30
.accu 16
.index 16
        and #$00FF
        sta.b tcc__r0
        plp
        rtl

.ENDS
