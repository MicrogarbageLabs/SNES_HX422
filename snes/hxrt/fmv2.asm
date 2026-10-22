; ============================================================
;  fmv2.asm — the two-layer FMV player's frame loop (docs/fmv-2layer.md):
;  240x192 at 20 fps, BG1 4bpp + BG3 2bpp gray + BG2 subtitles, every
;  byte from the stream port (core rev 0.36, hx_fstream.v).
;
;  Like fmv.asm, the clip is one long release and the loop runs from WRAM
;  ($7F). The ARM fills a ring of whole records on the second bus (op 16);
;  the port reads them out in order; the 65816 only points DMA and HDMA at
;  the port and never moves a byte itself.
;
;  A video frame is three refreshes. Record n (tools/hx422_fmv2l_pack.c)
;  is consumed in the order it is used while frame n-1 is on screen:
;
;    picture   S0  siphon  4,096 B       window  V1  general DMA
;    picture   S1  siphon  4,096 B       window  V2
;    picture   (S2 empty)                window  V0  + the flip to frame n
;
;  ---- One refresh, by line ----
;
;    208 hblank  the window opens: force blank (HDMA channel 7, or the CPU
;                when no siphon runs), HDMA off
;    209-15      the burst: one general DMA per run, channel 0, from the
;                port. HDMA is off across line 0, so nothing there touches
;                the channels or the DMA (and no DMA/HDMA collision, which
;                can hang a revision-1 CPU)
;    16 hblank   unblank: picture line 17 is map row 0
;    17-34       prime the eight HDMA channels by hand for this picture
;    35          HDMA on. Every channel starts with a one-line dummy entry
;                that reads work RAM only, so whether or not the hardware
;                transfers on the line it was enabled (bsnes doesn't when
;                no channel was enabled at line 0) nothing reaches the
;                stream or the picture: the data channels' dummy bytes go
;                to spare VRAM ($7FA0, BG2 tiles 506-511, never shown)
;    36          VMADD -> the siphon's run; real entries from this line's
;                hblank on
;    36-207      the siphon (hs_d6 layout, all channels INDIRECT):
;                  ch0     $80 -> $2100, blank
;                  ch1-6   mode 5 -> $2118, 4 B each from the port
;                  ch7     $0F -> $2100, unblank
;                Channels end on lines 207 (1-2), 206 (3-4) and 205 (5-6),
;                so a pass is exactly 4,096 B: 172+172+171+171+170+170
;                lines, less ch6's two TM lines
;    176, 200    ch6's line is the subtitle band's TM write instead: the
;                CPU switches its target to $212C in the line before and
;                back after, and that entry reads TM/TS from work RAM.
;                Without a siphon the CPU writes TM in those hblanks itself.
;
;  The soundtrack is the clock, as in fmv.asm: frame n flips once the
;  music voice has played n * spf frames, keyed on with frame 0. A frame
;  two behind at the start of its record is skipped with the next (the
;  pair keeps the parities), by a SEEK of the port.
;
;  The command block while it plays (firmware hx_op_fmv), as fmv.asm:
;    +15..17  ARM -> SNES: records written
;    +28..29  SNES -> ARM: records consumed
;    +30      SNES -> ARM: stop
;
;  hx_fv2_test = 1 runs it with no ARM and no soundtrack (snes/fs2_engine):
;  every record counts as written once the ring has room, every flip is
;  due, and the end returns without the release.
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

.DEFINE HX_OP_FMV     16
.DEFINE HX_BUSY       $A5
.DEFINE HX_DONE       $5A
.DEFINE F2_TOP        16                 ; unblank in its hblank
.DEFINE F2_ON         35                 ; HDMA on (the dummy line)
.DEFINE F2_SIP        36                 ; the siphon's first line
.DEFINE F2_TMON       176                ; ch6 writes TM in this line's hblank
.DEFINE F2_TMOFF      200
.DEFINE F2_BOT        208                ; the last picture line
.DEFINE F2_HB         280                ; an H in hblank
.DEFINE F2_HE         40                 ; an H early in the line
.DEFINE F2_SCRATCH    $7FA0              ; VRAM: BG2 tiles 506-511, never shown
.DEFINE F2_K_START    $1000
.DEFINE F2_K_UP       $0800
.DEFINE F2_K_DOWN     $0400
.DEFINE F2_K_L        $0020
.DEFINE F2_K_R        $0010
.DEFINE F2_TM_OFF     $01                ; BG1
.DEFINE F2_TM_ON      $03                ; BG1 + BG2 (the subtitle band)
.DEFINE F2_TS         $04                ; BG3, added to BG1

.BASE $00
.RAMSECTION ".hx_fv2_vars" BANK 0 SLOT 1
; ---- set by C (hx_fmv2.c, or the FS2 test) before hx_fv2_run ----
hx_fv2_frames  dsw 1                     ; records in the clip
hx_fv2_spf     dsw 1                     ; audio frames per video frame
hx_fv2_keys    dsw 1                     ; voices to key on with frame 0
hx_fv2_nring   dsw 1                     ; ring size, records
hx_fv2_prefill dsw 1                     ; records in the ring before frame 0
hx_fv2_test    dsw 1                     ; 1 = no ARM, no soundtrack
hx_fv2_ring    dsb 4                     ; ring base on the second bus
hx_fv2_stride  dsw 1                     ; bytes between records in the ring
hx_fv2_rn      dsw 6                     ; [burst*2 + parity] runs (burst 0 V1, 1 V2, 2 V0)
hx_fv2_rt      dsw 24                    ; [(burst*2 + parity)*4 + i] 0 VRAM, 1 CGRAM
hx_fv2_rv      dsw 24                    ;   VRAM word address
hx_fv2_rl      dsw 24                    ;   bytes
hx_fv2_sv      dsw 4                     ; [pass*2 + parity] siphon VRAM word (S0, S1)
hx_fv2_flip    dsw 2                     ; [parity] BG12NBA low, BG34NBA high
hx_fv2_tmon    dsw 1                     ; TM on the subtitle band: $03 (BG1 + BG2), $01 = subtitles off
hx_fv2_sub     dsw 1                     ; the subtitle track playing ($FF off): set by C, L/R change it
hx_fv2_nsub    dsw 1                     ; subtitle tracks in the file
hx_fv2_aud     dsw 1                     ; the soundtrack playing: set by C, Up/Down change it
hx_fv2_naud    dsw 1                     ; soundtracks in the file
hx_fv2_aoff    dsb 32                    ; [track] its file offset (u32)
; ---- results ----
hx_fv2_shown   dsw 1                     ; frames flipped
hx_fv2_skipped dsw 1                     ; records skipped to catch up
hx_fv2_stalls  dsw 1                     ; pictures with no siphon: the record wasn't in
hx_fv2_waits   dsw 1                     ; windows held back for the sound
hx_fv2_quit    dsw 1                     ; 1 = START ended it
hx_fv2_timeout dsw 1                     ; 1 = the ARM never posted DONE
hx_fv2_late    dsw 1                     ; bursts that ran past line 16 (top lines black)
hx_fv2_sipmiss dsw 1                     ; siphons dropped: the burst ran past line 33
hx_fv2_vmax    dsw 3                     ; [V1, V2, V0] most lines a burst took from line 209
hx_fv2_seeks   dsw 1
hx_fv2_zero    dsw 1                     ; a zero byte in bank-0 low RAM: hx_fmv2.c's clear source
; ---- the loop's own ----
f2_n       dsw 1                         ; the record in hand
f2_st      dsw 1                         ; its step: 0 S0/V1, 1 S1/V2, 2 V0
f2_ran     dsw 1                         ; this picture's siphon is running
f2_plan    dsw 1                         ; the next picture has a siphon
f2_act     dsw 1                         ; the coming window's burst: 0, 1 V1, 2 V2, 3 V0
f2_par     dsw 1                         ;   and its parity
f2_used    dsw 1                         ; records finished, told to the ARM
f2_wr      dsw 1                         ; records the ARM has written
f2_sbase   dsw 1                         ; record the port last seeked to
f2_seek    dsw 1                         ; records to count consumed at this window's seek (0 = none)
f2_saddr   dsb 4                         ; second-bus address of record f2_n
f2_slot    dsw 1                         ; its ring slot
f2_due     dsb 4                         ; audio frame at which f2_n flips
f2_heard   dsb 4                         ; audio frames since key-on
f2_rd      dsb 4                         ; the lane's last 20-bit index
f2_tmp     dsb 4
f2_cnt     dsw 1
f2_on      dsw 1                         ; 1 = the soundtrack is keyed on (2 = this pass)
f2_pad     dsw 1
f2_tmon    dsb 4                         ; ch6's TM line bytes: TM, TS, TM, TS
f2_tmoff   dsb 4
f2_b80     dsb 128                       ; ch0's source: $80 per line
f2_b0f     dsb 128                       ; ch7's: $0F per line
.ENDS

.RAMSECTION ".hx_fv2_wram" BANK $7F SLOT 3
hx_fv2_code    dsb 3072                  ; the loop and its HDMA tables, copied here
.ENDS


.BASE $C0
.SECTION "hx_fv2_rt" SEMIFREE ORG ORG_0

; ---------------------------------------------------------------
;  u16 hx_fv2_run(void)
;
;  C has filled hx_fv2_*, configured the port (ring, stride, length,
;  a seek to the ring's base, GRANT 0), and for a real clip the command
;  block (path, offset, ring, record bytes, ring size, records). Returns
;  the ARM's status (1 = it never answered; 0 in test mode).
; ---------------------------------------------------------------
hx_fv2_run:
        php
        sep #$20
.accu 8
        rep #$10
.index 16
        ldx #0
-       lda.l f2_src,x
        sta.l hx_fv2_code,x
        inx
        cpx #(f2_src_end - f2_src)
        bne -

        sei
        lda.l hx_fv2_test
        bne +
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
        lda #1
        sta.l hx_in_release              ; no game callback: it's ROM code
        lda.l hx_seq
        inc a
        sta.l hx_seq
        sta.l $002B00
+
        jsl hx_fv2_code                  ; plays the clip from WRAM

        lda #0
        sta.l hx_in_release
        lda.l hx_fv2_test
        beq +
        lda #0
        bra ++
+       lda.l hx_fv2_timeout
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

; ---- wait for (line, H) with the H+V timer (A 8 bit, DB 0) ----
.MACRO F2_AT
        rep #$20
.accu 16
        lda #\2
        sta.w $4207                      ; HTIME
        lda #\1
        sta.w $4209                      ; VTIME
        sep #$20
.accu 8
        lda.w $4211                      ; drop a flag already raised (read
        lda.w $4211                      ; twice: it stays up a few cycles)
_f2_at\@:
        lda.w $4211
        bpl _f2_at\@
.ENDM

; ---- A 16 = the current line (A 8 bit in, A 16 out, DB 0) ----
.MACRO F2_VREAD
        lda.w $2137                      ; latch the counters ($4201 = $FF)
        lda.w $213F                      ; reset the read flip-flops
        lda.w $213D                      ; V low
        xba
        lda.w $213D                      ; V bit 8
        and #$01
        xba
        rep #$20
.accu 16
.ENDM

; ---- the same, but don't wait if the line has already come (A 8) ----
.MACRO F2_ATG
        F2_VREAD
.accu 16
        cmp #\1
        sep #$20
.accu 8
        bcs _f2_atg\@
        F2_AT \1, \2
_f2_atg\@:
.ENDM

; ---- step to the next record (A 16, DB 0) ----
.MACRO F2_ADVANCE
        inc.w f2_n
        lda.w f2_due
        clc
        adc.w hx_fv2_spf
        sta.w f2_due
        lda.w f2_due+2
        adc #0
        sta.w f2_due+2
        inc.w f2_slot
        lda.w f2_slot
        cmp.w hx_fv2_nring
        bcc _f2_adv_in\@
        stz.w f2_slot
        lda.w hx_fv2_ring
        sta.w f2_saddr
        lda.w hx_fv2_ring+2
        sta.w f2_saddr+2
        bra _f2_adv_done\@
_f2_adv_in\@:
        lda.w f2_saddr
        clc
        adc.w hx_fv2_stride
        sta.w f2_saddr
        lda.w f2_saddr+2
        adc #0
        sta.w f2_saddr+2
_f2_adv_done\@:
.ENDM

; ---------------------------------------------------------------
;  The loop. Position-independent: relative branches, macros instead of
;  subroutines, fixed variables only. DB = 0 inside.
; ---------------------------------------------------------------
.accu 8
.index 16
f2_src:
        phb
        lda #0
        pha
        plb
        lda.w hx_fv2_test
        bne +
        lda #HX_BUSY
        sta.w $2B0E                      ; parked: the ARM may take the bus
+
        rep #$20
.accu 16
        stz.w f2_n
        stz.w f2_st
        stz.w f2_ran
        stz.w f2_plan
        stz.w f2_act
        stz.w f2_par
        stz.w f2_used
        stz.w f2_wr
        stz.w f2_sbase
        stz.w f2_seek
        stz.w f2_slot
        stz.w f2_due
        stz.w f2_due+2
        stz.w f2_heard
        stz.w f2_heard+2
        stz.w f2_rd
        stz.w f2_rd+2
        stz.w f2_on
        stz.w hx_fv2_shown
        stz.w hx_fv2_skipped
        stz.w hx_fv2_stalls
        stz.w hx_fv2_waits
        stz.w hx_fv2_quit
        stz.w hx_fv2_timeout
        stz.w hx_fv2_late
        stz.w hx_fv2_sipmiss
        stz.w hx_fv2_vmax
        stz.w hx_fv2_vmax+2
        stz.w hx_fv2_vmax+4
        stz.w hx_fv2_seeks
        lda.w hx_fv2_ring
        sta.w f2_saddr
        lda.w hx_fv2_ring+2
        sta.w f2_saddr+2
        lda #$FFFF
        sta.w f2_pad                     ; a button held at the start isn't a press
        lda.w hx_fv2_tmon                ; the band's TM (subtitles off: BG1 only)
        and #$00FF
        ora #(F2_TS << 8)
        sta.w f2_tmon
        sta.w f2_tmon+2
        lda #(F2_TS << 8) | F2_TM_OFF
        sta.w f2_tmoff
        sta.w f2_tmoff+2
        ldx #0
        lda #$8080
-       sta.w f2_b80,x
        inx
        inx
        cpx #128
        bne -
        ldx #0
        lda #$0F0F
-       sta.w f2_b0f,x
        inx
        inx
        cpx #128
        bne -
        sep #$20
.accu 8

        ; the registers the loop owns
        lda #$80
        sta.w $2115                      ; VRAM +1 after $2119
        stz.w $420C                      ; no HDMA
        lda #F2_TM_OFF
        sta.w $212C
        lda #F2_TS
        sta.w $212D
        lda #$FF
        sta.w $4201                      ; let $2137 latch the counters
        ; the channels' fixed fields: every one indirect, tables in $7F,
        ; the indirect bank $33 (the port at $6000, work RAM below $2000)
        ldx #0
-       lda #$7F
        sta.w $4304,x
        lda #$33
        sta.w $4307,x
        rep #$20
        txa
        clc
        adc #$0010
        tax
        sep #$20
        cpx #$0080
        bne -
        lda #$31                         ; H+V timer, auto-joypad, no NMI
        sta.w $4200
        lda.w $4211

        ; plan the first picture as if a window had just passed
        brl f2_hk

; ===================== the window =====================
.accu 8
f2_window:
        F2_AT F2_BOT, F2_HB
        lda #$80
        sta.w $2100                      ; force blank (ch7 already did, with a siphon)
        stz.w $420C                      ; HDMA off across line 0

        rep #$20
.accu 16
        lda.w f2_act
        bne +
        brl f2_noburst
+       dec a                            ; X = (burst*2 + parity) * 2
        asl a
        ora.w f2_par
        asl a
        tax
        lda.w hx_fv2_rn,x
        sta.w f2_cnt
        txa                              ; X = that * 4: its first run
        asl a
        asl a
        tax
        lda #$6000                       ; channel 0 reads the port
        sta.w $4302
        sep #$20
.accu 8
        lda #$33
        sta.w $4304
        rep #$20
.accu 16
f2_run:
        lda.w f2_cnt
        beq f2_runs_done
        lda.w hx_fv2_rt,x
        bne f2_run_cg
        lda.w hx_fv2_rv,x
        sta.w $2116
        lda #$1809                       ; fixed source, two registers, $2118
        bra f2_run_go
f2_run_cg:
        sep #$20
.accu 8
        stz.w $2121
        rep #$20
.accu 16
        lda #$2208                       ; fixed source, one register, $2122
f2_run_go:
        sta.w $4300
        lda.w hx_fv2_rl,x
        sta.w $4305
        sep #$20
.accu 8
        lda #$01
        sta.w $420B                      ; the CPU halts for the run
        rep #$20
.accu 16
        inx
        inx
        dec.w f2_cnt
        bra f2_run
f2_runs_done:
        ; how many lines did it take from line 209?
        sep #$20
.accu 8
        F2_VREAD
.accu 16
        cmp #209
        bcc +
        sec
        sbc #209
        bra ++
+       clc
        adc #(262 - 209)
++      sta.w f2_tmp
        lda.w f2_act
        dec a
        asl a
        tax
        lda.w f2_tmp
        cmp.w hx_fv2_vmax,x
        bcc +
        sta.w hx_fv2_vmax,x
+
        lda.w f2_act
        cmp #3
        bne f2_noburst
        ; V0: the flip, and the record is finished
        inc.w f2_used
        inc.w hx_fv2_shown
        lda.w f2_par
        asl a
        tax
        sep #$20
.accu 8
        lda.w hx_fv2_flip,x
        sta.w $210B                      ; BG12NBA
        lda.w hx_fv2_flip+1,x
        sta.w $210C                      ; BG34NBA
        rep #$20
.accu 16
        lda.w f2_on
        bne f2_noburst
        lda.w hx_fv2_test
        bne f2_noburst
        sep #$20                         ; frame 0 is up: the sound starts
.accu 8                                  ; with it, and its index from 0
        lda.w hx_fv2_keys
        sta.w $3C95
        lda.w hx_fv2_keys+1
        sta.w $3C96
        rep #$20
.accu 16
        lda #2
        sta.w f2_on

f2_noburst:
.accu 16
        ; a skip: the port starts again at the new record
        lda.w f2_seek
        beq f2_noseek
        clc
        adc.w f2_used
        sta.w f2_used                    ; the skipped pair is done with too
        stz.w f2_seek
        inc.w hx_fv2_seeks
        lda.w f2_n
        sta.w f2_sbase
        sep #$20
.accu 8
        lda #0
        sta.w $3C4D                      ; GRANT 0 while it lands
        lda.w f2_saddr
        sta.w $3C4A
        lda.w f2_saddr+1
        sta.w $3C4B
        lda.w f2_saddr+2
        sta.w $3C4C                      ; the seek
        rep #$20
.accu 16
        lda.w f2_wr
        sec
        sbc.w f2_sbase
        bcs +
        lda #0
+       sep #$20
.accu 8
        sta.w $3C4D                      ; GRANT what is in from there
        rep #$20
.accu 16
f2_noseek:

        ; unblank in line 16's hblank, or now if the burst ran late
        sep #$20
.accu 8
        F2_VREAD
.accu 16
        cmp #209
        bcs f2_ub_wait
        cmp #F2_TOP
        bcc f2_ub_wait                   ; (on line 16 itself the timer may have
        beq +                            ; passed: take the next hblank, in time)
        inc.w hx_fv2_late
+       sep #$20
.accu 8
-       bit.w $4212                      ; out of any hblank we are in...
        bvs -
-       bit.w $4212                      ; ...and into the next
        bvc -
        bra f2_ub_go
f2_ub_wait:
        sep #$20
.accu 8
        F2_AT F2_TOP, F2_HB
f2_ub_go:
        lda #$0F
        sta.w $2100

        ; ---- the siphon: prime the channels, HDMA on at line 35 ----
        stz.w f2_ran
        stz.w f2_ran+1
        lda.w f2_plan
        bne +
        brl f2_hk
+       F2_VREAD
.accu 16
        cmp #F2_ON-2                     ; past line 33: no time to prime
        bcc +
        inc.w hx_fv2_sipmiss
        brl f2_hk
+
        ; every channel: the dummy entry (one line, work RAM), then its
        ; table. $43xA line counter, $43x5 indirect address, $43x8 table.
        lda #(hx_fv2_code + (f2_t0 - f2_src))
        sta.w $4308
        lda #(hx_fv2_code + (f2_t1 - f2_src))
        sta.w $4318
        lda #(hx_fv2_code + (f2_t2 - f2_src))
        sta.w $4328
        lda #(hx_fv2_code + (f2_t3 - f2_src))
        sta.w $4338
        lda #(hx_fv2_code + (f2_t4 - f2_src))
        sta.w $4348
        lda #(hx_fv2_code + (f2_t5 - f2_src))
        sta.w $4358
        lda #(hx_fv2_code + (f2_t6 - f2_src))
        sta.w $4368
        lda #(hx_fv2_code + (f2_t7 - f2_src))
        sta.w $4378
        lda #f2_b80
        sta.w $4305
        sta.w $4315
        sta.w $4325
        sta.w $4335
        sta.w $4345
        sta.w $4355
        sta.w $4365
        lda #f2_b0f
        sta.w $4375
        lda #$0040                       ; ch0: indirect, one register, $2100
        sta.w $4300
        lda #$1845                       ; ch1-6: indirect, mode 5, $2118
        sta.w $4310
        sta.w $4320
        sta.w $4330
        sta.w $4340
        sta.w $4350
        sta.w $4360
        lda #$0040                       ; ch7
        sta.w $4370
        lda #F2_SCRATCH
        sta.w $2116                      ; where the dummy line's bytes may land
        sep #$20
.accu 8
        lda #$7F
        sta.w $4304                      ; ch0's table bank (the burst moved it)
        lda #$01
        sta.w $430A
        sta.w $431A
        sta.w $432A
        sta.w $433A
        sta.w $434A
        sta.w $435A
        sta.w $436A
        sta.w $437A
        F2_AT F2_ON, F2_HE
        lda #$FF
        sta.w $420C
        lda #1
        sta.w f2_ran
        rep #$20
.accu 16
        lda.w f2_st                      ; the siphon's run: [pass*2 + parity]
        asl a
        sta.w f2_tmp
        lda.w f2_n
        and #$0001
        ora.w f2_tmp
        asl a
        tax
        sep #$20
.accu 8
        F2_AT F2_SIP, F2_HE              ; after the dummy line's hblank
        rep #$20
.accu 16
        lda.w hx_fv2_sv,x
        sta.w $2116

; ===================== housekeeping, in the picture =====================
; Decides what the coming window bursts (f2_act, f2_par) and whether the
; picture after it has a siphon (f2_plan), from the state after this one.
f2_hk:
        rep #$20
.accu 16
        ; ---- finished? (the last flip was the window before) ----
        lda.w f2_n
        cmp.w hx_fv2_frames
        bcc +
        brl f2_end
+
        ; ---- the clock: frames the music voice has played ----
        lda.w f2_on
        bne +
        brl f2_noclock
+       cmp #2                           ; the key-on pass: leave the index
        bne f2_clock                     ; until the mixer has restarted it
        lda #1
        sta.w f2_on
        brl f2_noclock
f2_clock:
        sep #$20
.accu 8
        lda.w $3CA3                      ; low byte first: it latches
        sta.w f2_tmp
        lda.w $3CA4
        sta.w f2_tmp+1
        lda.w $3CA5
        and #$0F
        sta.w f2_tmp+2
        stz.w f2_tmp+3
        rep #$20
.accu 16
        lda.w f2_tmp                     ; heard += (index - last) mod 2^20
        sec
        sbc.w f2_rd
        tax
        lda.w f2_tmp+2
        sbc.w f2_rd+2
        and #$000F
        tay
        txa
        clc
        adc.w f2_heard
        sta.w f2_heard
        tya
        adc.w f2_heard+2
        sta.w f2_heard+2
        lda.w f2_tmp
        sta.w f2_rd
        lda.w f2_tmp+2
        sta.w f2_rd+2
f2_noclock:

        ; ---- records written ----
        lda.w hx_fv2_test
        beq f2_wr_arm
        lda.w f2_used                    ; test: an ideal ARM, one ring ahead
        clc
        adc.w hx_fv2_nring
        cmp.w hx_fv2_frames
        bcc +
        lda.w hx_fv2_frames
+       sta.w f2_wr
        bra f2_wr_done
f2_wr_arm:
        sep #$20
.accu 8
        lda.w $2B0E
        cmp #HX_DONE                     ; the ARM gave up
        bne +
        brl f2_end
+       rep #$20
.accu 16
-       lda.w $2B0F                      ; two equal reads (the ARM writes bytes)
        cmp.w $2B0F
        bne -
        sta.w f2_wr
        lda.w f2_used
        sta.w $2B1C                      ; what is finished, so it can refill
f2_wr_done:
        lda.w f2_seek                    ; a seek pending: GRANT goes with it
        bne +
        lda.w f2_wr
        sec
        sbc.w f2_sbase
        bcs ++
+       lda #0
++      ldy.w f2_seek
        bne +
        sep #$20
.accu 8
        sta.w $3C4D                      ; GRANT, relative to the last seek
        rep #$20
.accu 16
+

        ; ---- the coming window's burst ----
        stz.w f2_act
        lda.w f2_n
        and #$0001
        sta.w f2_par
        lda.w f2_st
        cmp #2
        beq f2_hk_v0
        lda.w f2_ran                     ; V1/V2 follow their siphon only
        and #$00FF
        bne +
        brl f2_hk_planned
+       lda.w f2_st
        inc a
        sta.w f2_act                     ; 1 = V1, 2 = V2
        sta.w f2_st
        brl f2_hk_planned
f2_hk_v0:
        lda.w hx_fv2_test                ; is frame n due?
        bne f2_hk_due
        lda.w f2_on
        bne f2_hk_clock
        lda.w f2_wr                      ; frame 0: once the ring has filled
        cmp.w hx_fv2_prefill
        bcs f2_hk_due
        bra f2_hk_hold
f2_hk_clock:
        lda.w f2_heard+2
        cmp.w f2_due+2
        bcc f2_hk_hold
        bne f2_hk_due
        lda.w f2_heard
        cmp.w f2_due
        bcs f2_hk_due
f2_hk_hold:
        inc.w hx_fv2_waits
        brl f2_hk_planned
f2_hk_due:
        lda #3
        sta.w f2_act
        stz.w f2_st
        F2_ADVANCE                       ; f2_n is the next record from here
        ; two frames behind at the start of a record: skip it and the next
        lda.w hx_fv2_test
        beq +
        brl f2_hk_planned
+       lda.w f2_on
        bne +
        brl f2_hk_planned
+
        lda.w hx_fv2_spf
        asl a
        clc
        adc.w f2_due
        sta.w f2_tmp
        lda.w f2_due+2
        adc #0
        sta.w f2_tmp+2                   ; tmp = due + 2 frames
        lda.w f2_heard+2
        cmp.w f2_tmp+2
        bcc f2_hk_noskip
        bne f2_hk_skip
        lda.w f2_heard
        cmp.w f2_tmp
        bcs f2_hk_skip
f2_hk_noskip:
        brl f2_hk_planned
f2_hk_skip:
        F2_ADVANCE
        F2_ADVANCE
        inc.w hx_fv2_skipped
        inc.w hx_fv2_skipped
        lda #2
        sta.w f2_seek                    ; the window seeks there
f2_hk_planned:

        ; ---- the picture after the window ----
        stz.w f2_plan
        lda.w f2_st
        cmp #1
        beq f2_hk_sip                    ; S1: its record is in
        cmp #2
        beq f2_hk_pad                    ; S2: nothing
        lda.w f2_n                       ; S0: only once the record is in
        cmp.w hx_fv2_frames
        bcs f2_hk_pad                    ; past the end
        cmp.w f2_wr
        bcc f2_hk_sip
        inc.w hx_fv2_stalls
        bra f2_hk_pad
f2_hk_sip:
        lda #1
        sta.w f2_plan

        ; ---- START ends it ----
f2_hk_pad:
        sep #$20
.accu 8
-       lda.w $4212                      ; auto-read finished long ago; to be sure
        lsr a
        bcs -
        rep #$20
.accu 16
        lda.w $4218
        tax
        lda.w f2_pad
        eor #$FFFF
        stx.w f2_pad
        and.w f2_pad                     ; newly pressed
        sta.w f2_cnt                     ; (free outside the window)
        and #F2_K_START
        beq +
        lda #1
        sta.w hx_fv2_quit
        brl f2_end
+
        ; ---- L / R: the subtitle track, 0 .. n-1 then off, on the fly ----
        lda.w f2_cnt
        and #F2_K_R
        beq f2_pad_nor
        lda.w hx_fv2_sub
        cmp #$00FF
        bne +
        lda #0                           ; off -> track 0
        bra f2_sub_set
+       inc a
        cmp.w hx_fv2_nsub
        bcc f2_sub_set
        lda #$00FF                       ; past the last -> off
        bra f2_sub_set
f2_pad_nor:
        lda.w f2_cnt
        and #F2_K_L
        beq f2_pad_aud
        lda.w hx_fv2_sub
        cmp #$00FF
        bne +
        lda.w hx_fv2_nsub                ; off -> the last
        dec a
        bra f2_sub_set
+       cmp #0
        bne +
        lda #$00FF                       ; track 0 -> off
        bra f2_sub_set
+       dec a
f2_sub_set:
        sta.w hx_fv2_sub
        sep #$20
.accu 8
        sta.w $2B14                      ; the ARM swaps the ring's subtitles to it
        rep #$20
.accu 16
        cmp #$00FF
        beq +
        lda #F2_TM_ON
        bra ++
+       lda #F2_TM_OFF                   ; off: BG2 never on
++      sta.w hx_fv2_tmon
        ora #(F2_TS << 8)
        sta.w f2_tmon                    ; channel 6's TM bytes
        sta.w f2_tmon+2
        ; ---- Up / Down: the soundtrack, on the fly ----
f2_pad_aud:
        lda.w hx_fv2_naud
        cmp #2
        bcc f2_pad_done
        lda.w f2_cnt
        and #F2_K_UP
        beq +
        lda.w hx_fv2_aud
        inc a
        cmp.w hx_fv2_naud
        bcc f2_aud_set
        lda #0
        bra f2_aud_set
+       lda.w f2_cnt
        and #F2_K_DOWN
        beq f2_pad_done
        lda.w hx_fv2_aud
        bne +
        lda.w hx_fv2_naud
+       dec a
f2_aud_set:
        sta.w hx_fv2_aud
        asl a
        asl a
        tax
        lda.w hx_fv2_aoff,x              ; its file offset -> +4..7
        sta.w $2B04
        lda.w hx_fv2_aoff+2,x
        sta.w $2B06
        sep #$20
.accu 8
        lda.w $2B15
        inc a
        sta.w $2B15                      ; +21 bumped: the ARM moves the soundtrack
        rep #$20
.accu 16
f2_pad_done:
        ; ---- the subtitle band's TM writes ----
        sep #$20
.accu 8
        lda.w f2_ran
        bne +
        brl f2_tm_cpu
+
        F2_AT F2_TMON, F2_HE             ; ch6 writes TM at line 176's hblank
        lda #$2C
        sta.w $4361
        F2_AT F2_TMON+1, F2_HE
        lda #$18
        sta.w $4361
        F2_AT F2_TMOFF, F2_HE
        lda #$2C
        sta.w $4361
        F2_AT F2_TMOFF+1, F2_HE
        lda #$18
        sta.w $4361
        brl f2_window
f2_tm_cpu:
        F2_ATG F2_TMON, F2_HB            ; no HDMA: the CPU, in the hblank
        lda.w hx_fv2_tmon
        sta.w $212C
        F2_ATG F2_TMOFF, F2_HB
        lda #F2_TM_OFF
        sta.w $212C
        brl f2_window

; ===================== the end =====================
f2_end:
        sep #$20
.accu 8
        F2_AT F2_BOT, F2_HB              ; let this picture's siphon finish
        stz.w $420C
        lda #F2_TM_OFF
        sta.w $212C
        lda #$80
        sta.w $2100
        F2_AT F2_TOP, F2_HB              ; the last frame stays up
        lda #$0F
        sta.w $2100
        lda.w hx_fv2_test
        beq +
        brl f2_e_irq
+       lda #1
        sta.w $2B1E                      ; stop: the ARM finishes its record
        ldy #40                          ; ~15 s for DONE
f2_d_outer:
        ldx #0
f2_d_inner:
        lda.w $2B0E
        cmp #HX_DONE
        beq f2_d_done
        dex
        bne f2_d_inner
        dey
        bne f2_d_outer
        lda #1
        sta.w hx_fv2_timeout
f2_d_done:
        lda.w hx_nmitimen                ; interrupts as they were
        sta.w $4200
        lda.w $4211

        ldy #8                           ; PSRAM must read back before we
f2_b_outer:                              ; return into it
        ldx #0
f2_b_inner:
        rep #$20
.accu 16
        lda.l hx_rom_mark
        cmp #$5848                       ; "HX"
        bne f2_b_not
        lda.l hx_rom_mark+2
        cmp #$4B4F                       ; "OK"
        beq f2_b_back
f2_b_not:
        sep #$20
.accu 8
        dex
        bne f2_b_inner
        dey
        bne f2_b_outer
f2_b_halt:
        bra f2_b_halt                    ; returning would run garbage
.accu 16
f2_b_back:
        sep #$20
.accu 8
        plb
        rtl
f2_e_irq:
        lda.w hx_nmitimen
        sta.w $4200
        lda.w $4211
        plb
        rtl

; ---- the HDMA tables (copied with the loop; bank $7F) ----
; Indirect: [line count][address]. $80 + n = repeat, n lines.
f2_t0:  .db $80|115                      ; blank, lines 36-208
        .dw f2_b80
        .db $80|58
        .dw f2_b80
        .db 0
f2_t1:  .db $80|125                      ; data, lines 36-207
        .dw $6000
        .db $80|47
        .dw $6000
        .db 0
f2_t2:  .db $80|123                      ; 36-207
        .dw $6000
        .db $80|49
        .dw $6000
        .db 0
f2_t3:  .db $80|121                      ; 36-206
        .dw $6000
        .db $80|50
        .dw $6000
        .db 0
f2_t4:  .db $80|119                      ; 36-206
        .dw $6000
        .db $80|52
        .dw $6000
        .db 0
f2_t5:  .db $80|117                      ; 36-205
        .dw $6000
        .db $80|53
        .dw $6000
        .db 0
f2_t6:  .db $80|127                      ; 36-205: data 36-175, TM at 176,
        .dw $6000                        ; data 177-199, TM at 200, data 201-205
        .db $80|13
        .dw $6000
        .db $01
        .dw f2_tmon
        .db $80|23
        .dw $6000
        .db $01
        .dw f2_tmoff
        .db $80|5
        .dw $6000
        .db 0
f2_t7:  .db $80|113                      ; unblank, lines 36-207
        .dw f2_b0f
        .db $80|59
        .dw f2_b0f
        .db $01                          ; line 208: blank, the window
        .dw f2_b80
        .db 0
f2_src_end:

.ENDS
