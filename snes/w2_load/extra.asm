; ============================================================
;  extra.asm -- W2's routines: a load from the card into PSRAM while a
;  program runs frames from work RAM.
;
;  A load is a release (release.asm): ROM code fills the command, then
;  jumps into a stub in work RAM, which posts BUSY (the ARM may take the
;  PSRAM bus), spins until the ARM posts DONE, checks ROM reads back and
;  returns. The stub does nothing but spin: the game stands still for the
;  load.
;
;  W2 puts a routine of its own where the stub is. It keeps the stub's
;  handshake, but between BUSY and DONE it runs frames as a game in work
;  RAM would (W1's loop): it waits for the vblank's handler (the core's
;  block RAM), waits out the pads' auto-read, reads the pad, writes the
;  PPU (the backdrop, black again: nothing to see), counts the frame. So
;  hx_load itself is unchanged, and so are the core and the firmware.
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

.DEFINE HX_SENTINEL   $002B0E
.DEFINE HX_BUSY       $A5
.DEFINE HX_DONE       $5A
.DEFINE W2_STUB_ROOM  384                ; release.asm: hx_stub dsb 384

.BASE $00
.RAMSECTION ".w2_vars" BANK 0 SLOT 1
w2_frames      dsw 1                     ; the frames run from work RAM during loads
w2_pad         dsw 1                     ; the pad as last read there
.ENDS

.BASE $C0
.SECTION "w2_rt" SEMIFREE ORG ORG_0

; ---------------------------------------------------------------
;  The routine, run from work RAM in the stub's place (long addressing
;  and relative branches only: it is copied). Entered by hx_release_run's
;  jsl with IRQs off and hx_in_release set (the handler stays off PSRAM);
;  it touches work RAM, the PPU, the pads and the command block (fabric).
; ---------------------------------------------------------------
.accu 8
.index 16
w2_src:
        sep #$20
        rep #$10
        lda #HX_BUSY
        sta.l HX_SENTINEL                ; off PSRAM from here: the ARM may take the bus
        ldy #1800                        ; the watchdog: 30 s of frames
w2_frame:
        lda #1
        sta.l hx_waiting                 ; as hx_wait_vblank: the handler clears it
-       lda.l hx_waiting
        bne -
-       lda.l $004212
        and #$01
        bne -                            ; the pads' auto-read done
        lda #0                           ; the PPU written, as a game would: the backdrop, black again
        sta.l $002121
        sta.l $002122
        sta.l $002122
        rep #$20
.accu 16
        lda.l $004218
        sta.l w2_pad
        lda.l w2_frames
        inc a
        sta.l w2_frames
        sep #$20
.accu 8
        lda.l HX_SENTINEL
        cmp #HX_DONE
        beq w2_done
        dey
        bne w2_frame
        lda #1                           ; the ARM never posted DONE
        bra w2_res
w2_done:
        lda #0
w2_res:
        sta.l hx_rel_timeout

        ldy #8                           ; ROM must read back before the return, ~3 s (as the stub)
w2_bo:
        ldx #0
w2_bi:
        rep #$20
.accu 16
        lda.l hx_rom_mark
        cmp #$5848                       ; "HX"
        bne w2_ny
        lda.l hx_rom_mark+2
        cmp #$4B4F                       ; "OK"
        beq w2_back
w2_ny:
        sep #$20
.accu 8
        dex
        bne w2_bi
        dey
        bne w2_bo
        lda #0                           ; the bus never came back: a red backdrop, halted here
        sta.l $002121
        lda #$1F
        sta.l $002122
        lda #0
        sta.l $002122
w2_halt:
        bra w2_halt
.accu 16
w2_back:
        sep #$20
.accu 8
        rtl
w2_src_end:

; ---------------------------------------------------------------
;  u16 w2_install(void)   -- the routine over the release's stub, the
;  counts cleared. Returns its size; nothing is copied if it is past the
;  stub's room.
; ---------------------------------------------------------------
w2_install:
        php
        rep #$30
.accu 16
.index 16
        lda #(w2_src_end - w2_src)
        sta.b tcc__r0
        cmp #(W2_STUB_ROOM + 1)
        bcs w2_inst_out
        lda #0
        sta.l w2_frames
        sta.l w2_pad
        sep #$20
.accu 8
        ldx #0
-       lda.l w2_src,x
        sta.l hx_stub,x
        inx
        cpx #(w2_src_end - w2_src)
        bne -
w2_inst_out:
        plp
        rtl

; ---------------------------------------------------------------
;  void w2_restore(void)   -- the release's own stub back (its template
;  is shorter than the room: what follows it in ROM is copied too, unused)
; ---------------------------------------------------------------
w2_restore:
        php
        sep #$20
.accu 8
        rep #$10
.index 16
        ldx #0
-       lda.l hx_stub_src,x
        sta.l hx_stub,x
        inx
        cpx #W2_STUB_ROOM
        bne -
        plp
        rtl

; ---------------------------------------------------------------
;  u16 w2_page(u16 at, u16 bank, u16 base)   -- 256 bytes at bank:at
;  against (i + base) & $FF, i = 0..255: the bytes that differ
;    after php: 5,s at   7,s bank   9,s base
; ---------------------------------------------------------------
w2_page:
        php
        rep #$30
.accu 16
.index 16
        lda 5,s
        sta.b tcc__r9
        lda 7,s
        sta.b tcc__r9h
        lda 9,s
        sta.b tcc__r10
        lda #0
        sta.b tcc__r0
        ldy #0
        sep #$20
.accu 8
-       tya
        clc
        adc.b tcc__r10
        cmp [tcc__r9],y
        beq +
        rep #$20
.accu 16
        inc.b tcc__r0
        sep #$20
.accu 8
+       iny
        cpy #256
        bne -
        plp
        rtl

.ENDS
