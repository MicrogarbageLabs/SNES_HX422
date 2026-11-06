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
.DEFINE HX_OP_SDLOCK  19
.DEFINE HX_OP_CORE    20

.DEFINE COL_PARKED    $5000
.DEFINE COL_BACK      $0000
.DEFINE COL_TIMEOUT   $001F
.DEFINE COL_NOBUS     $7C1F

.BASE $00
.RAMSECTION ".hx_release_vars" BANK 0 SLOT 1
hx_stub        dsb 384                  ; the spin stub, copied here at init
hx_rel_timeout dsb 1                     ; 1 = the watchdog fired
hx_rel_show    dsb 1                     ; 1 = paint the backdrop blue while parked (bring-up); 0 by default
hx_nmitimen    dsb 1                     ; $4200 shadow ($4200 is write-only)
hx_file_done   dsb 4                     ; bytes the last file op moved
hx_file_size   dsb 4                     ; file size the ARM reported after it
hx_load_off    dsb 4                     ; hx_load's file offset, used once then 0 (hx_asset_load_at)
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
        sta.l hx_rel_show                ; no parked colour unless a test asks
        sta.l hx_nmitimen
        rep #$20
.accu 16
        lda #0
        sta.l hx_load_off
        sta.l hx_load_off+2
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

        lda.l hx_rel_show                ; the parked colour, if asked for
        beq +
        ldx #COL_PARKED
        STUB_COLOUR
+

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
        lda.l hx_rel_show
        beq +
        ldx #COL_BACK
        STUB_COLOUR
+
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
;  u16 hx_core_run(void)
;
;  Firmware op 20: the ARM reloads the FPGA from the core file named in
;  the block, inside a release. NMI and HDMA go off first and stay off:
;  the vblank handler and the vectors are in the FPGA, which is about to
;  start over (an NMI while it configures would fetch vectors from a bus
;  nothing drives). hx_core_swap (hx_cmd.c) wraps it and runs hx_init.
; ---------------------------------------------------------------
hx_core_run:
        php
        sep #$20
.accu 8
        rep #$10
.index 16
        lda #0
        sta.l $004200                    ; NMI off: its handler is in the FPGA
        sta.l $00420C                    ; HDMA off
        sta.l hx_nmitimen                ; and the shadow says so
        lda #HX_OP_CORE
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
;  release. Returns 0 on success; hx_cmd_status carries the detail. From
;  file offset hx_load_off, which it sets back to 0 (any offset: an
;  unaligned one costs the ARM one partial sector).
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

        lda.l hx_load_off                ; file offset, 32 bits
        sta.l HX_CMD_ADDR+4
        lda.l hx_load_off+2
        sta.l HX_CMD_ADDR+6
        lda #0
        sta.l hx_load_off
        sta.l hx_load_off+2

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
;  u16 hx_sd_unlock(void)   the card may be written, until hx_sd_lock
;  u16 hx_sd_lock(void)     closes what's open for writing, which flushes it;
;                           returns when that's on the card
; ---------------------------------------------------------------
hx_sd_unlock:
        php
        sep #$20
.accu 8
        rep #$10
.index 16
        lda #1
        bra hx_sd_set
hx_sd_lock:
        php
        sep #$20
.accu 8
        rep #$10
.index 16
        lda #0
hx_sd_set:
        sta.l HX_CMD_ADDR+20
        lda #HX_OP_SDLOCK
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

; ---------------------------------------------------------------
;  void hx_chain(const char *path, u32 len)
;
;  Replaces the running ROM with another from its folder and starts it, as
;  a reset would: the test menu's launch. Never returns. A LOAD over the
;  image the CPU came from, so the wait can't be hx_stub: that one proves
;  the bus is back by reading a mark in this ROM, which is then gone, and
;  returns into it. This one goes through the new RESET vector instead,
;  in emulation mode, the state crt0 expects. DONE comes after the ARM has
;  given the bus back. It copies over hx_stub at the last moment, so it
;  costs ROMs that never use it nothing but these bytes.
;
;  A failed load leaves no ROM to go back to: the backdrop shows which
;  (COL_TIMEOUT, no DONE; COL_NOBUS, the ARM's error), and the caller
;  checks the file exists first.
;
;  What a jump doesn't do is reset the APU (see snes/menu/main.c).
;    after php: 5,s path low   7,s path bank   9,s len low   11,s len high
; ---------------------------------------------------------------
.accu 16
.index 16
hx_chain:
        php
        rep #$30
        lda 5,s
        sta.b tcc__r9
        lda 7,s
        sta.b tcc__r9h
        jsr hx_put_path

        lda #0
        sta.l HX_CMD_ADDR+4              ; file offset 0
        sta.l HX_CMD_ADDR+6
        sta.l HX_CMD_ADDR+8              ; destination: PSRAM 0, the image
        lda 9,s                          ; length, 24 bits
        sta.l HX_CMD_ADDR+11
        sep #$20
.accu 8
        lda #0
        sta.l HX_CMD_ADDR+10
        lda 11,s
        sta.l HX_CMD_ADDR+13

        ldx #0
-       lda.l hx_chain_src,x
        sta.l hx_stub,x
        inx
        cpx #(hx_chain_end - hx_chain_src)
        bne -

        lda #HX_OP_LOAD
        jsr hx_release_run               ; jsl hx_stub: it doesn't come back
-       bra -

; Runs from WRAM, in hx_stub: long addressing and relative branches only.
hx_chain_src:
        sep #$20
        rep #$10
        lda #HX_BUSY
        sta.l HX_SENTINEL                ; parked: the ARM may take the bus now

        ldy #40                          ; watchdog, about 15 seconds
hx_ch_outer:
        ldx #0
hx_ch_inner:
        lda.l HX_SENTINEL
        cmp #HX_DONE
        beq hx_ch_done
        dex
        bne hx_ch_inner
        dey
        bne hx_ch_outer
        ldx #COL_TIMEOUT
        bra hx_ch_halt
hx_ch_done:
        lda.l HX_CMD_ADDR+3              ; the ARM's status
        beq hx_ch_go
        ldx #COL_NOBUS
hx_ch_halt:
        STUB_COLOUR
hx_ch_forever:
        bra hx_ch_forever

hx_ch_go:
        lda #0
        sta.l $004200                    ; NMI off: the handler belongs to the old ROM
        sta.l $00420C                    ; HDMA off
        sep #$30
        sec
        xce                              ; emulation mode, as after RESET
        .db $6C, $FC, $FF                ; jmp ($FFFC): read in bank 0, new image
hx_chain_end:

.accu 16
.index 16
.ENDS
