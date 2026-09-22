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
;    5. The stub checks that ROM reads back correctly again, then rtl's
;       back into it. The return address is on the stack in WRAM, so
;       returning needs no PSRAM either.
;
;  Two explicit sentinel values: anything that is neither BUSY nor DONE
;  means keep waiting, so open bus or a stale byte can't end a release.
;
;  IRQs are off for the release. NMI isn't: since T4 its vector and the
;  vblank handler are in the core's ISR block, so vblank keeps running
;  while PSRAM is gone. The handler skips the game's callback, which is
;  ROM code, while hx_in_release is set.
;
;  Bring-up aid: the stub shows its state in the backdrop colour, written
;  to CGRAM in vblank straight from WRAM, so it works while PSRAM is gone.
;    dark blue  parked, waiting for the ARM
;    black      bus back, returned to ROM
;    red        the watchdog fired and ROM still doesn't read back: halted
;    magenta    DONE arrived but ROM still doesn't read back: halted
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

.DEFINE HX_CMD_ADDR   $002B00
.DEFINE HX_SENTINEL   $002B0E            ; +14
.DEFINE HX_BUSY       $A5
.DEFINE HX_DONE       $5A
.DEFINE HX_OP_LOAD    2
.DEFINE HX_OP_RELEASE 3
.DEFINE HX_OP_OPEN    4
.DEFINE HX_OP_READ    5
.DEFINE HX_OP_WRITE   6
.DEFINE HX_OP_CLOSE   7
.DEFINE HX_OP_HOLD    8

.DEFINE COL_PARKED    $5000
.DEFINE COL_BACK      $0000
.DEFINE COL_TIMEOUT   $001F
.DEFINE COL_NOBUS     $7C1F

.BASE $00
.RAMSECTION ".hx_release_vars" BANK 0 SLOT 1
hx_stub        dsb 384                  ; the spin stub, copied here at init
hx_rel_timeout dsb 1                     ; 1 = the watchdog fired
hx_nmitimen    dsb 1                     ; $4200 shadow ($4200 is write-only)
hx_rel_copy    dsb 1                     ; 1 = the stub starts an engine job too (T6)
hx_file_done   dsb 4                     ; bytes the last file op moved
hx_file_size   dsb 4                     ; file size the ARM reported after it
.ENDS

.BASE $C0
.SECTION "hx_release" SEMIFREE ORG ORG_0

; Backdrop colour from X (BGR555), in vblank. A 8 bit, X/Y 16 bit.
; Long addressing only, so it runs from the WRAM copy.
.MACRO STUB_COLOUR
-       lda.l $004212                    ; wait for the start of vblank
        bmi -
-       lda.l $004212
        bpl -
        lda #0
        sta.l $002121                    ; CGRAM address 0: the backdrop
        rep #$20
.accu 16
        txa
        sep #$20
.accu 8
        sta.l $002122
        xba
        sta.l $002122
.ENDM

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
        sta.l hx_nmitimen
        plp
        rtl

; Four bytes the stub reads back to prove PSRAM is the SNES's again.
hx_rom_mark:
        .db "HXOK"

; ---------------------------------------------------------------
;  The stub template. Runs from WRAM; touches only the command block
;  (FPGA fabric), the PPU, and its own stack.
; ---------------------------------------------------------------
.accu 8
.index 16
hx_stub_src:
        sep #$20                         ; A 8 bit
        rep #$10                         ; X/Y 16 bit
        lda #HX_BUSY
        sta.l HX_SENTINEL                ; parked: the ARM may take the bus now

        ; Parked means PSRAM is free, which is also what the audio queue
        ; filler needs (T8). Set here, with the stub provably running from
        ; WRAM, for the same reason BUSY is set here and not in ROM. It is
        ; cleared below before the marker check, which reads PSRAM.
        lda #$01
        sta.l HX_REG_YIELD
        lda #HX_BUSY

        ; T6: with the 65816 parked, it is safe to set the copy engine
        ; going as well, so a copy and the ARM's card read run at the same
        ; time. The engine yields the bus to the SD DMA and retries what
        ; it interrupts; the registers were filled before the release.
        ;
        ; Wait for the ARM to reach stage 3 (seeked, DMA starting) first.
        ; Starting the copy at once instead means it is finished -- about
        ; 5 ms for a full 64 KB -- long before the ARM has even opened the
        ; file, so the two never overlap and the retry path is never
        ; exercised. Measured on the cart: 65,534 accesses, 0 aborts.
        lda.l hx_rel_copy
        beq hx_stub_nocopy
        ldy #24                          ; bounded, ~8 s
hx_stub_cwait:
        ldx #0
hx_stub_cinner:
        lda.l HX_CMD_ADDR+18             ; the ARM's progress byte
        cmp #3
        bcs hx_stub_gocopy
        dex
        bne hx_stub_cinner
        dey
        bne hx_stub_cwait
hx_stub_gocopy:
        lda #1
        sta.l $003C1A                    ; engine: copy, with the DMA running
hx_stub_nocopy:
        ldx #COL_PARKED
        STUB_COLOUR

        ldy #40                          ; watchdog, about 15 seconds
hx_st_outer:
        ldx #0
hx_st_inner:
        lda.l HX_SENTINEL
        cmp #HX_DONE
        beq hx_st_done
        dex
        bne hx_st_inner
        dey
        bne hx_st_outer
        lda #1                           ; gave up: the ARM never posted DONE
        bra hx_st_result
hx_st_done:
        lda #0
hx_st_result:
        sta.l hx_rel_timeout

        ; If the stub started a copy, wait for it here, still parked.
        lda.l hx_rel_copy
        beq hx_st_nowait
        lda #0
        sta.l hx_rel_copy
        ldy #8
hx_st_ewait:
        ldx #0
hx_st_einner:
        lda.l $003C1B
        and #$01
        beq hx_st_nowait
        dex
        bne hx_st_einner
        dey
        bne hx_st_ewait
hx_st_nowait:

        ; The CPU is about to read PSRAM again (the marker below), so the
        ; refill window closes here, before the first such read (T8).
        lda #0
        sta.l HX_REG_YIELD

        ldy #8                           ; now wait for ROM to read back, ~3 s
hx_st_bouter:
        ldx #0
hx_st_binner:
        rep #$20
.accu 16
        lda.l hx_rom_mark
        cmp #$5848                       ; "HX"
        bne hx_st_notyet
        lda.l hx_rom_mark+2
        cmp #$4B4F                       ; "OK"
        beq hx_st_back
hx_st_notyet:
        sep #$20
.accu 8
        dex
        bne hx_st_binner
        dey
        bne hx_st_bouter

        lda.l hx_rel_timeout             ; the bus never came back: halt here,
        beq hx_st_nobus                  ; since returning would run garbage
        ldx #COL_TIMEOUT
        bra hx_st_halt
hx_st_nobus:
        ldx #COL_NOBUS
hx_st_halt:
        STUB_COLOUR
hx_st_forever:
        bra hx_st_forever

.accu 16
hx_st_back:
        sep #$20
.accu 8
        ldx #COL_BACK
        STUB_COLOUR
        rtl
hx_stub_end:

; ---------------------------------------------------------------
;  Runs one release: op in A (8 bit), the rest of the block already
;  filled in. Returns the status in A (8 bit) and hx_cmd_status:
;  1 = timed out, otherwise the ARM's status byte.
; ---------------------------------------------------------------
.accu 8
.index 16
hx_release_run:
        sta.l HX_CMD_ADDR+1
        lda #0
        sta.l HX_CMD_ADDR+3              ; status: the ARM sets it
        sta.l HX_CMD_ADDR+14             ; sentinel: neither BUSY nor DONE
        sta.l HX_CMD_ADDR+18             ; progress: the ARM advances it
        sta.l HX_CMD_ADDR+15             ; bytes done: the ARM counts up
        sta.l HX_CMD_ADDR+16
        sta.l HX_CMD_ADDR+17

        ; IRQs off. NMI stays as it is: once hx_init has armed the ISR
        ; block (T4) the vblank handler runs from fabric through the whole
        ; release. On an older core NMI was never turned on.
        sei
        lda #1
        sta.l hx_in_release              ; no game callback: it's ROM code

        lda.l hx_seq                     ; bumping the sequence submits it
        inc a
        sta.l hx_seq
        sta.l HX_CMD_ADDR+0

        jsl hx_stub                      ; parks in WRAM until DONE

        lda #0
        sta.l hx_in_release

        lda.l hx_rel_timeout
        beq +
        lda #1                           ; timed out
        bra ++
+       lda.l HX_CMD_ADDR+3              ; status from the ARM
++      sta.l hx_cmd_status
        rts

; ---------------------------------------------------------------
;  u16 hx_release_test(void)
;
;  An empty release: the ARM answers BUSY with DONE and touches nothing.
;  Proves the park and the return on their own.
; ---------------------------------------------------------------
hx_release_test:
        php
        sep #$20
.accu 8
        rep #$10
.index 16
        lda #HX_OP_RELEASE
        jsr hx_release_run
        rep #$30
.accu 16
        and #$00FF
        sta.b tcc__r0
        plp
        rtl

; ---------------------------------------------------------------
;  u16 hx_release_hold(u16 ms)
;
;  Bring-up: the ARM keeps the release parked for ms milliseconds (at
;  most 10 s), so a test can watch vblank run from the ISR block.
;    after php: 5,s ms
; ---------------------------------------------------------------
hx_release_hold:
        php
        rep #$30
.accu 16
.index 16
        lda 5,s
        sta.l HX_CMD_ADDR+11             ; length field = milliseconds
        sep #$20
.accu 8
        lda #0
        sta.l HX_CMD_ADDR+13
        lda #HX_OP_HOLD
        jsr hx_release_run
        rep #$30
.accu 16
        and #$00FF
        sta.b tcc__r0
        plp
        rtl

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
        lda 5,s                          ; path
        sta.b tcc__r9
        lda 7,s
        sta.b tcc__r9h
        jsr hx_put_path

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

        lda #HX_OP_LOAD
        jsr hx_file_run
        rep #$30
.accu 16
        and #$00FF
        sta.b tcc__r0
        plp
        rtl

; ---------------------------------------------------------------
;  Copies the path at [tcc__r9] into block +32, NUL terminated,
;  63 characters at most. A/X/Y 16 bit in; X/Y 16 bit out.
; ---------------------------------------------------------------
.accu 16
.index 16
hx_put_path:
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
        rts

; ---------------------------------------------------------------
;  A release for a file op (op in A, 8 bit), then copies the bytes
;  moved and the file size out of the block. Status in A (8 bit).
; ---------------------------------------------------------------
.accu 8
.index 16
hx_file_run:
        jsr hx_release_run
        pha
        ldx #0
-       lda.l HX_CMD_ADDR+15,x           ; bytes done, 24 bits
        sta.l hx_file_done,x
        lda.l HX_CMD_ADDR+24,x           ; file size, 32 bits
        sta.l hx_file_size,x
        inx
        cpx #3
        bne -
        lda #0
        sta.l hx_file_done+3
        lda.l HX_CMD_ADDR+27
        sta.l hx_file_size+3
        pla
        rts

; ---------------------------------------------------------------
;  u16 hx_open(u16 slot, const char *path, u16 mode)
;    after php: 5,s slot   7,s path low   9,s path bank   11,s mode
;  mode: HX_READ 1, HX_WRITE 2, HX_CREATE 4 (create if missing),
;  HX_TRUNC 8 (create or empty). Paths are relative to the ROM's folder.
; ---------------------------------------------------------------
hx_open:
        php
        rep #$30
.accu 16
.index 16
        lda 7,s
        sta.b tcc__r9
        lda 9,s
        sta.b tcc__r9h
        jsr hx_put_path
        sep #$20
.accu 8
        lda 5,s
        sta.l HX_CMD_ADDR+19             ; slot
        lda 11,s
        sta.l HX_CMD_ADDR+20             ; mode
        lda #HX_OP_OPEN
        jsr hx_file_run
        rep #$30
.accu 16
        and #$00FF
        sta.b tcc__r0
        plp
        rtl

; ---------------------------------------------------------------
;  u16 hx_read (u16 slot, u32 offset, u32 dst, u32 len)   file -> PSRAM
;  u16 hx_write(u16 slot, u32 offset, u32 src, u32 len)   PSRAM -> file
;    after php: 5,s slot   7,s offset low   9,s offset high
;              11,s addr low   13,s addr high   15,s len low   17,s len high
; ---------------------------------------------------------------
hx_read:
        php
        sep #$20
.accu 8
        lda #HX_OP_READ
        bra hx_xfer
hx_write:
        php
        sep #$20
.accu 8
        lda #HX_OP_WRITE
hx_xfer:
        sta.l HX_CMD_ADDR+1              ; op, until the release rewrites it
        rep #$30
.accu 16
.index 16
        lda 5,s
        sep #$20
.accu 8
        sta.l HX_CMD_ADDR+19             ; slot
        rep #$20
.accu 16
        lda 7,s                          ; file offset, 32 bits
        sta.l HX_CMD_ADDR+4
        lda 9,s
        sta.l HX_CMD_ADDR+6
        lda 11,s                         ; PSRAM address, 24 bits
        sta.l HX_CMD_ADDR+8
        lda 13,s
        sep #$20
.accu 8
        sta.l HX_CMD_ADDR+10
        rep #$20
.accu 16
        lda 15,s                         ; length, 24 bits
        sta.l HX_CMD_ADDR+11
        lda 17,s
        sep #$20
.accu 8
        sta.l HX_CMD_ADDR+13
        lda.l HX_CMD_ADDR+1
        jsr hx_file_run
        rep #$30
.accu 16
        and #$00FF
        sta.b tcc__r0
        plp
        rtl

; ---------------------------------------------------------------
;  u16 hx_close(u16 slot)      flushes; closing a closed slot is OK
; ---------------------------------------------------------------
hx_close:
        php
        sep #$20
.accu 8
        rep #$10
.index 16
        lda 5,s
        sta.l HX_CMD_ADDR+19
        lda #HX_OP_CLOSE
        jsr hx_file_run
        rep #$30
.accu 16
        and #$00FF
        sta.b tcc__r0
        plp
        rtl

; ---------------------------------------------------------------
;  u32 hx_size(void)   the file size reported by the last file op
; ---------------------------------------------------------------
hx_size:
        php
        rep #$30
.accu 16
        lda.l hx_file_size
        sta.b tcc__r0
        lda.l hx_file_size+2
        sta.b tcc__r1
        plp
        rtl

.ENDS
