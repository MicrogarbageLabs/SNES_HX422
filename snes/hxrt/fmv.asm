; ============================================================
;  fmv.asm — the FMV player's frame loop (F2): 240x200 at 20 fps.
;
;  The whole clip is one long release. The loop runs from WRAM ($7F), so
;  PSRAM belongs to the ARM for as long as it plays:
;
;    ARM      keeps a ring of whole records on the second bus (the 512 KB
;             SRAM; core rev 0.32) filled from the card by SD DMA (op 16,
;             FMV), and the soundtrack's stream ring topped up
;    copier   moves one part (8,704 B) of a record from there into the DMA
;             window ($3C15 = 1: its source is the second bus). Not PSRAM:
;             full-rate PSRAM traffic shows on the video (cart, 2026-10-13)
;    65816    DMAs the window into VRAM in each extended vblank, then
;             starts the copy of the next part
;
;  A record is one frame in three parts, one per vblank. Parts 0 and 1
;  fill the hidden buffer's own slots; part 2 is the shared slot, the
;  palette, and the flip. The soundtrack is the clock: frame n flips once
;  the music voice has played n * spf frames, and it is keyed on at the
;  flip of frame 0, so picture and sound start together. A frame is
;  never shown early; if the picture falls two frames behind, two whole
;  records are skipped (two, so the buffers keep alternating).
;
;  The window: the picture is lines 13-212 (VOFS -13). An H+V timer in
;  line 212's hblank marks the start of the force-blanked window, which
;  runs through vblank to line 12's hblank: the unblank waits for it
;  even when the DMA ends sooner, since lines above the picture would
;  show black-tile rows, i.e. the frame's colour 0. The next part's copy
;  starts inside the window too (just after the DMA, which ends by
;  line 2): the copier's PSRAM burst shows as a faint line on the
;  picture, so the unblank comes after it. Nothing vectors: I is set
;  and the loop polls TIMEUP, since it has nothing else to do. NMI is off while it plays.
;
;  DMA channels, all from one trigger:
;    0  VRAM address for the tiles (2 B from fv_vm)
;    1  the third's tiles, $30:6000, 8,000 B to $2118/9
;    2  VRAM address for the hidden map's high bytes (fv_vm+2)
;    3  the high bytes, $31:6000, to $2119 (VMAIN $80)
;    4  CGRAM address 0                       part 2 only
;    5  the palette, 256 B after the high bytes  part 2 only
;  Channels 6-7 are free: OAM, for subtitles.
;
;  The command block while it plays (see the firmware's hx_op_fmv):
;    +15..17  ARM -> SNES: records written
;    +28..29  SNES -> ARM: records consumed
;    +30      SNES -> ARM: stop
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

.DEFINE HX_OP_FMV     16
.DEFINE HX_BUSY       $A5
.DEFINE HX_DONE       $5A
.DEFINE FV_REC_BYTES  26112
.DEFINE FV_PART_BYTES 8704
.DEFINE FV_TILE_BYTES 8000
.DEFINE FV_BOTTOM     212                ; last picture line: blank from 213
.DEFINE FV_TOP        12                 ; unblank in its hblank: line 13 is row 0
.DEFINE FV_HTIME      280                ; in hblank
.DEFINE FB_HIRQ       10                 ; under a game: ~300 dots of entry put it late in the line; then wait for its hblank
.DEFINE FV_K_START    $1000
.DEFINE FV_K_UP       $0800
.DEFINE FV_K_DOWN     $0400

.BASE $00
.RAMSECTION ".hx_fmv_vars" BANK 0 SLOT 1
; ---- set by C (hx_fmv.c) before hx_fmv_run ----
hx_fmv_frames  dsw 1                     ; records in the clip
hx_fmv_spf     dsw 1                     ; audio frames per video frame
hx_fmv_ring    dsb 4                     ; ring base in PSRAM
hx_fmv_nring   dsw 1                     ; ring size, records
hx_fmv_prefill dsw 1                     ; records in the ring before frame 0
hx_fmv_vmt     dsw 6                     ; [parity*3 + part] VRAM word, tiles
hx_fmv_vmm     dsw 6                     ; [parity*3 + part] VRAM word, map bytes
hx_fmv_mlen    dsw 3                     ; [part] map bytes
hx_fmv_flip    dsw 2                     ; [parity] BG1SC low, BG12NBA high
hx_fmv_keys    dsw 1                     ; voices to key on with frame 0
hx_fmv_aud     dsw 1                     ; the soundtrack playing: set by C, Up/Down change it
hx_fmv_naud    dsw 1                     ; soundtracks in the file
hx_fmv_aoff    dsb 32                    ; [track] its file offset (u32)
; ---- results ----
hx_fmv_shown   dsw 1                     ; frames flipped
hx_fmv_skipped dsw 1                     ; records skipped to catch up
hx_fmv_stalls  dsw 1                     ; windows with no part ready
hx_fmv_waits   dsw 1                     ; flip windows held for the audio
hx_fmv_quit    dsw 1                     ; 1 = START ended it
hx_fmv_timeout dsw 1                     ; 1 = the ARM never posted DONE
hx_fmv_endv    dsw 1                     ; latest line a window's DMA ended on (0-212)
hx_fmv_late    dsw 1                     ; windows whose DMA ran past FV_TOP
hx_fmv_cbusy   dsw 1                     ; unblanks with the copy still running
hx_fmv_ublate  dsw 1                     ; unblanks that came after line 12 (top lines black)
hx_fmv_ubmax   dsw 1                     ; the latest line one came on
hx_fmv_stale   dsw 1                     ; windows skipped: the timer flag was stale (a pass overran)
hx_fmv_stalev  dsw 1                     ; the latest line a stale flag was found on
; ---- the loop's own ----
fv_n       dsw 1                         ; record being uploaded
fv_part    dsw 1                         ; its next part, 0-2
fv_slot    dsw 1                         ; its ring slot
fv_rec     dsb 4                         ; its PSRAM address
fv_staged  dsw 1                         ; 1 = its part's copy has been started
fv_arm     dsw 1                         ; channel mask for the next window
fv_fired   dsw 1                         ; 1 = this window's DMA ran
fv_used    dsw 1                         ; records consumed
fv_wr      dsw 1                         ; records the ARM has written
fv_due     dsb 4                         ; audio frame at which fv_n flips
fv_heard   dsb 4                         ; audio frames since key-on
fv_rd      dsb 4                         ; the lane's last 20-bit index
fv_tmp     dsb 4
fv_on      dsw 1                         ; 1 = the soundtrack is keyed on
fv_pad     dsw 1                         ; last pad state
fv_vm      dsw 2                         ; DMA sources: the two VRAM addresses
fv_zero    dsw 1                         ; DMA source: CGRAM address 0
fv_v       dsw 1                         ; V when the DMA ended
fv_wb      dsw 1                         ; the window the next copy fills (0/1)
fv_rb      dsw 1                         ; the window the armed part is in
; ---- the background engine (hx_fmv_start) ----
hx_fmvbg_on    dsw 1                     ; 1 while it runs (hx_fmv_running)
hx_fmv_oamlo   dsw 1                     ; the sprites it uploads a frame (hx_fmv_start): low table bytes
hx_fmv_oamhi   dsw 1                     ;   and high table bytes
fb_phase       dsw 1                     ; the next IRQ: 0 the window (212), 1 the unblank (12)
fb_end         dsw 1                     ; 1 = the clip is over: stop after the unblank
fb_oldirq      dsw 1                     ; the IRQ vector it replaced
fb_jml         dsb 4                     ; what the vector points to: a jml to the handler
.ENDS

.RAMSECTION ".hx_fmv_wram" BANK $7F SLOT 3
hx_fmv_code    dsb 2048                  ; the loop, copied here by hx_fmv_run (~1,580 B: check fv_src_end - fv_src in the .sym)
.ENDS

.RAMSECTION ".hx_fmvbg_wram" BANK $7F SLOT 3
hx_fmvbg_code  dsb 2048                  ; the background engine's IRQ handler, copied here by hx_fmvbg_begin
.ENDS

.BASE $C0
.SECTION "hx_fmv_rt" SEMIFREE ORG ORG_0

; ---------------------------------------------------------------
;  u16 hx_fmv_run(void)
;
;  C has filled hx_fmv_* and the command block (path, offset, ring,
;  record size, ring size, record count). Runs the clip as one release
;  and returns the ARM's status (1 = it never answered).
; ---------------------------------------------------------------
hx_fmv_run:
        php
        sep #$20
.accu 8
        rep #$10
.index 16
        ldx #0
-       lda.l fv_src,x
        sta.l hx_fmv_code,x
        inx
        cpx #(fv_src_end - fv_src)
        bne -

        lda #HX_OP_FMV
        sta.l $002B01
        lda #0
        sta.l $002B03                    ; status: the ARM sets it
        sta.l $002B0E                    ; sentinel: neither BUSY nor DONE
        sta.l $002B12                    ; progress
        sta.l $002B0F                    ; records written
        sta.l $002B10
        sta.l $002B11
        sta.l $002B1C                    ; records consumed
        sta.l $002B1D
        sta.l $002B1E                    ; stop

        sei
        lda #1
        sta.l hx_in_release              ; no game callback: it's ROM code
        lda.l hx_seq
        inc a
        sta.l hx_seq
        sta.l $002B00

        jsl hx_fmv_code                  ; plays the clip from WRAM

        lda #0
        sta.l hx_in_release
        lda.l hx_fmv_timeout
        beq +
        lda #1
        bra ++
+       lda.l $002B03
++      sta.l hx_cmd_status
        rep #$30
.accu 16
        and #$00FF
        sta.b tcc__r0
        plp
        rtl

; ---- advance to the next record (A 16 bit, DB 0): count it consumed
;      and tell the ARM, move the ring slot, and the due time ----
.MACRO FV_ADVANCE
        inc.w fv_n
        inc.w fv_used                    ; the ARM is told at the loop top
        lda.w fv_due
        clc
        adc.w hx_fmv_spf
        sta.w fv_due
        lda.w fv_due+2
        adc #0
        sta.w fv_due+2
        inc.w fv_slot
        lda.w fv_slot
        cmp.w hx_fmv_nring
        bcc _fv_nowrap\@
        stz.w fv_slot
        lda.w hx_fmv_ring
        sta.w fv_rec
        lda.w hx_fmv_ring+2
        sta.w fv_rec+2
        bra _fv_adv\@
_fv_nowrap\@:
        lda.w fv_rec
        clc
        adc #FV_REC_BYTES
        sta.w fv_rec
        lda.w fv_rec+2
        adc #0
        sta.w fv_rec+2
_fv_adv\@:
.ENDM

; ---- end the window (A 8 bit, DB 0): wait for line 12's hblank and
;      unblank. Called once the next part's copy has been started, so
;      the copier's PSRAM burst falls in the blank: while the picture
;      is up it shows as a faint line (seen on the cart) ----
.MACRO FV_UNBLANK
        ; measure (F2): was the picture already due? Lines 13-211 here mean
        ; the work before this unblank ran into the picture, so its top lines
        ; stayed black this frame. (A START quit lands here mid-picture too.)
        lda.w $2137
        lda.w $213F
        lda.w $213D
        xba
        lda.w $213D
        and #$01
        bne _fv_ub_ok\@                  ; 256-261: vblank
        xba
        cmp #FV_TOP+1
        bcc _fv_ub_ok\@                  ; in time
        cmp #FV_BOTTOM
        bcs _fv_ub_ok\@                  ; 212-255: the bottom band
        rep #$20
        and #$00FF
        cmp.w hx_fmv_ubmax
        bcc _fv_ub_nm\@
        sta.w hx_fmv_ubmax
_fv_ub_nm\@:
        inc.w hx_fmv_ublate
        sep #$20
_fv_ub_ok\@:
_fv_ub_v\@:
        lda.w $2137                      ; latch the counters ($4201 = $FF)
        lda.w $213F                      ; reset the read flip-flops
        lda.w $213D                      ; V, low
        xba
        lda.w $213D                      ; V, bit 8
        and #$01
        bne _fv_ub_v\@                   ; 256-261: vblank
        xba
        cmp #FV_TOP
        bcc _fv_ub_v\@                   ; 0-11: above the picture
        cmp #FV_BOTTOM
        bcs _fv_ub_v\@                   ; 212-255: below it, or vblank
_fv_ub_h1\@:
        bit.w $4212                      ; out of any hblank we are in...
        bvs _fv_ub_h1\@
_fv_ub_h2\@:
        bit.w $4212                      ; ...and into the next, or the rest
        bvc _fv_ub_h2\@                  ; of the line shows garbage
        lda.w $3C13                      ; is the copy still running?
        lsr a
        bcc _fv_ub_go\@
        rep #$20
        inc.w hx_fmv_cbusy
        sep #$20
_fv_ub_go\@:
        lda #$0F
        sta.w $2100
.ENDM

; ---------------------------------------------------------------
;  The loop. Position-independent: relative branches and fixed
;  variables only, since it runs from the WRAM copy. DB = 0 inside, so
;  the registers, the command block and the variables are absolute.
; ---------------------------------------------------------------
.accu 8
.index 16
fv_src:
        phb
        lda #0
        pha
        plb
        lda #HX_BUSY
        sta.w $2B0E                      ; parked: the ARM may take the bus
        lda #1
        sta.w $3C15                      ; the copier reads the second bus

        rep #$20
.accu 16
        stz.w fv_n
        stz.w fv_part
        stz.w fv_slot
        stz.w fv_staged
        stz.w fv_arm
        stz.w fv_fired
        stz.w fv_used
        stz.w fv_wr
        stz.w fv_on
        stz.w fv_due
        stz.w fv_due+2
        stz.w fv_heard
        stz.w fv_heard+2
        stz.w fv_rd
        stz.w fv_rd+2
        stz.w fv_zero
        stz.w fv_wb
        stz.w fv_rb
        stz.w hx_fmv_shown
        stz.w hx_fmv_skipped
        stz.w hx_fmv_stalls
        stz.w hx_fmv_waits
        stz.w hx_fmv_quit
        stz.w hx_fmv_timeout
        stz.w hx_fmv_endv
        stz.w hx_fmv_late
        stz.w hx_fmv_cbusy
        stz.w hx_fmv_ublate
        stz.w hx_fmv_ubmax
        stz.w hx_fmv_stale
        stz.w hx_fmv_stalev
        lda.w hx_fmv_ring
        sta.w fv_rec
        lda.w hx_fmv_ring+2
        sta.w fv_rec+2
        lda #$FFFF
        sta.w fv_pad                     ; a button held at the start isn't a press
        sep #$20
.accu 8

        ; the channels' fixed fields
        lda #$01                         ; 0: two registers, $2116/7
        sta.w $4300
        lda #$16
        sta.w $4301
        stz.w $4304
        lda #$01                         ; 1: tiles to $2118/9
        sta.w $4310
        lda #$18
        sta.w $4311
        lda #$30
        sta.w $4314
        lda #$01                         ; 2: $2116/7
        sta.w $4320
        lda #$16
        sta.w $4321
        stz.w $4324
        stz.w $4330                      ; 3: one register, $2119
        lda #$19
        sta.w $4331
        lda #$31
        sta.w $4334
        stz.w $4340                      ; 4: $2121
        lda #$21
        sta.w $4341
        stz.w $4344
        stz.w $4350                      ; 5: $2122
        lda #$22
        sta.w $4351
        lda #$31
        sta.w $4354
        lda #$80
        sta.w $2115                      ; VRAM +1 after $2119
        stz.w $420C                      ; no HDMA

        lda #<FV_HTIME
        sta.w $4207
        lda #>FV_HTIME
        sta.w $4208
        lda #FV_BOTTOM
        sta.w $4209
        stz.w $420A
        lda #$31                         ; H+V timer, auto-joypad, no NMI
        sta.w $4200
        lda.w $4211                      ; drop anything pending

; ===================== one pass per frame =====================
fv_loop:
-       lda.w $4211                      ; line 212, in hblank
        bpl -
        ; A stale flag: the last pass ran past line 212, so the flag was
        ; already set when it got back here. Opening the window now would
        ; blank the picture partway down and the DMA would end inside the
        ; next one (seen on the cart: windows ending at line 66). Only lines
        ; 212-261 are in time; anything else is stale: count it, and wait
        ; for the next 212.
        lda.w $2137
        lda.w $213F
        lda.w $213D
        xba
        lda.w $213D
        and #$01
        bne fv_open                      ; 256-261: vblank, in time
        xba
        cmp #FV_BOTTOM
        bcs fv_open                      ; 212-255: in time
        rep #$20
        and #$00FF
        cmp.w hx_fmv_stalev
        bcc +
        sta.w hx_fmv_stalev
+       inc.w hx_fmv_stale
        sep #$20
        bra fv_loop
fv_open:
        lda #$80
        sta.w $2100                      ; the window opens: force blank
        lda.w $4211                      ; ack TIMEUP again: the flag stays raised a
                                         ; few cycles after it fires, so the poll's
                                         ; read can clear it just before it's set
                                         ; again (STALE 00B1 at line 14 on the cart)
        rep #$20                         ; now tell the ARM what has been
.accu 16                                 ; consumed: it starts the next
        lda.w fv_used                    ; record's SD read into PSRAM at
        sta.w $2B1C                      ; once, and that burst shows on
        sep #$20                         ; the picture (seen on the cart),
.accu 8                                  ; so it goes in the blank too
        lda.w fv_arm
        beq fv_unblank
        lda.w $3C13                      ; the copy must be done (it takes
        lsr a                            ; ~0.5 ms, a frame ago); if not,
        bcs fv_late                      ; this part waits a window
        lda.w fv_rb
        sta.w $3C16                      ; read the window its copy filled
        lda.w fv_arm
        sta.w $420B                      ; the CPU halts for the DMA
        lda #1
        sta.w fv_fired
        lda.w fv_part
        cmp #2
        bne fv_unblank
        rep #$30                         ; part 2: the flip
.accu 16
        lda.w fv_n
        and #$0001
        asl a
        tax
        sep #$20
.accu 8
        lda.w hx_fmv_flip,x
        sta.w $2107                      ; BG1SC: the hidden map
        lda.w hx_fmv_flip+1,x
        sta.w $210B                      ; BG12NBA: the hidden tiles
        bra fv_unblank
fv_late:
        rep #$20
.accu 16
        inc.w hx_fmv_stalls
        sep #$20
.accu 8
fv_unblank:
        lda.w fv_fired                   ; where did the DMA end? lines
        beq fv_unb_ok                    ; 213-261 are vblank: in time
        lda.w $2137
        lda.w $213F
        lda.w $213D
        sta.w fv_v
        lda.w $213D
        and #$01
        sta.w fv_v+1
        rep #$20
.accu 16
        lda.w fv_v
        cmp #FV_BOTTOM+1
        bcs fv_unb_ok
        cmp.w hx_fmv_endv
        bcc +
        sta.w hx_fmv_endv
+       cmp #FV_TOP+1
        bcc fv_unb_ok
        inc.w hx_fmv_late
fv_unb_ok:
        sep #$20
.accu 8
        ; ---- the window's part is in VRAM: move on (still blanked) ----
        rep #$20
.accu 16
        lda.w fv_fired
        bne +
        brl fv_after
+
        stz.w fv_fired
        stz.w fv_arm
        stz.w fv_staged
        lda.w fv_part
        cmp #2
        beq fv_flipped
        inc.w fv_part
        bra fv_after
fv_flipped:
        stz.w fv_part
        inc.w hx_fmv_shown
        lda.w fv_on
        bne +
        sep #$20                         ; frame 0 is up: the sound starts
.accu 8                                  ; with it, and its index from 0
        lda.w hx_fmv_keys
        sta.w $3C95
        lda.w hx_fmv_keys+1
        sta.w $3C96
        rep #$20
.accu 16
        lda #2                           ; 2: keyed on this pass
        sta.w fv_on
+       FV_ADVANCE
fv_after:

        ; ---- the clock: frames the music voice has played ----
        lda.w fv_on
        bne +
        brl fv_noclock
+       cmp #2                           ; the key-on pass: leave the index
        bne fv_clock                     ; until the mixer has restarted it
        lda #1
        sta.w fv_on
        brl fv_noclock
fv_clock:
        sep #$20
.accu 8
        lda.w $3CA3                      ; low byte first: it latches
        sta.w fv_tmp
        lda.w $3CA4
        sta.w fv_tmp+1
        lda.w $3CA5
        and #$0F
        sta.w fv_tmp+2
        stz.w fv_tmp+3
        rep #$20
.accu 16
        lda.w fv_tmp                     ; heard += (index - last) mod 2^20
        sec
        sbc.w fv_rd
        tax
        lda.w fv_tmp+2
        sbc.w fv_rd+2
        and #$000F
        tay
        txa
        clc
        adc.w fv_heard
        sta.w fv_heard
        tya
        adc.w fv_heard+2
        sta.w fv_heard+2
        lda.w fv_tmp
        sta.w fv_rd
        lda.w fv_tmp+2
        sta.w fv_rd+2

        ; ---- two frames behind at the start of a record: skip two ----
        lda.w fv_part
        ora.w fv_staged
        bne fv_noskip
        lda.w hx_fmv_spf
        asl a
        clc
        adc.w fv_due
        sta.w fv_tmp
        lda.w fv_due+2
        adc #0
        sta.w fv_tmp+2                   ; tmp = due + 2 frames
        lda.w fv_heard+2
        cmp.w fv_tmp+2
        bcc fv_noskip
        bne fv_skip
        lda.w fv_heard
        cmp.w fv_tmp
        bcs fv_skip
fv_noskip:
        brl fv_noclock
fv_skip:
        FV_ADVANCE
        FV_ADVANCE
        inc.w hx_fmv_skipped
        inc.w hx_fmv_skipped
fv_noclock:

        ; ---- finished, or the ARM gave up ----
        lda.w fv_n
        cmp.w hx_fmv_frames
        bcc +
        brl fv_end
+       sep #$20
.accu 8
        lda.w $2B0E
        cmp #HX_DONE
        bne +
        brl fv_end
+       rep #$20
.accu 16

        ; ---- records written: two equal reads (the ARM writes bytes) ----
-       lda.w $2B0F
        cmp.w $2B0F
        bne -
        sta.w fv_wr

        ; ---- stage the next part ----
        lda.w fv_staged
        beq +
        brl fv_arming
+
        lda.w fv_wr
        sec
        sbc.w fv_n
        beq fv_nodata                    ; not in the ring yet
        bmi fv_nodata
        lda.w fv_rec                     ; source = record + part * 8,704
        sta.w fv_tmp
        lda.w fv_rec+2
        sta.w fv_tmp+2
        ldx.w fv_part
        beq +
-       lda.w fv_tmp
        clc
        adc #FV_PART_BYTES
        sta.w fv_tmp
        lda.w fv_tmp+2
        adc #0
        sta.w fv_tmp+2
        dex
        bne -
+       lda.w fv_wb                      ; ping-pong (rev 0.33): fill the
        sta.w fv_rb                      ; window the last DMA didn't read
        asl a
        ora #$0001                       ; and the source is the second bus
        sep #$20
.accu 8
        sta.w $3C15
        rep #$20
.accu 16
        lda.w fv_wb
        eor #$0001
        sta.w fv_wb
        lda.w fv_tmp
        sta.w $3C10                      ; source low, middle
        sep #$20
.accu 8
        lda.w fv_tmp+2
        sta.w $3C12                      ; high: the copy starts
        rep #$20
.accu 16
        lda #1
        sta.w fv_staged
        bra fv_arming
fv_nodata:
        inc.w hx_fmv_stalls
        sep #$20
.accu 8
        FV_UNBLANK
        brl fv_pad_read                  ; (fv_pad_read starts 8 bit)
.accu 16

        ; ---- arm the next window ----
fv_arming:
        sep #$20
.accu 8
        FV_UNBLANK
        rep #$20
.accu 16
        lda.w fv_arm
        beq +
        brl fv_pad_read                  ; already armed (a late copy)
+       lda.w fv_part
        cmp #2
        bne fv_go
        lda.w fv_on                      ; the flip: is its frame due?
        bne fv_due_chk
        lda.w fv_wr                      ; frame 0: wait for the ring to fill
        cmp.w hx_fmv_prefill
        bcs fv_go
        bra fv_hold
fv_due_chk:
        lda.w fv_heard+2
        cmp.w fv_due+2
        bcc fv_hold
        bne fv_go
        lda.w fv_heard
        cmp.w fv_due
        bcs fv_go
fv_hold:
        inc.w hx_fmv_waits
        brl fv_pad_read
fv_go:
        lda.w fv_n                       ; X = (parity * 3 + part) * 2
        and #$0001
        sta.w fv_tmp
        asl a
        clc
        adc.w fv_tmp
        clc
        adc.w fv_part
        asl a
        tax
        lda.w hx_fmv_vmt,x
        sta.w fv_vm
        lda.w hx_fmv_vmm,x
        sta.w fv_vm+2
        lda.w fv_part
        asl a
        tay                              ; Y = part * 2
        lda #fv_vm
        sta.w $4302
        lda #2
        sta.w $4305
        lda #$6000
        sta.w $4312
        lda #FV_TILE_BYTES
        sta.w $4315
        lda #fv_vm+2
        sta.w $4322
        lda #2
        sta.w $4325
        lda #$6000
        sta.w $4332
        lda.w hx_fmv_mlen,y
        sta.w $4335
        lda.w fv_part
        cmp #2
        beq +
        lda #$0F
        sta.w fv_arm
        bra fv_pad_read
+       lda #fv_zero
        sta.w $4342
        lda #1
        sta.w $4345
        lda.w hx_fmv_mlen+4              ; the palette follows the map bytes
        clc
        adc #$6000
        sta.w $4352
        lda #256
        sta.w $4355
        lda #$3F
        sta.w fv_arm

        ; ---- START ends it ----
fv_pad_read:
        sep #$20
.accu 8
-       lda.w $4212                      ; auto-read finished long ago; to be sure
        lsr a
        bcs -
        rep #$20
.accu 16
        lda.w $4218
        tax
        lda.w fv_pad
        eor #$FFFF
        stx.w fv_pad
        and.w fv_pad                     ; newly pressed
        sta.w fv_tmp                     ; (free here)
        and #FV_K_START
        beq +
        brl fv_quit
+
        ; ---- Up / Down: the soundtrack, on the fly (a game's language) ----
        lda.w hx_fmv_naud
        cmp #2
        bcc fv_pad_done
        lda.w fv_tmp
        and #FV_K_UP
        beq +
        lda.w hx_fmv_aud
        inc a
        cmp.w hx_fmv_naud
        bcc fv_aud_set
        lda #0
        bra fv_aud_set
+       lda.w fv_tmp
        and #FV_K_DOWN
        beq fv_pad_done
        lda.w hx_fmv_aud
        bne +
        lda.w hx_fmv_naud
+       dec a
fv_aud_set:
        sta.w hx_fmv_aud
        asl a
        asl a
        tax
        lda.w hx_fmv_aoff,x              ; its file offset -> +4..7
        sta.w $2B04
        lda.w hx_fmv_aoff+2,x
        sta.w $2B06
        sep #$20
.accu 8
        lda.w $2B15
        inc a
        sta.w $2B15                      ; +21 bumped: the ARM moves the soundtrack
        rep #$20
.accu 16
fv_pad_done:
        sep #$20
.accu 8
        brl fv_loop
.accu 16
fv_quit:
        lda #1
        sta.w hx_fmv_quit

; ===================== the end =====================
fv_end:
        sep #$20
.accu 8
        rep #$20                         ; at the picture's bottom (a START
.accu 16                                 ; quit lands mid-picture: blanked
        lda #FV_HTIME                    ; there, it tore)
        sta.w $4207
        lda #FV_BOTTOM
        sta.w $4209
        sep #$20
.accu 8
        lda.w $4211
        lda.w $4211
-       lda.w $4211
        bpl -
        lda #$80                         ; left blanked: the letterbox lines,
        sta.w $2100                      ; no longer blanked a frame, showed garbage
        lda #1
        sta.w $2B1E                      ; stop: the ARM finishes its record
-       lda.w $3C13                      ; let a copy running finish
        lsr a
        bcs -
        stz.w $3C15                      ; the copier's source: PSRAM again
        stz.w $3C16                      ; and window 0 for everyone
        ldy #40                          ; ~15 s for DONE
fv_d_outer:
        ldx #0
fv_d_inner:
        lda.w $2B0E
        cmp #HX_DONE
        beq fv_d_done
        dex
        bne fv_d_inner
        dey
        bne fv_d_outer
        lda #1
        sta.w hx_fmv_timeout
fv_d_done:
        lda.w hx_nmitimen                ; interrupts as they were
        sta.w $4200
        lda.w $4211

        ldy #8                           ; PSRAM must read back before we
fv_b_outer:                              ; return into it
        ldx #0
fv_b_inner:
        rep #$20
.accu 16
        lda.l hx_rom_mark
        cmp #$5848                       ; "HX"
        bne fv_b_not
        lda.l hx_rom_mark+2
        cmp #$4B4F                       ; "OK"
        beq fv_b_back
fv_b_not:
        sep #$20
.accu 8
        dex
        bne fv_b_inner
        dey
        bne fv_b_outer
fv_b_halt:
        bra fv_b_halt                    ; returning would run garbage
.accu 16
fv_b_back:
        sep #$20
.accu 8
        plb
        rtl
fv_src_end:

; ===================================================================
;  The background engine: the 200 mode playing UNDER a game
;  (hx_fmv_start). The loop's work above, split over two H+V-timer IRQs;
;  between them the game runs from PSRAM, and the ARM fills the ring in
;  the background (op 18) through its own mailbox at $2BC0:
;
;    IRQ A, line 212's hblank  force blank; the window's burst and the
;        flip; then what the vblank handler would do (NMI is off while a
;        clip plays): OAM from hx_oam, the pads, the frame count and
;        hx_wait_vblank's release, the tick latch; then the bookkeeping
;        and the next part's copy
;    IRQ B, line 12's hblank   unblank; arm the next window's DMA
;
;  The game gets lines 13-212. Its rules while a clip runs: no sei for
;  long (IRQ A late = the picture blanked late; a pass that misses line
;  212 is counted in hx_fmv_stale and tried again next frame); no DMA on
;  channels 0-5 or 7; no VRAM, CGRAM or BG registers; sprites through
;  hx_oam, their tiles at VRAM $6000-$7FFF and palettes 8-15 put there
;  before the start; no releases (no asset loads). Mice aren't read.
;
;  The handler is reached through fb_jml, a JML in bank-0 RAM, which the
;  native IRQ vector in the core's vector block points to while it runs.
; ===================================================================
.DEFINE FB_MBOX   $2BC0                  ; +0 used, +12 written, +15 ARM state
.DEFINE FB_VEC    $0033EE                ; the native IRQ vector ($FFEE), in the vector block
.DEFINE FB_TICKS  $003C08

; ---- set the H+V timer to (line, H) and drop a stale flag (A 8 bit) ----
.MACRO FB_TIMER
        rep #$20
.accu 16
        lda #\2
        sta.w $4207
        lda #\1
        sta.w $4209
        sep #$20
.accu 8
        lda.w $4211
.ENDM

; ---------------------------------------------------------------
;  void hx_fmvbg_begin(void)
;
;  C (hx_fmv_start) has filled hx_fmv_* as for the loop, set the PPU up
;  and started op 18. Copies the handler to WRAM, starts the loop's
;  state, points the IRQ vector at it, and turns the timer on.
; ---------------------------------------------------------------
.accu 16
.index 16
hx_fmvbg_begin:
        php
        sep #$20
.accu 8
        rep #$10
.index 16
        ldx #0
-       lda.l fb_src,x
        sta.l hx_fmvbg_code,x
        inx
        cpx #(fb_src_end - fb_src)
        bne -
        sei
        phb
        lda #0
        pha
        plb
        rep #$20
.accu 16
        stz.w fv_n
        stz.w fv_part
        stz.w fv_slot
        stz.w fv_staged
        stz.w fv_arm
        stz.w fv_fired
        stz.w fv_used
        stz.w fv_wr
        stz.w fv_on
        stz.w fv_due
        stz.w fv_due+2
        stz.w fv_heard
        stz.w fv_heard+2
        stz.w fv_rd
        stz.w fv_rd+2
        stz.w fv_zero
        stz.w fv_wb
        stz.w fv_rb
        stz.w hx_fmv_shown
        stz.w hx_fmv_skipped
        stz.w hx_fmv_stalls
        stz.w hx_fmv_waits
        stz.w hx_fmv_quit
        stz.w hx_fmv_timeout
        stz.w hx_fmv_late
        stz.w hx_fmv_ublate
        stz.w hx_fmv_ubmax
        stz.w hx_fmv_stale
        stz.w fb_phase
        stz.w fb_end
        lda.w hx_fmv_ring
        sta.w fv_rec
        lda.w hx_fmv_ring+2
        sta.w fv_rec+2
        stz.w FB_MBOX                    ; nothing consumed yet
        sep #$20
.accu 8
        lda #1
        sta.w $3C15                      ; the copier reads the second bus
        ; the channels' fixed fields, as the loop sets them
        lda #$01
        sta.w $4300
        lda #$16
        sta.w $4301
        stz.w $4304
        lda #$01
        sta.w $4310
        lda #$18
        sta.w $4311
        lda #$30
        sta.w $4314
        lda #$01
        sta.w $4320
        lda #$16
        sta.w $4321
        stz.w $4324
        stz.w $4330
        lda #$19
        sta.w $4331
        lda #$31
        sta.w $4334
        stz.w $4340
        lda #$21
        sta.w $4341
        stz.w $4344
        stz.w $4350
        lda #$22
        sta.w $4351
        lda #$31
        sta.w $4354
        lda #$80
        sta.w $2115
        stz.w $420C
        ; the trampoline, and the vector pointed at it
        lda #$5C                         ; JML long
        sta.w fb_jml
        rep #$20
.accu 16
        lda #(hx_fmvbg_code + (fb_irq - fb_src))
        sta.w fb_jml+1
        sep #$20
.accu 8
        lda #$7F
        sta.w fb_jml+3
        rep #$20
.accu 16
        lda.l FB_VEC
        sta.w fb_oldirq
        lda #fb_jml
        sta.l FB_VEC
        sep #$20
.accu 8
        FB_TIMER FV_BOTTOM, FB_HIRQ      ; the first IRQ: the window
        lda #$31                         ; H+V timer, auto-joypad, no NMI
        sta.w $4200
        lda.w $4211
        lda #1
        sta.w hx_fmvbg_on
        stz.w hx_fmvbg_on+1
        plb
        plp
        cli                              ; the timer's IRQs, from here
        rtl

; ---------------------------------------------------------------
;  void hx_fmvbg_end(void)
;
;  Stops the engine (hx_fmv_stop), at its next window, blanked: the timer off, NMI and its
;  vblank handler back, the IRQ vector as it was. The engine does the
;  same itself at a clip's end.
; ---------------------------------------------------------------
hx_fmvbg_end:
        php
        sep #$20
.accu 8
        rep #$10
.index 16
        ; asked to: the engine ends at its next window, blanked at the
        ; picture's bottom (blanked here, mid-picture, it tore)
        lda.l hx_fmvbg_on
        beq fb_e_done
        lda #1
        sta.l fb_end
        ldy #16                          ; ~3 s
fb_e_outer:
        ldx #0
fb_e_inner:
        lda.l hx_fmvbg_on
        beq fb_e_done
        dex
        bne fb_e_inner
        dey
        bne fb_e_outer
        sei                              ; it never got there: stopped here
        lda #$80
        sta.l $002100
        lda.l hx_nmitimen
        sta.l $004200
        lda.l $004211
        rep #$20
.accu 16
        lda.l fb_oldirq
        sta.l FB_VEC
        lda #0
        sta.l hx_fmvbg_on
fb_e_done:
        plp
        rtl

; ---------------------------------------------------------------
;  The handler, copied to WRAM ($7F). Position-independent: relative
;  branches, macros, fixed variables. DB = 0 inside; it uses no direct
;  page, so the game's D is left alone.
; ---------------------------------------------------------------
.accu 16
.index 16
fb_src:
fb_irq:
        rep #$30
        pha
        phx
        phy
        phb
        sep #$20
.accu 8
        lda #0
        pha
        plb
        lda.w $4211
        bmi +
        brl fb_out                       ; not the timer
+       lda.w fb_phase
        beq fb_window
        brl fb_unblank

; ===================== IRQ A: the window =====================
fb_window:
        ; only lines 212-261 are in time; a pass the game held off past
        ; them is counted, and the window waits for the next frame
        lda.w $2137
        lda.w $213F
        lda.w $213D
        xba
        lda.w $213D
        and #$01
        bne fb_w_open
        xba
        cmp #FV_BOTTOM
        bcs fb_w_open
        rep #$20
.accu 16
        inc.w hx_fmv_stale
        sep #$20
.accu 8
        brl fb_out
fb_w_open:
        cmp #FV_BOTTOM                   ; A = V low (1 from the line-256+ path):
        bne +                            ; still line 212: blank in its hblank
-       bit.w $4212
        bvc -
+
        lda #$80
        sta.w $2100                      ; force blank
        lda.w $4211
        rep #$20
.accu 16
        lda.w fv_used
        sta.w FB_MBOX                    ; what is finished, so the ARM refills
        sep #$20
.accu 8
        lda.w fv_arm
        beq fb_w_vbl
        lda.w $3C13                      ; the copy must be done
        lsr a
        bcs fb_w_late
        lda.w fv_rb
        sta.w $3C16                      ; read the window its copy filled
        lda.w fv_arm
        sta.w $420B                      ; the burst; the CPU halts for it
        lda #1
        sta.w fv_fired
        lda.w fv_part
        cmp #2
        bne fb_w_vbl
        rep #$30
.accu 16
        lda.w fv_n                       ; part 2: the flip
        and #$0001
        asl a
        tax
        sep #$20
.accu 8
        lda.w hx_fmv_flip,x
        sta.w $2107
        lda.w hx_fmv_flip+1,x
        sta.w $210B
        bra fb_w_vbl
fb_w_late:
        rep #$20
.accu 16
        inc.w hx_fmv_stalls
        sep #$20
.accu 8

        ; ---- the vblank handler's work: OAM, the pads, the frame ----
fb_w_vbl:
        rep #$20
.accu 16
        stz.w $2102                      ; OAM address 0: the first sprites' low table
        lda #$0400                       ; A -> B, one register: $2104
        sta.w $4370
        lda.l hx_oam_src
        sta.w $4372
        lda.w hx_fmv_oamlo               ; 4 B a sprite (hx_fmv_sprites: all 128 by
        sta.w $4375                      ; default; a game can trim it)
        sep #$20
.accu 8
        lda.l hx_oam_bank
        sta.w $4374
        lda #$80
        sta.w $420B                      ; channel 7
        rep #$20
.accu 16
        lda #$0100                       ; the high table: theirs only
        sta.w $2102
        lda.l hx_oam_src
        clc
        adc #512
        sta.w $4372
        lda.w hx_fmv_oamhi
        sta.w $4375
        sep #$20
.accu 8
        lda.l hx_oam_bank
        sta.w $4374
        lda #$80
        sta.w $420B
        rep #$20
.accu 16
        ldx #0
fb_w_pad:
        lda.l hx_pad_held,x              ; new = held now and not before
        eor #$FFFF
        and.w $4218,x
        sta.l hx_pad_new,x
        lda.w $4218,x
        sta.l hx_pad_held,x
        inx
        inx
        cpx #8
        bne fb_w_pad
        lda.l FB_TICKS                   ; the low byte's read latches all eight
        sta.l hx_vblank_ticks
        lda.l FB_TICKS+2
        sta.l hx_vblank_ticks+2
        lda.l hx_tick_gen
        inc a
        sta.l hx_tick_gen
        sep #$20
.accu 8
        lda.l hx_waiting
        bne fb_w_frame
        rep #$20
.accu 16
        lda.l hx_lag_frames              ; the game wasn't waiting: a lag frame
        inc a
        sta.l hx_lag_frames
        bra fb_w_moved
fb_w_frame:
.accu 8
        rep #$20
.accu 16
        lda.l hx_frames
        inc a
        sta.l hx_frames
        sep #$20
.accu 8
        lda #0
        sta.l hx_waiting                 ; releases hx_wait_vblank
        rep #$20
.accu 16

        ; ---- the window's part is in VRAM: move on ----
fb_w_moved:
        lda.w fv_fired
        bne +
        brl fb_after
+       stz.w fv_fired
        stz.w fv_arm
        stz.w fv_staged
        lda.w fv_part
        cmp #2
        beq fb_flipped
        inc.w fv_part
        brl fb_after
fb_flipped:
        stz.w fv_part
        inc.w hx_fmv_shown
        lda.w fv_on
        bne +
        sep #$20                         ; frame 0 is up: the sound starts
.accu 8                                  ; with it, and its index from 0
        lda.w hx_fmv_keys
        sta.w $3C95
        lda.w hx_fmv_keys+1
        sta.w $3C96
        rep #$20
.accu 16
        lda #2                           ; 2: keyed on this pass
        sta.w fv_on
+       FV_ADVANCE
fb_after:

        ; ---- the clock: frames the music voice has played ----
        lda.w fv_on
        bne +
        brl fb_noclock
+       cmp #2                           ; the key-on pass: leave the index
        bne fb_clock                     ; until the mixer has restarted it
        lda #1
        sta.w fv_on
        brl fb_noclock
fb_clock:
        sep #$20
.accu 8
        lda.w $3CA3                      ; low byte first: it latches
        sta.w fv_tmp
        lda.w $3CA4
        sta.w fv_tmp+1
        lda.w $3CA5
        and #$0F
        sta.w fv_tmp+2
        stz.w fv_tmp+3
        rep #$20
.accu 16
        lda.w fv_tmp                     ; heard += (index - last) mod 2^20
        sec
        sbc.w fv_rd
        tax
        lda.w fv_tmp+2
        sbc.w fv_rd+2
        and #$000F
        tay
        txa
        clc
        adc.w fv_heard
        sta.w fv_heard
        tya
        adc.w fv_heard+2
        sta.w fv_heard+2
        lda.w fv_tmp
        sta.w fv_rd
        lda.w fv_tmp+2
        sta.w fv_rd+2

        ; ---- two frames behind at the start of a record: skip two ----
        lda.w fv_part
        ora.w fv_staged
        bne fb_noskip
        lda.w hx_fmv_spf
        asl a
        clc
        adc.w fv_due
        sta.w fv_tmp
        lda.w fv_due+2
        adc #0
        sta.w fv_tmp+2                   ; tmp = due + 2 frames
        lda.w fv_heard+2
        cmp.w fv_tmp+2
        bcc fb_noskip
        bne fb_skip
        lda.w fv_heard
        cmp.w fv_tmp
        bcs fb_skip
fb_noskip:
        brl fb_noclock
fb_skip:
        FV_ADVANCE
        FV_ADVANCE
        inc.w hx_fmv_skipped
        inc.w hx_fmv_skipped
fb_noclock:

        ; ---- finished, or the ARM gave up: stop after the unblank ----
        lda.w fv_n
        cmp.w hx_fmv_frames
        bcs fb_ending
        sep #$20
.accu 8
        lda.w FB_MBOX+15
        rep #$20
.accu 16
        and #$0080
        beq fb_running
        lda #1
        sta.w hx_fmv_timeout             ; the ARM's run failed
fb_ending:
        lda #1
        sta.w fb_end
        brl fb_w_next
fb_running:
        ; ---- records written: two equal reads (the ARM writes bytes) ----
-       lda.w FB_MBOX+12
        cmp.w FB_MBOX+12
        bne -
        sta.w fv_wr

        ; ---- stage the next part: the copier fills a window from the ring ----
        lda.w fv_staged
        beq +
        brl fb_w_next
+       lda.w fv_wr
        sec
        sbc.w fv_n
        beq fb_nodata                    ; not in the ring yet
        bmi fb_nodata
        lda.w fv_rec                     ; source = record + part * 8,704
        sta.w fv_tmp
        lda.w fv_rec+2
        sta.w fv_tmp+2
        ldx.w fv_part
        beq +
-       lda.w fv_tmp
        clc
        adc #FV_PART_BYTES
        sta.w fv_tmp
        lda.w fv_tmp+2
        adc #0
        sta.w fv_tmp+2
        dex
        bne -
+       lda.w fv_wb                      ; ping-pong: fill the window the
        sta.w fv_rb                      ; last burst didn't read
        asl a
        ora #$0001                       ; and the source is the second bus
        sep #$20
.accu 8
        sta.w $3C15
        rep #$20
.accu 16
        lda.w fv_wb
        eor #$0001
        sta.w fv_wb
        lda.w fv_tmp
        sta.w $3C10                      ; source low, middle
        sep #$20
.accu 8
        lda.w fv_tmp+2
        sta.w $3C12                      ; high: the copy starts
        rep #$20
.accu 16
        lda #1
        sta.w fv_staged
        bra fb_w_next
fb_nodata:
        inc.w hx_fmv_stalls

        ; ---- next: the unblank, in line 12's hblank ----
fb_w_next:
        sep #$20
.accu 8
        lda #1
        sta.w fb_phase
        FB_TIMER FV_TOP, FB_HIRQ
        brl fb_out

; ===================== IRQ B: the unblank =====================
.accu 8
fb_unblank:
        lda.w fb_end
        beq +
        brl fb_u_end                     ; over: it stays blanked
+
        ; the IRQ comes early in line 12: wait for its hblank, so the write
        ; lands there and not ~150 dots on, in line 13 (the first picture
        ; line flickered: H 280 plus the latency is past the line's end)
        lda.w $2137
        lda.w $213F
        lda.w $213D
        xba
        lda.w $213D
        and #$01
        bne fb_u_now
        xba
        cmp #FV_TOP
        bne fb_u_now                     ; already late: at once
-       bit.w $4212
        bvc -
fb_u_now:
        lda #$0F
        sta.w $2100
        ; came on inside the picture (13-211): the window ran late, the top
        ; lines stayed black this frame
        lda.w $2137
        lda.w $213F
        lda.w $213D
        xba
        lda.w $213D
        and #$01
        bne fb_u_ok
        xba
        cmp #FV_TOP+1
        bcc fb_u_ok
        cmp #FV_BOTTOM
        bcs fb_u_ok
        rep #$20
.accu 16
        and #$00FF
        cmp.w hx_fmv_ubmax
        bcc +
        sta.w hx_fmv_ubmax
+       inc.w hx_fmv_ublate
        sep #$20
.accu 8
fb_u_ok:
        bra fb_arming
        ; the clip is over: the screen stays blanked (once the engine stops,
        ; nothing blanks the letterbox lines and they show garbage), the
        ; engine stops and the vblank handler (NMI) is back
fb_u_end:
        lda.l hx_nmitimen
        sta.w $4200
        lda.w $4211
        rep #$20
.accu 16
        lda.w fb_oldirq
        sta.l FB_VEC
        stz.w hx_fmvbg_on
        sep #$20
.accu 8
        brl fb_out

        ; ---- arm the next window (its part is staged) ----
fb_arming:
        rep #$20
.accu 16
        lda.w fv_arm
        beq +
        brl fb_b_next                    ; already armed (a late copy)
+       lda.w fv_staged
        bne +
        brl fb_b_next                    ; nothing staged yet
+       lda.w fv_part
        cmp #2
        bne fb_go
        lda.w fv_on                      ; the flip: is its frame due?
        bne fb_due_chk
        lda.w fv_wr                      ; frame 0: wait for the ring to fill
        cmp.w hx_fmv_prefill
        bcs fb_go
        bra fb_hold
fb_due_chk:
        lda.w fv_heard+2
        cmp.w fv_due+2
        bcc fb_hold
        bne fb_go
        lda.w fv_heard
        cmp.w fv_due
        bcs fb_go
fb_hold:
        inc.w hx_fmv_waits
        brl fb_b_next
fb_go:
        lda.w fv_n                       ; X = (parity * 3 + part) * 2
        and #$0001
        sta.w fv_tmp
        asl a
        clc
        adc.w fv_tmp
        clc
        adc.w fv_part
        asl a
        tax
        lda.w hx_fmv_vmt,x
        sta.w fv_vm
        lda.w hx_fmv_vmm,x
        sta.w fv_vm+2
        lda.w fv_part
        asl a
        tay                              ; Y = part * 2
        lda #fv_vm
        sta.w $4302
        lda #2
        sta.w $4305
        lda #$6000
        sta.w $4312
        lda #FV_TILE_BYTES
        sta.w $4315
        lda #fv_vm+2
        sta.w $4322
        lda #2
        sta.w $4325
        lda #$6000
        sta.w $4332
        lda.w hx_fmv_mlen,y
        sta.w $4335
        lda.w fv_part
        cmp #2
        beq +
        lda #$0F
        sta.w fv_arm
        bra fb_b_next
+       lda #fv_zero
        sta.w $4342
        lda #1
        sta.w $4345
        lda.w hx_fmv_mlen+4              ; the palette follows the map bytes
        clc
        adc #$6000
        sta.w $4352
        lda #256
        sta.w $4355
        lda #$3F
        sta.w fv_arm

        ; ---- next: the window, in line 212's hblank ----
fb_b_next:
        sep #$20
.accu 8
        stz.w fb_phase
        FB_TIMER FV_BOTTOM, FB_HIRQ

fb_out:
        rep #$30
.accu 16
        plb
        ply
        plx
        pla
        rti
fb_src_end:

.ENDS
