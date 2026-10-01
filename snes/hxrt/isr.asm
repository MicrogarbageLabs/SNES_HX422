; ============================================================
;  isr.asm — the vblank handler and the tick counter (T4).
;
;  The handler lives in the core's ISR block, 1 KB of FPGA block RAM at
;  $00:3000-$33FF. hx_isr_install copies it there with the vector table,
;  arms the core's vector intercept, and turns on NMI and auto-joypad.
;  From then on the NMI vector comes from the block whether or not a
;  release is running, so the handler keeps running while PSRAM belongs
;  to the SD DMA or an engine. It never reads PSRAM: its code is in the
;  block and its variables are in WRAM.
;
;  The copied code is position-independent (long addressing, relative
;  branches, PER), so it runs at $3000 though it's assembled into ROM.
;
;  Each vblank:
;    - stores the tick counter in hx_vblank_ticks;
;    - if the game is waiting in hx_wait_vblank: DMAs hx_oam to OAM on
;      channel 7, reads the four pads and both mice, counts a frame and
;      releases the wait. Otherwise it counts a lag frame;
;    - outside a release, calls the game's callback (hx_nmi_set), on its
;      own direct page so the interrupted C code's tcc__r* survive.
;
;  Core registers (hx_sys.v): $3C00 ARMED, $3C01 armed-at-last-reset,
;  $3C08-$3C0F the microsecond counter, latched by reading $3C08.
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

.DEFINE HX_ISR_ADDR   $003000
.DEFINE HX_VEC_ADDR   $0033E0            ; the table, for $FFE0-$FFFF
.DEFINE HX_REG_ARMED  $003C00
.DEFINE HX_REG_RSTARM $003C01
.DEFINE HX_REG_TICKS  $003C08
.DEFINE HX_REG_ECMD   $003C1A            ; bit 2 starts the job walker
.DEFINE HX_REG_ESTAT  $003C1B            ; bit 0 busy, bit 1 walking, bit 2 done
.DEFINE HX_ISR_SIZE   $03E0              ; everything below the table

.BASE $00
.RAMSECTION ".hx_isr_vars" BANK 0 SLOT 1
hx_oam            dsb 544                ; OAM image, uploaded at each waited vblank
hx_frames         dsw 1
hx_lag_frames     dsw 1
hx_pad_held       dsw 4
hx_pad_new        dsw 4
hx_mouse_dx       dsw 2
hx_mouse_dy       dsw 2
hx_mouse_buttons  dsw 2
hx_mouse_present  dsw 2
hx_vblank_ticks   dsb 4
hx_waiting        dsb 1                  ; set by hx_wait_vblank, cleared by the handler
hx_in_release     dsb 1                  ; set by the release: no callback then
hx_nmi_cb_on      dsb 1
hx_nmi_cb         dsb 3                  ; the game's callback, 24 bit
hx_boot_armed     dsb 1                  ; $3C01 as read at hx_init
hx_isr_tmp        dsw 1
hx_tick_gen       dsw 1                  ; bumped each time the handler latches the ticks
hx_yield_us       dsw 1                  ; how long the refill window was open, microseconds
hx_stage_src_low  dsw 1                  ; the staged offset within its own bank
hx_stage_over     dsw 1                  ; staged uploads clamped at a bank edge
hx_audio_us       dsw 1                  ; hold the window open at least this long (0 = don't)
hx_jobs_go        dsb 1                  ; 1 = run the posted job queue at the next vblank
hx_jobs_stuck     dsb 1                  ; a walk never reported done
hx_jobs_us        dsw 1                  ; how long the last walk held the window
hx_stage_ready    dsb 1                  ; 1 = upload the staged block at the next vblank
hx_stage_vram     dsw 1                  ; VRAM word address
hx_stage_src      dsw 1                  ; offset in the staging window
hx_stage_len      dsw 1                  ; bytes
hx_nmi_dp         dsb 64                 ; the callback's direct page (tcc__r* live here)
.ENDS

.BASE $C0
.SECTION "hx_isr" SEMIFREE ORG ORG_0

; ---------------------------------------------------------------
;  The handler template, copied to $00:3000.
; ---------------------------------------------------------------
.accu 16
.index 16
hx_isr_src:
        rep #$30
        pha
        phx
        phy
        phb
        phd
        sep #$20
.accu 8
        lda.l $004210                    ; acknowledge the NMI

        ; ---- open the audio refill window (T8) ----
        ; Everything this handler does from here reads fabric, not PSRAM:
        ; the staged DMA comes from the staging window, OAM from work RAM,
        ; the pads from CPU registers, and the code itself runs from the
        ; ISR block. So PSRAM is free, and the queue filler may use it.
        ; This is the window that keeps audio alive on a frame the game
        ; lagged through and never released on. It is closed again before
        ; the C callback, which does run from PSRAM.
        ;
        ; Inside a release the stub has already opened the window and owns
        ; it, so leave it alone: closing it on the way out would shut the
        ; filler out for the rest of the release.
        lda.l hx_in_release
        bne hx_isr_noyield
        lda #$01
        sta.l HX_REG_YIELD
hx_isr_noyield:

        rep #$20
.accu 16
        lda.l HX_REG_TICKS               ; the low byte's read latches all eight
        sta.l hx_vblank_ticks
        lda.l HX_REG_TICKS+2
        sta.l hx_vblank_ticks+2
        lda.l hx_tick_gen                ; this re-latched the counter: tell
        inc a                            ; any hx_ticks it interrupted to retry
        sta.l hx_tick_gen

        ; ---- the staged upload, if the game armed one ----
        ; Source is the staging window in fabric, never PSRAM, so this
        ; works in the middle of a release. DMA channel 0.
        sep #$20
.accu 8
        lda.l hx_stage_ready
        beq hx_isr_nostage
        lda #$80
        sta.l $002115                    ; VRAM address increments after $2119
        rep #$20
.accu 16
        lda.l hx_stage_vram
        sta.l $002116
        lda #$1801                       ; A -> B, two registers, to $2118
        sta.l $004300
        ; Staging is 16 KB across two banks, 8 KB each, because a DMA cannot
        ; cross a bank boundary. Offset bit 13 picks the bank, so $30 holds
        ; offsets 0-8191 and $31 holds 8192-16383. hx_stage_upload refuses a
        ; length that would cross, so one transfer is always one bank.
        lda.l hx_stage_src
        and #$1FFF
        clc
        adc #$6000                       ; the window's base within its bank
        sta.l $004302
        lda.l hx_stage_len
        sta.l $004305
        lda.l hx_stage_src               ; bank $30 + bit 13 of the offset
        xba
        and #$0020
        lsr a
        lsr a
        lsr a
        lsr a
        lsr a
        clc
        adc #$0030
        sep #$20
.accu 8
        sta.l $004304
        lda #$01
        sta.l $00420B                    ; run channel 0
        lda #0
        sta.l hx_stage_ready
hx_isr_nostage:

        lda.l hx_waiting
        bne hx_isr_frame
        rep #$20
.accu 16
        lda.l hx_lag_frames              ; the game wasn't waiting: a lag frame
        inc a
        sta.l hx_lag_frames
        brl hx_isr_callback

.accu 8
hx_isr_frame:
        ; ---- OAM: 544 bytes from hx_oam, channel 7 ----
        rep #$20
.accu 16
        lda #0
        sta.l $002102                    ; OAM address 0
        lda #$0400
        sta.l $004370                    ; A -> B, one register: $2104
        lda #hx_oam
        sta.l $004372
        lda #544
        sta.l $004375
        sep #$20
.accu 8
        lda #:hx_oam
        sta.l $004374
        lda #$80
        sta.l $00420B

        ; ---- pads: wait for auto-joypad to finish ----
-       lda.l $004212
        lsr a
        bcs -
        rep #$20
.accu 16
        ldx #0
-       lda.l hx_pad_held,x              ; new = held now and not before
        eor #$FFFF
        and.l $004218,x
        sta.l hx_pad_new,x
        lda.l $004218,x
        sta.l hx_pad_held,x
        inx
        inx
        cpx #8
        bne -

        ; ---- mice, port 1 then port 2 ----
        ; Auto-joypad has read a mouse's first 16 bits (buttons and the
        ; signature, low nibble %0001). The next 16 come off $4016/$4017
        ; bit 0, most significant first: the Y byte, then X, each sign
        ; and magnitude (bit 7 set = up/left).
        ldx #0                           ; word index: 0 = port 1, 2 = port 2
hx_isr_mouse:
        lda.l $004218,x                  ; port 1 = $4218, port 2 = $421A
        sta.l hx_isr_tmp
        and #$000F
        cmp #$0001
        beq hx_isr_is_mouse
        lda #0                           ; a pad, or nothing
        sta.l hx_mouse_present,x
        sta.l hx_mouse_dx,x
        sta.l hx_mouse_dy,x
        brl hx_isr_mouse_next

hx_isr_is_mouse:
        lda.l hx_isr_tmp
        sta.l hx_mouse_buttons,x
        lda #1
        sta.l hx_mouse_present,x
        phx
        txa
        lsr a
        tax                              ; X = port: $4016 + port
        lda #0
        sta.l hx_isr_tmp
        ldy #16
hx_isr_bits:
        sep #$20
.accu 8
        lda.l $004016,x
        lsr a                            ; data bit -> carry
        rep #$20
.accu 16
        lda.l hx_isr_tmp
        rol a
        sta.l hx_isr_tmp
        dey
        bne hx_isr_bits
        plx                              ; word index again

        and #$00FF                       ; X byte: sign and magnitude -> s16
        bit #$0080
        beq +
        and #$007F
        eor #$FFFF
        inc a
+       sta.l hx_mouse_dx,x
        lda.l hx_isr_tmp                 ; Y byte
        xba
        and #$00FF
        bit #$0080
        beq +
        and #$007F
        eor #$FFFF
        inc a
+       sta.l hx_mouse_dy,x

hx_isr_mouse_next:
        inx
        inx
        cpx #4
        beq +
        brl hx_isr_mouse
+
        lda.l hx_frames
        inc a
        sta.l hx_frames
        sep #$20
.accu 8
        lda #0
        sta.l hx_waiting                 ; last: releases hx_wait_vblank

.accu 16
hx_isr_callback:
        ; ---- the game's callback: ROM code, so never during a release ----
        sep #$20
.accu 8
        lda.l hx_in_release
        beq +                            ; in a release: the stub owns the window
        brl hx_isr_out
+

        ; ---- run the posted job queue, if the game asked for it ----
        ; Posting a job is writing scratch, which is fabric and safe at any
        ; time. Running one is not: the engine takes the PSRAM bus the way
        ; the SD DMA does, and a 65816 executing from PSRAM while that
        ; happens dies (T6, docs/bringup.md). So the walk goes here, inside
        ; the one window where this handler has already promised the CPU is
        ; off PSRAM and is itself running from the ISR block in fabric.
        ;
        ; The engine and the audio filler share the port through the
        ; arbiter, so a long list spends window the filler would have had.
        ; hx_jobs_us reports how much, which makes that trade measurable
        ; instead of something to guess at.
        lda.l hx_jobs_go
        beq hx_isr_nojobs
        lda #0
        sta.l hx_jobs_go                 ; one walk per post, not one per frame
        lda #$04                         ; bit 2 starts the walker
        sta.l HX_REG_ECMD
        ; Wait for DONE, not for "not busy". Right after the start the
        ; walker has not left idle yet, so a not-busy test passes at once
        ; and the frame carries on over a walk that is still running --
        ; which is exactly how the T9a queue test managed to pass against
        ; a walker that never ran an entry.
hx_isr_jobwait:
        lda.l HX_REG_ESTAT
        and #$04
        bne hx_isr_jobdone
        rep #$20
.accu 16
        lda.l HX_REG_TICKS
        sec
        sbc.l hx_vblank_ticks
        cmp #4000                        ; 4 ms: longer than any sane frame
        sep #$20
.accu 8
        bcc hx_isr_jobwait
        lda #1
        sta.l hx_jobs_stuck              ; never finished: say so, do not hang
hx_isr_jobdone:
        ; The list has run, so it is no longer posted. Without this the
        ; count stays and the next hx_jobs_at_vblank runs the SAME copies
        ; again -- found on the cart, where the T9 ROM checks the queue is
        ; empty afterwards and it was not. The count is the first byte of
        ; scratch, which is fabric and writable from here.
        lda #0
        sta.l $003400
        rep #$20
.accu 16
        lda.l HX_REG_TICKS
        sec
        sbc.l hx_vblank_ticks
        sta.l hx_jobs_us
        sep #$20
.accu 8
hx_isr_nojobs:

        ; ---- hold the window open, if the game asked for it ----
        ; The handler's own work is all the refill window a frame gets when
        ; the game never releases the bus, and that is only as long as the
        ; handler takes. A game that wants more audio bandwidth than that
        ; buys it here, in microseconds of its own CPU time: the spin runs
        ; from the ISR block, so PSRAM stays free throughout.
        rep #$20
.accu 16
        lda.l hx_audio_us
        beq hx_isr_noaudiohold
hx_isr_audiohold:
        lda.l HX_REG_TICKS
        sec
        sbc.l hx_vblank_ticks
        cmp.l hx_audio_us
        bcc hx_isr_audiohold
hx_isr_noaudiohold:
        sep #$20
.accu 8

        lda #0
        sta.l HX_REG_YIELD               ; from here on the CPU uses PSRAM again

        ; How long that window was open, in microseconds. The audio filler
        ; gets exactly this much of PSRAM per frame on a frame the game
        ; never released, so it is the number that decides how many voices
        ; the handler alone can carry.
        rep #$20
.accu 16
        lda.l HX_REG_TICKS               ; re-latches; low 16 bits are enough
        sec
        sbc.l hx_vblank_ticks
        sta.l hx_yield_us
        lda.l hx_tick_gen                ; the latch moved again: say so
        inc a
        sta.l hx_tick_gen
        sep #$20
.accu 8
        lda.l hx_nmi_cb_on
        beq hx_isr_out
        rep #$30
.accu 16
        lda #hx_nmi_dp
        tcd                              ; its own tcc__r* page
        sep #$20
.accu 8
        lda #$7E
        pha
        plb                              ; C expects DB = $7E
        rep #$30
.accu 16
        phk
        per hx_isr_ret - 1               ; rtl returns to hx_isr_ret
        jml [hx_nmi_cb]
hx_isr_ret:

hx_isr_out:
        rep #$30
.accu 16
        pld
        plb
        ply
        plx
        pla
        rti

; IRQ: acknowledge and return. The letterbox IRQs arrive with FMV (T10).
hx_isr_irq:
        pha                              ; same width in and out
        lda.l $004211
        pla
        rti

; COP, BRK, ABORT, and everything in emulation mode
hx_isr_rti:
        rti
hx_isr_end:


; The vector table, copied to $33E0-$33FF (read for $FFE0-$FFFF).
; RESET ($FFFC) is never served from here; its slot is just filler.
hx_vec_src:
        .dw 0, 0                                         ; $FFE0-$FFE3 unused
        .dw ($3000 + hx_isr_rti - hx_isr_src)            ; $FFE4 COP
        .dw ($3000 + hx_isr_rti - hx_isr_src)            ; $FFE6 BRK
        .dw ($3000 + hx_isr_rti - hx_isr_src)            ; $FFE8 ABORT
        .dw $3000                                        ; $FFEA NMI
        .dw 0                                            ; $FFEC unused
        .dw ($3000 + hx_isr_irq - hx_isr_src)            ; $FFEE IRQ
        .dw 0, 0                                         ; $FFF0-$FFF3 unused
        .dw ($3000 + hx_isr_rti - hx_isr_src)            ; $FFF4 emulation COP
        .dw 0                                            ; $FFF6 unused
        .dw ($3000 + hx_isr_rti - hx_isr_src)            ; $FFF8 emulation ABORT
        .dw ($3000 + hx_isr_rti - hx_isr_src)            ; $FFFA emulation NMI
        .dw 0                                            ; $FFFC RESET: never served
        .dw ($3000 + hx_isr_rti - hx_isr_src)            ; $FFFE emulation IRQ/BRK
hx_vec_end:

; ---------------------------------------------------------------
;  void hx_isr_install(void)   — called by hx_init
;
;  Copies the handler and the table into the ISR block, arms the
;  intercept, and turns on NMI and auto-joypad. Does nothing on a core
;  without the block (hx_init checks the revision first).
; ---------------------------------------------------------------
hx_isr_install:
        php
        sep #$20
.accu 8
        rep #$10
.index 16
        lda.l HX_REG_RSTARM              ; was the intercept armed at reset?
        sta.l hx_boot_armed

        lda #0
        sta.l $004200                    ; nothing fires while the block changes
        sta.l HX_REG_ARMED
        sta.l hx_waiting
        sta.l hx_in_release
        sta.l hx_nmi_cb_on
        ; RAM comes up with whatever was in it. A stray 1 here would have
        ; the handler DMA a garbage length from the staging window into
        ; VRAM every single vblank.
        sta.l hx_stage_ready
        ; Same again, and it cost a blank screen: a stray value here holds
        ; the audio refill window open for up to 65 ms of every frame, so
        ; the game never gets the CPU back.
        sta.l hx_audio_us
        sta.l hx_audio_us+1
        sta.l hx_stage_over
        sta.l hx_stage_over+1
        sta.l hx_yield_us
        sta.l hx_yield_us+1
        ; Same reasoning again: a stray 1 in hx_jobs_go would have the
        ; handler walk a job list out of uninitialised scratch on the very
        ; first vblank, running whatever copies that garbage decodes to.
        sta.l hx_jobs_go
        sta.l hx_jobs_stuck
        sta.l hx_jobs_us
        sta.l hx_jobs_us+1

        ldx #0
-       lda.l hx_isr_src,x
        sta.l HX_ISR_ADDR,x
        inx
        cpx #(hx_isr_end - hx_isr_src)
        bne -
        ldx #0
-       lda.l hx_vec_src,x
        sta.l HX_VEC_ADDR,x
        inx
        cpx #32
        bne -

        rep #$20
.accu 16
        lda #0
        ldx #0
-       sta.l hx_frames,x                ; counters, pads and mice
        inx
        inx
        cpx #(hx_vblank_ticks + 4 - hx_frames)
        bne -
        sep #$20
.accu 8
        ; The OAM image goes up at every waited vblank, so it can't start
        ; as whatever was in RAM: park every sprite off the bottom.
        lda #$F0
        ldx #0
-       sta.l hx_oam,x
        inx
        cpx #512
        bne -
        lda #$55                         ; high table: X bit 8 set, small
-       sta.l hx_oam,x
        inx
        cpx #544
        bne -

        lda #1
        sta.l HX_REG_ARMED
        lda.l $004210                    ; drop a stale NMI flag
        lda #$81
        sta.l hx_nmitimen                ; NMI + auto-joypad, from now on
        sta.l $004200
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_wait_vblank(void)
;
;  Marks the game as waiting and spins until the handler has run. It
;  spins rather than wai: an NMI landing between the check and a wai
;  would sleep through a whole extra frame.
; ---------------------------------------------------------------
hx_wait_vblank:
        php
        sep #$20
.accu 8
        lda.l HX_REG_ARMED               ; no handler: fall back to the flag
        beq ++
        lda #1
        sta.l hx_waiting
-       lda.l hx_waiting
        bne -
        plp
        rtl
++
-       lda.l $004212                    ; wait out this vblank, then the next
        bmi -
-       lda.l $004212
        bpl -
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_stage_upload(u16 vram_word, u16 stage_off, u16 len)
;
;  Arms the next vblank to DMA len bytes from the staging window into
;  VRAM. The handler does it whether or not the game is waiting, and
;  whether or not a release is running.
;    after php: 5,s vram word  7,s staging offset  9,s length
; ---------------------------------------------------------------
hx_stage_upload:
        php
        rep #$30
.accu 16
.index 16
        lda 5,s
        sta.l hx_stage_vram
        lda 7,s
        sta.l hx_stage_src
        and #$1FFF
        sta.l hx_stage_src_low
        lda 9,s
        sta.l hx_stage_len

        ; A DMA cannot cross a bank boundary, and staging is two 8 KB banks.
        ; A transfer that would run past the end of its own bank is clamped to
        ; it, and the overflow recorded: silently wrapping to the start of the
        ; same bank would upload the wrong data to VRAM, which is the kind of
        ; fault that looks like a corrupt tile and gets blamed on the tool
        ; that produced it.
        lda.l hx_stage_src
        and #$1FFF
        clc
        adc.l hx_stage_len
        cmp #$2000
        bcc hx_stage_fits
        lda #$2000                       ; clamp to the end of this bank
        sec
        sbc.l hx_stage_src_low
        sta.l hx_stage_len
        lda.l hx_stage_over
        inc a
        sta.l hx_stage_over
hx_stage_fits:
        sep #$20
.accu 8
        lda #1
        sta.l hx_stage_ready             ; last: arms it
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_nmi_set(void (*fn)(void))   NULL turns it off
;    after php: 5,s fn low   7,s fn bank
; ---------------------------------------------------------------
hx_nmi_set:
        php
        sep #$20
.accu 8
        lda #0
        sta.l hx_nmi_cb_on               ; off while the pointer changes
        rep #$20
.accu 16
        lda 5,s
        sta.l hx_nmi_cb
        ora 7,s
        tax                              ; zero iff NULL
        sep #$20
.accu 8
        lda 7,s
        sta.l hx_nmi_cb+2
        cpx #0
        beq +
        lda #1
        sta.l hx_nmi_cb_on
+       plp
        rtl

; ---------------------------------------------------------------
;  u32 hx_ticks(void)                  the counter's low 32 bits, in us
;  void hx_ticks64(u32 *hi, u32 *lo)   all 64 bits
;    after php: 5,s hi low   7,s hi bank   9,s lo low   11,s lo bank
;
;  A read takes several instructions, and the vblank handler latches the
;  counter too. If it ran in between, the later bytes would come from its
;  latch, so both calls retry when hx_tick_gen moved during the read.
; ---------------------------------------------------------------
hx_ticks:
        php
        rep #$30
.accu 16
.index 16
-       lda.l hx_tick_gen
        tax
        lda.l HX_REG_TICKS               ; latches
        sta.b tcc__r0
        lda.l HX_REG_TICKS+2
        sta.b tcc__r1
        txa
        cmp.l hx_tick_gen
        bne -
        plp
        rtl

hx_ticks64:
        php
        rep #$30
.accu 16
.index 16
-       lda.l hx_tick_gen
        pha
        lda.l HX_REG_TICKS               ; latches all eight
        sta.b tcc__r2
        lda.l HX_REG_TICKS+2
        sta.b tcc__r2h
        lda.l HX_REG_TICKS+4
        sta.b tcc__r3
        lda.l HX_REG_TICKS+6
        sta.b tcc__r3h
        pla
        cmp.l hx_tick_gen
        bne -

        lda 9,s                          ; *lo
        sta.b tcc__r9
        lda 11,s
        sta.b tcc__r9h
        ldy #2
        lda.b tcc__r2
        sta [tcc__r9]
        lda.b tcc__r2h
        sta [tcc__r9],y
        lda 5,s                          ; *hi
        sta.b tcc__r9
        lda 7,s
        sta.b tcc__r9h
        lda.b tcc__r3
        sta [tcc__r9]
        lda.b tcc__r3h
        sta [tcc__r9],y
        plp
        rtl

.ENDS
