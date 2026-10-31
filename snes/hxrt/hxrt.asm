; ============================================================
;  hxrt.asm — HX-422 runtime, T1 subset.
;
;    hx_init       signature check, run by crt0 before main
;    hx_ping       command-window round trip
;    hx_time_poll  read the clock the ARM publishes once a second
;
;  Calling convention (docs/api.md): each routine has a fast entry
;  taking A/X/Y for asm callers, and a C entry that loads the stack
;  arguments and jumps to it, so the fast entry's rtl returns straight
;  to the C caller.
;
;  Note: stz has no long-addressing form on the 65816, so zero stores
;  through a bank are lda #0 + sta.l.
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

.DEFINE HX_SIG_ADDR   $002800
.DEFINE HX_CMD_ADDR   $002B00
.DEFINE HX_CLOCK_ADDR $002B40
.DEFINE HX_OP_PING    1

.BASE $00
.RAMSECTION ".hxrt_vars" BANK 0 SLOT 1

hx_sig_ok       dsb 1
hx_core_rev     dsb 1
hx_cmd_status   dsb 1
hx_seq          dsb 1
hx_sig          dsb 8
hx_seqsnap      dsb 1

; These nine bytes mirror the published clock block, in the same order,
; so hx_time_poll copies them in one loop.
hx_time_valid   dsb 1
hx_time_year    dsb 2
hx_time_month   dsb 1
hx_time_day     dsb 1
hx_time_wday    dsb 1
hx_time_hour    dsb 1
hx_time_min     dsb 1
hx_time_sec     dsb 1

.ENDS

.BASE $C0
.SECTION "hx_runtime" SEMIFREE ORG ORG_0

; ---------------------------------------------------------------
;  void hx_init(void)
;
;  Reads the eight signature bytes the core serves from fabric, so they
;  are readable whatever PSRAM is doing: 'HX422', 0, rev, $A5.
; ---------------------------------------------------------------
hx_init:
        php
        sep #$30
.accu 8
.index 8
        lda #0
        sta.l hx_sig_ok
        sta.l hx_cmd_status
        ; Start the block from a known state. The menu's own ROM is not an
        ; HX-422 cart, so the firmware writes its hook and cheat bytes over
        ; this window while the menu runs, and whatever is left could
        ; otherwise read as a command. The ARM takes BUSY, not the
        ; sequence, as the doorbell for a release, so restarting the
        ; sequence at 0 is safe.
        sta.l hx_seq
        sta.l HX_CMD_ADDR+0
        sta.l HX_CMD_ADDR+1             ; op: none
        sta.l HX_CMD_ADDR+14            ; sentinel: neither BUSY nor DONE

        ldx #0
-       lda.l HX_SIG_ADDR,x
        sta.l hx_sig,x
        inx
        cpx #8
        bne -

        ldx #0
-       lda.l hx_sig,x
        cmp.l hx_sig_expect,x
        bne +                           ; a mismatch leaves hx_sig_ok at 0
        inx
        cpx #5
        bne -

        lda.l hx_sig+7
        cmp #$A5
        bne +
        lda #1
        sta.l hx_sig_ok
+
        lda.l hx_sig+6
        sta.l hx_core_rev

        plp
        jsl hx_release_init             ; put the release stub in WRAM
        jsl hx_mover_init               ; and the mover's (core rev 0.38)

        ; The ISR block arrived with core rev 0.3 (T4). On an older core
        ; NMI stays off and hx_wait_vblank polls the vblank flag.
        php
        sep #$20
.accu 8
        lda.l hx_sig_ok
        beq +
        lda.l hx_core_rev
        cmp #3
        bcc +
        jsl hx_isr_install              ; handler + vectors in, armed, NMI on
+       plp

        ; The mixer arrived with core rev 0.22. The FPGA keeps its
        ; configuration between ROMs that share a core, so the last ROM's
        ; voices may still be playing: key all sixteen off.
        php
        sep #$20
.accu 8
        lda.l hx_sig_ok
        beq +
        lda.l hx_core_rev
        cmp #22
        bcc +
        lda #$FF
        sta.l $003C97                   ; keyoff mask, low (latched)
        sta.l $003C98                   ; high: applies at the next pass
+       plp

        ; The card starts locked. The firmware sees a new ROM but not RESET,
        ; so a game reset in the middle of a save would otherwise stay unlocked.
        php
        sep #$20
.accu 8
        lda.l hx_sig_ok
        beq +
        jsl hx_sd_lock
+       plp

        ; The test menu (snes/menu): WRAM survives the console's RESET, so a
        ; session there is how a test ROM knows it was run from the menu.
        ; State 1, just started: 2. State 2, so started once already: that
        ; was RESET, back to the menu. State 3 (T4, which tests RESET) gets
        ; one RESET more. With no session, none of this does anything.
.DEFINE HX_MENU_SESSION $7FFFC0
        php
        rep #$30
.accu 16
.index 16
        lda.l HX_MENU_SESSION
        cmp #$4D48                      ; "HM"
        bne hx_menu_none
        lda.l HX_MENU_SESSION+2
        cmp #$4E45                      ; "EN"
        bne hx_menu_none
        lda.l HX_MENU_SESSION+4
        cmp #2
        beq hx_menu_back
        cmp #1
        bne +
        lda #2
        sta.l HX_MENU_SESSION+4
        bra hx_menu_none
+       cmp #3
        bne hx_menu_none
        lda #1
        sta.l HX_MENU_SESSION+4
hx_menu_none:
        plp
        rtl

hx_menu_back:
        lda #0
        sta.l HX_MENU_SESSION+4
        pea $0002                       ; hx_chain(hx_menu_rom, 131072)
        pea $0000
        pea :hx_menu_rom
        pea hx_menu_rom
        jsl hx_chain                    ; doesn't return
-       bra -
.accu 8
.index 8

hx_menu_rom:
        .db "hx422_menu.sfc", 0

hx_sig_expect:
        .db 'H', 'X', '4', '2', '2'

; ---------------------------------------------------------------
;  u16 hx_ping(u16 payload)
;
;  Writes the payload, bumps the sequence byte, and waits for the ARM to
;  echo it into the ack byte. hx_cmd_status: 0 = OK, 1 = timed out,
;  2 = the ARM reported an error.
; ---------------------------------------------------------------
hx_ping:
        lda 4,s                         ; payload
        jml hx_ping_f                   ; its rtl returns to the C caller

.accu 16
.index 16
hx_ping_f:
        php
        rep #$30
.accu 16
.index 16
        sta.l HX_CMD_ADDR+4             ; payload, two bytes

        sep #$20
.accu 8
        lda #0
        sta.l HX_CMD_ADDR+3             ; clear status: the ARM sets it
        lda #HX_OP_PING
        sta.l HX_CMD_ADDR+1
        lda.l hx_seq
        inc a
        sta.l hx_seq
        sta.l HX_CMD_ADDR+0             ; bumping the sequence submits it

        ldy #4                          ; about a second in total
@outer: ldx #0
@wait:  lda.l HX_CMD_ADDR+2             ; ack
        cmp.l hx_seq
        beq @done
        inx
        bne @wait
        dey
        bne @outer

        lda #1                          ; timed out
        sta.l hx_cmd_status
        rep #$30
.accu 16
.index 16
        lda #$FFFF
        sta.b tcc__r0
        plp
        rtl

.accu 8
.index 16
@done:  lda.l HX_CMD_ADDR+3             ; status from the ARM
        beq +
        lda #2
+       sta.l hx_cmd_status
        rep #$30
.accu 16
.index 16
        lda.l HX_CMD_ADDR+6             ; reply, two bytes
        sta.b tcc__r0
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_time_poll(void)
;
;  The ARM bumps the block's sequence byte before and after each update,
;  so an odd value means an update is in flight. Read, copy, read again:
;  if the sequence moved, try once more.
; ---------------------------------------------------------------
hx_time_poll:
        php
        sep #$30
.accu 8
.index 8

        ldy #8                          ; attempts
@try:   lda.l HX_CLOCK_ADDR+0
        bit #$01
        bne @again                      ; odd: the ARM is writing
        sta.l hx_seqsnap

        ldx #0
-       lda.l HX_CLOCK_ADDR+1,x
        sta.l hx_time_valid,x
        inx
        cpx #9
        bne -

        lda.l HX_CLOCK_ADDR+0
        cmp.l hx_seqsnap
        beq @done                       ; unchanged: the copy is consistent
@again: dey
        bne @try
        lda #0
        sta.l hx_time_valid             ; never got a clean read
@done:  plp
        rtl

.ENDS
