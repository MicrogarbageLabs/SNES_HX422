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
;    - if the game is waiting in hx_wait_vblank: DMAs the OAM image to OAM
;      on channel 7 (hx_oam, or the actor engine's after a LATCH OAM once
;      hx_ae_oam(1) has switched it), runs the video queue if one is armed
;      (hx_vq_*, gfx.asm), counts a frame and releases the wait, which then
;      reads the four pads and both mice. Otherwise it counts a lag frame;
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
hx_stage_ready    dsb 1                  ; 1 = upload the staged block at the next vblank
hx_stage_vram     dsw 1                  ; VRAM word address
hx_stage_src      dsw 1                  ; source address, low word
hx_stage_bank     dsb 1                  ; source bank (PSRAM or WRAM; was the staging window)
hx_stage_len      dsw 1                  ; bytes
hx_oam_src        dsw 1                  ; the OAM image's address: hx_oam, or the
hx_oam_bank       dsb 1                  ;   actor engine's window ($32:6000)
hx_ae_latch       dsb 1                  ; 1 = write LATCH OAM before the DMA
hx_vq_go          dsb 1                  ; bit 0 run the queue, bit 1 write the scroll too
hx_vq_opts        dsb 1                  ; what hx_vq_arm will add to bit 0
hx_pal_src        dsw 3                  ; palette changes for bit 3 of hx_vq_go
hx_pal_bank       dsw 3
hx_pal_len        dsw 3
hx_pal_idx        dsw 3                  ; each one's first colour
hx_pal_n          dsw 1                  ; how many, * 2
hx_palette        dsw 256                ; bit 4 of hx_vq_go sends hx_pal_bytes of it
hx_pal_bytes      dsw 1                  ; 24, a zone's liquids, or 512, all of it
hx_ext_top        dsw 1                  ; the handler's first line
hx_ha_budget      dsw 1                  ; what animation may take of a vblank
hx_ext_ch         dsb 1                  ; $420C for hx_vblank_extend: 0, or its channel
hx_ext_tab        dsb 9                  ; its $2100 table
hx_box_en         dsb 1                  ; $420C for the dialogue box: 0, or its channels
hx_box_a1         dsw 5                  ; its 5 HDMA tables: bit 2 of hx_vq_go swaps them in
hx_vq_ready       dsb 1                  ; 1 = the chains are in RAM
hx_vq_o           dsw 3                  ; first used slot of each chain, from hx_vq_code
hx_vq_e_large     dsb 3                  ; where each chain is entered: read with jml [...],
hx_vq_e_col       dsb 3                  ;   so these stay in bank 0
hx_vq_e_small     dsb 3
hx_vq_line        dsw 1                  ; the scanline when the last queue finished
hx_vq_sc_l        dsb 6                  ; BG1H, BG1V, BG2H, BG2V, BG3H, BG3V: low bytes
hx_vq_sc_h        dsb 6                  ;   and high: $210D-$2112 take them in turn
hx_nmi_dp         dsb 64                 ; the callback's direct page (crt0's register page, all 64 bytes: tcc__r*, tcc__a*, tcc__l*)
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
        lda.l $004211                    ; or the IRQ: see hx_vblank_extend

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
        ; Any 24-bit source: since the lean-audio core dropped the staging
        ; window (rev 0.28), that is usually PSRAM -- e.g. the text layer's
        ; shadow tilemap -- so it waits while a release has PSRAM (it stays
        ; armed and goes at the first vblank after). DMA channel 0.
        sep #$20
.accu 8
        lda.l hx_stage_ready
        beq hx_isr_nostage
        lda.l hx_in_release
        bne hx_isr_nostage
        lda #$80
        sta.l $002115                    ; VRAM address increments after $2119
        rep #$20
.accu 16
        lda.l hx_stage_vram
        sta.l $002116
        lda #$1801                       ; A -> B, two registers, to $2118
        sta.l $004300
        lda.l hx_stage_src
        sta.l $004302
        lda.l hx_stage_len
        sta.l $004305
        sep #$20
.accu 8
        lda.l hx_stage_bank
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
        ; ---- OAM: 544 bytes from hx_oam or the actor engine, channel 7 ----
        lda.l hx_ae_latch
        beq +
        lda #$04
        sta.l $003C20                    ; LATCH OAM: the engine's newest image
+       rep #$20
.accu 16
        lda #0
        sta.l $002102                    ; OAM address 0
        lda #$0400
        sta.l $004370                    ; A -> B, one register: $2104
        lda.l hx_oam_src
        sta.l $004372
        lda #544
        sta.l $004375
        sep #$20
.accu 8
        lda.l hx_oam_bank
        sta.l $004374

        lda #$80
        sta.l $00420B

        ; ---- the video queue, armed by the game: DMA channel 0 ----
        ; The chains are in PSRAM (gfx.asm), so like the staged upload this
        ; stays armed through a release. Their slots use D = $4300, DB = 0,
        ; an 8-bit A of 1 and a 16-bit X. The scroll goes after, so a strip
        ; and the scroll that shows it can't be split. D and DB stay changed:
        ; all that's left addresses long, and the exit restores both.
        lda.l hx_vq_go
        beq +
        lda.l hx_in_release
        beq hx_isr_vq_run
+       brl hx_isr_novq
hx_isr_vq_run:
        lda.l hx_vq_go                   ; the palette first: the list can overrun
        and #$10
        beq hx_isr_vq_noliq
        lda #$00
        sta.l $004300
        sta.l $002121
        sta.l $004304
        lda #$22
        sta.l $004301
        rep #$20
.accu 16
        lda #hx_palette
        sta.l $004302
        lda.l hx_pal_bytes
        sta.l $004305
        sep #$20
.accu 8
        lda #$01
        sta.l $00420B
hx_isr_vq_noliq:
        lda #$01
        sta.l $004300                    ; A -> B, two registers
        lda #$18
        sta.l $004301                    ; $2118/$2119
        lda #$80
        sta.l $002115                    ; step a word, after the high byte
        lda #0
        sta.l $004306                    ; length, high byte: the large slots set it
        rep #$20
.accu 16
        lda #$4300
        tcd
        pea $0000
        plb
        plb
        sep #$20
.accu 8
        lda #$01
        phk
        per hx_isr_vq_end - 1            ; the chain's rtl comes back here
        jml [hx_vq_e_large]
hx_isr_vq_end:
        lda.l hx_vq_go
        and #$02
        beq hx_isr_vq_box
        ldx #0
-       lda.l hx_vq_sc_l,x
        sta.l $00210D,x
        lda.l hx_vq_sc_h,x
        sta.l $00210D,x
        inx
        cpx #6
        bne -
hx_isr_vq_box:
        lda.l hx_vq_go                   ; the box's tables, all together
        and #$04
        beq hx_isr_vq_line
        rep #$20
.accu 16
        lda.l hx_box_a1
        sta.l $004322
        lda.l hx_box_a1+2
        sta.l $004332
        lda.l hx_box_a1+4
        sta.l $004342
        lda.l hx_box_a1+6
        sta.l $004352
        lda.l hx_box_a1+8
        sta.l $004362
        sep #$20
.accu 8
        lda.l hx_box_en
        ora.l hx_ext_ch
        sta.l $00420C
hx_isr_vq_line:
        lda.l hx_vq_go                   ; palette changes: channel 0 is free again
        and #$08
        beq hx_isr_vq_nopal
        lda #$00
        sta.l $004300                    ; A -> B, one register
        lda #$22
        sta.l $004301
        ldx #0
-       lda.l hx_pal_idx,x
        sta.l $002121
        lda.l hx_pal_bank,x
        sta.l $004304
        rep #$20
.accu 16
        lda.l hx_pal_src,x
        sta.l $004302
        lda.l hx_pal_len,x
        sta.l $004305
        sep #$20
.accu 8
        lda #$01
        sta.l $00420B
        inx
        inx
        txa
        cmp.l hx_pal_n
        bne -
hx_isr_vq_nopal:
        lda.l $002137                    ; latch the counters ($4201 = $FF)
        lda.l $00213F                    ; and start $213D at its low byte
        lda.l $00213D
        sta.l hx_vq_line
        lda.l $00213D
        and #$01
        sta.l hx_vq_line+1
        lda #0
        sta.l hx_vq_go
hx_isr_novq:

        rep #$20
.accu 16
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
        bne hx_isr_out
        lda.l hx_nmi_cb_on
        beq hx_isr_out
        rep #$30
.accu 16
        lda #hx_nmi_dp
        tcd                              ; its own tcc__r* page
        sep #$20
.accu 8
.IFDEF HX_CARTRAM
        lda #HX_CARTRAM                  ; C expects DB = the cart RAM bank
.ELSE
        lda #$7E
.ENDIF
        pha
        plb                              ; C expects DB = $7E (cart RAM: its bank)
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
        sta.l hx_ae_latch
        sta.l hx_vq_go
        sta.l hx_vq_ready
        sta.l hx_box_en
        sta.l hx_ext_ch
        sta.l hx_fmvbg_on                ; no FMV under a game yet (fmv.asm): a
        sta.l hx_fmvbg_on+1              ; stray $5555 refused every hx_fmv_start
        lda #:hx_oam
        sta.l hx_oam_bank
        rep #$20
.accu 16
        lda #hx_oam
        sta.l hx_oam_src
        lda #225
        sta.l hx_ext_top
        lda #24
        sta.l hx_pal_bytes
        lda #HA_BUDGET
        sta.l hx_ha_budget
        sep #$20
.accu 8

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
        lda.l hx_fmvbg_on
        bne +
        jsr hx_pads_read
+       plp
        rtl
++
-       lda.l $004212                    ; wait out this vblank, then the next
        bmi -
-       lda.l $004212
        bpl -
        plp
        rtl

; ---- the four pads and both mice, after the handler released the wait ----
; On the game's time, so a handler that starts early can't read them before
; they're there. FMV's handlers read them for themselves.
.accu 8
hx_pads_read:
        ; Auto-joypad starts on line 225 and takes 3 lines, wherever the handler
        ; started, so wait for it by the line counter: past 228, or wrapped
        ; because the list ran past vblank.
-       lda.l $002137                    ; latch the counters ($4201 = $FF)
        lda.l $00213F                    ; and start $213D at its low byte
        lda.l $00213D
        xba
        lda.l $00213D
        and #$01
        xba
        rep #$20
.accu 16
        cmp #229
        bcs +
        cmp.l hx_ext_top
        sep #$20
.accu 8
        bcs -
        rep #$20
.accu 16
+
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
+       rts

; ---------------------------------------------------------------
;  void hx_vblank_extend(u16 lines, u16 brightness)
;
;  lines > 0 blanks that many lines at the top and at the bottom of the
;  picture, on HDMA channel 1, and starts the handler at the first blank line
;  by V-IRQ. lines = 0 goes back to NMI and writes brightness to $2100.
;    after php: 5,s lines   7,s brightness
; ---------------------------------------------------------------
hx_vblank_extend:
        php
        sep #$20
.accu 8
        rep #$10
.index 16
        lda #0
        sta.l $004200
        sta.l hx_nmitimen
        lda 5,s
        bne hx_ext_on_
        ; ---- off ----
        lda #0
        sta.l hx_ext_ch
        lda.l hx_box_en
        sta.l $00420C
        lda 7,s
        sta.l $002100
        rep #$20
.accu 16
        lda #225
        sta.l hx_ext_top
        lda #HA_BUDGET
        sta.l hx_ha_budget
        lda #($3000 + hx_isr_irq - hx_isr_src)
        sta.l HX_VEC_ADDR+$0E
        sep #$20
.accu 8
        lda.l $004210
        lda #$81
        sta.l hx_nmitimen
        sta.l $004200
        plp
        rtl
hx_ext_on_:
        sta.l hx_ext_tab                 ; N lines blank, from line 1
        lda 7,s
        sta.l hx_ext_tab+3
        sta.l hx_ext_tab+5
        ora #$80
        sta.l hx_ext_tab+1
        sta.l hx_ext_tab+7
        lda #127
        sta.l hx_ext_tab+2
        lda #1
        sta.l hx_ext_tab+6
        lda #0
        sta.l hx_ext_tab+8
        lda 5,s
        asl a
        eor #$FF
        sec
        adc #97
        sta.l hx_ext_tab+4               ; 97 - 2N, to the last shown line
        lda #225
        sec
        sbc 5,s
        sta.l $004209                    ; the first blank line
        sta.l hx_ext_top
        lda #0
        sta.l hx_ext_top+1
        sta.l $00420A
        sta.l $004310                    ; one register, a line's worth at a time
        sta.l $004311                    ; $2100
        sta.l $004314
        rep #$20
.accu 16
        lda #hx_ext_tab
        sta.l $004312
        lda #$3000                       ; IRQ is the vblank handler now
        sta.l HX_VEC_ADDR+$0E
        sep #$20
.accu 8
        lda 5,s
        cmp #4
        bcc +
        rep #$20
.accu 16
        lda #HA_BUDGET_E
        sta.l hx_ha_budget
        sep #$20
.accu 8
+
        lda #$02
        sta.l hx_ext_ch
        ora.l hx_box_en
        sta.l $00420C
        lda.l $004211
        lda #$21                         ; V-IRQ and auto-joypad
        sta.l hx_nmitimen
        sta.l $004200
        plp
        cli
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
