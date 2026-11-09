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
;                lines, less ch6's two band lines
;    t, b        the subtitle band's ends (176 and 200, or the box's lines
;                from the stream): ch6's line writes TMW, TSW, CGWSEL and
;                CGADSUB instead (mode 4 at $212E). The CPU switches its
;                mode and target in the line before and back after, and
;                that entry reads work RAM. Without a siphon the CPU makes
;                the writes in those hblanks itself.
;
;  The band: TM has BG2 for the whole clip (with subtitles on), and the
;  window masks hide it on every line but t+1..b: BG2's mask is window 1
;  (x 8-247) OR NOT window 2 (the box, inside window 1, or empty), which
;  is the whole line, and TMW masks BG2 off the band only. BG1 and BG3 are
;  masked outside window 1, the black side columns (hx_fmv2.c).
;
;  The subtitle box (hx_fv2_boxn = 4): 4 bytes after V2's runs, read by
;  the CPU from the port: x0, x1, t, b (t = 0: none). On lines t+1..b,
;  when the box is on (hx_fv2_box, SELECT here), CGWSEL $10 / CGADSUB $61:
;  BG1 and the backdrop halved with fixed black inside colour window 2
;  (WH2/WH3 = x0, x1), no colour math elsewhere on the line, so no gray
;  there either (the encoder fitted those rows without it). BG2's text
;  has no colour math. Every other line: $02 / $21, BG3 added to BG1.
;
;  The moon (hx_fv2_moon = 1, a 3D clip from tools/r3d_hxv.c): BG2 has a
;  map of its own (hx_fmv2.c), all blank but the moon's, and is masked
;  outside window 1 or outside window 2, so no band is needed. 6 bytes
;  follow V2's runs instead of a box: WH2, WH3, BG2HOFS, BG2VOFS. They are
;  read at V2 and written in the V0 window with the flip, so the moon moves
;  with the picture whose BG1 leaves its hole. The band's ch6 writes keep
;  every mask on (TMW $03 at t too).
;
;  The colour families (hx_fv2_fam = 1, header +221, a 3D clip from r3d_ref
;  -fam): BG3 subtracted from BG1 and the backdrop (CGADSUB $A1), the main
;  screen black outside colour window 1 (CGWSEL $42: the backdrop is a gray
;  now, so the side columns need it); 4 more bytes after V2's runs (after
;  the moon's): COLDATA's three writes and the master brightness, read at V2
;  and written at the flip, the brightness into ch7's unblank bytes and the
;  line-16 unblank.
;
;  The sky's gradient (hx_fv2_grad = 1, header +222, a 3D clip from r3d_ref
;  -skybg2; the standalone loop only, not under a game yet): HDMA channel 5
;  leaves the siphon and writes CGRAM 0, the backdrop, every line (indirect,
;  mode 3: $2121 twice, $2122 twice; 4 B a row: 0, 0, the colour), from a
;  768 B table in $7F. BG1's index 0 is the sky, and the backdrop is out of
;  the colour math (CGADSUB $81). Each record carries its table as a WRAM run
;  (target 2) into the buffer of its parity; the flip switches channel 5 to
;  it. Channel 5 starts at line 16 (armed in the window: its first line, row
;  0, also written by the CPU before the unblank), so it covers all 192 rows;
;  the siphon priming leaves it alone, and a siphon pass is 3,416 B (channel
;  5's 680 B go in V1 and V2).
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
.DEFINE F2_K_SELECT   $2000
.DEFINE F2_TM_OFF     $01                ; BG1
.DEFINE F2_TM_ON      $03                ; BG1 + BG2 (the subtitle band)
.DEFINE F2_TS         $04                ; BG3, added to BG1
.DEFINE F2_MATH       $2102              ; CGWSEL $02, CGADSUB $21: BG3 added to BG1 and the backdrop
.DEFINE F2_BOXMATH    $6110              ; $10, $61: inside colour window 2 only, (BG1 + black) / 2
.DEFINE F2_MASKON     $0401              ; TMW $01 (BG1 masked: BG2 shows), TSW $04: the band's lines
.DEFINE F2_MASKOFF    $0403              ; TMW $03 (BG2 masked too), TSW $04: every other line
.DEFINE F2_CH6DATA    $1845              ; ch6: indirect, mode 5, $2118
.DEFINE F2_CH6BAND    $2E44              ; its band line: indirect, mode 4, $212E-$2131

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
hx_fv2_tmon    dsw 1                     ; TM: $03 (BG1 + BG2, shown on the band only), $01 = subtitles off
hx_fv2_sub     dsw 1                     ; the subtitle track playing ($FF off): set by C, L/R change it
hx_fv2_nsub    dsw 1                     ; subtitle tracks in the file
hx_fv2_aud     dsw 1                     ; the soundtrack playing: set by C, Up/Down change it
hx_fv2_naud    dsw 1                     ; soundtracks in the file
hx_fv2_aoff    dsb 32                    ; [track] its file offset (u32)
hx_fv2_boxn    dsw 1                     ; bytes of subtitle box after V2's runs: 4, or 0 (none in the file)
hx_fv2_box     dsw 1                     ; 1 = draw the box (when the stream has one); SELECT toggles it
hx_fv2_moon    dsw 1                     ; 1 = a 3D clip's moon on BG2: 6 bytes after V2 (WH2, WH3, HOFS, VOFS)
hx_fv2_fam     dsw 1                     ; 1 = a 3D clip in colour families: 4 bytes after V2 (and the moon's): COLDATA x 3, brightness
hx_fv2_math    dsw 1                     ; the picture's lines' CGWSEL | CGADSUB << 8: F2_MATH, or $A142 (families: subtract)
hx_fv2_grad    dsw 1                     ; 1 = the sky's gradient: ch5 writes CGRAM 0 every line (a 3D clip, +222)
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
hx_fv2_stale   dsw 1                     ; under a game: windows held off past the frame's end
hx_fv2_tmlate  dsw 1                     ; under a game: TM switches held off past their line
hx_fv2_wins    dsw 1                     ; under a game: windows run
hx_fv2_bgstop  dsw 1                     ; under a game: 1 = stop at the next window (hx_fv2bg_end)
fc_phase   dsw 1                         ; the next IRQ: 0 window, 1 TM on, 2 TM off, 3 the end's unblank
fc_end     dsw 1                         ; 1 = the clip is over: stop at the next window
fc_rsync   dsw 1                         ; 1 = the next window seeks the port back to f2_n
fc_lsub    dsw 1                         ; the subtitle track last told to the ARM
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
f2_tmon    dsb 4                         ; ch6's band line bytes at t: TMW, TSW, CGWSEL, CGADSUB
f2_tmoff   dsb 4                         ;   and at b
f2_bxin    dsb 4                         ; the box from the stream: x0, x1, t, b
f2_bxv     dsw 1                         ; 1 = it is a box
f2_tl      dsw 1                         ; the band's lines: t (176) and b (200)
f2_bl      dsw 1
f2_mp      dsb 6                         ; the moon's bytes, read at V2, written at the flip
f2_fp      dsb 4                         ; the families' bytes ($20|r, $40|g, $80|b for COLDATA; the brightness), likewise
f2_bright  dsb 1                         ; the brightness in f2_b0f and the line-16 unblank ($0F)
f2_bw      dsw 1                         ; (the brightness twice, for the fill)
f2_gb      dsw 1                         ; the gradient: the shown frame's table in $7F (rows of 4 B)
f2_gt      dsw 1                         ;   and ch5's HDMA table for it (rows 1-191)
f2_hen     dsw 1                         ; HDMAEN at line 35: $FF, or $DF when ch5 isn't armed (the gradient's, late)
f2_b80     dsb 128                       ; ch0's source: $80 per line
f2_b0f     dsb 128                       ; ch7's: $0F per line
.ENDS

.RAMSECTION ".hx_fv2_wram" BANK $7F SLOT 3
hx_fv2_code    dsb 3072                  ; the loop and its HDMA tables, copied here
hx_fv2_gbuf    dsb 1536                  ; the gradient's two tables (parity 0, 1): 192 rows of 0, 0, colour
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

; ---- the same, at a line held in a variable, plus n ----
.MACRO F2_ATV
        rep #$20
.accu 16
        lda #\3
        sta.w $4207
        lda.w \1
        clc
        adc #\2
        sta.w $4209
        sep #$20
.accu 8
        lda.w $4211
        lda.w $4211
_f2_atv\@:
        lda.w $4211
        bpl _f2_atv\@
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

; ---- F2_ATG at a line held in a variable ----
.MACRO F2_ATGV
        F2_VREAD
.accu 16
        cmp.w \1
        sep #$20
.accu 8
        bcs _f2_atgv\@
        F2_ATV \1, 0, \2
_f2_atgv\@:
.ENDM

; ---- V2's subtitle box from the port, into the band's lines, WH2/WH3 and
; channels 5-6's tables (A 16 in and out, DB 0). Out of range is no box ----
.MACRO F2_BOXREAD
        sep #$20
.accu 8
        lda.l $336000                    ; the port: the next byte
        sta.w f2_bxin
        lda.l $336000
        sta.w f2_bxin+1
        lda.l $336000
        sta.w f2_bxin+2
        lda.l $336000
        sta.w f2_bxin+3
        rep #$20
.accu 16
        stz.w f2_bxv
        lda #F2_TMON
        sta.w f2_tl
        lda #F2_TMOFF
        sta.w f2_bl
        lda #$00FF
        sta.w $2128                      ; WH2 > WH3: window 2 empty
        lda.w f2_bxin                    ; x: 8 <= x0 <= x1 <= 247, inside window 1
        and #$00FF
        cmp #8
        bcc _f2_bxr_tab\@
        sta.w f2_tmp
        lda.w f2_bxin+1
        and #$00FF
        cmp #248
        bcs _f2_bxr_tab\@
        cmp.w f2_tmp
        bcc _f2_bxr_tab\@
        lda.w f2_bxin+2                  ; t: 176.. (0 = none)
        and #$00FF
        cmp #F2_TMON
        bcc _f2_bxr_tab\@
        sta.w f2_tmp
        lda.w f2_bxin+3                  ; b: ..200, t + 4..
        and #$00FF
        cmp #F2_TMOFF+1
        bcs _f2_bxr_tab\@
        sec
        sbc.w f2_tmp
        cmp #4
        bcc _f2_bxr_tab\@
        lda.w f2_tmp
        sta.w f2_tl
        lda.w f2_bxin+3
        and #$00FF
        sta.w f2_bl
        lda #1
        sta.w f2_bxv
        sep #$20
.accu 8
        lda.w f2_bxin
        sta.w $2128                      ; WH2
        lda.w f2_bxin+1
        sta.w $2129                      ; WH3
_f2_bxr_tab\@:
        sep #$20
.accu 8
        lda.w f2_tl                      ; ch6: data lines 163..t-1
        sec
        sbc #163
        ora #$80
        sta.l hx_fv2_code + (f2_t6 - f2_src) + 3
        lda.w f2_bl                      ; t+1..b-1
        clc
        sbc.w f2_tl
        ora #$80
        sta.l hx_fv2_code + (f2_t6 - f2_src) + 9
        lda #205                         ; b+1..205
        sec
        sbc.w f2_bl
        ora #$80
        sta.l hx_fv2_code + (f2_t6 - f2_src) + 15
        rep #$20
.accu 16
.ENDM

; ---- ch6's math bytes at t: the box's if there is one and it is wanted,
; with the subtitles on (A 16, X 16) ----
.MACRO F2_BOXMATHSET
        lda.w hx_fv2_math                ; F2_MATH, or the families' subtract
        ldx.w f2_bxv
        beq _f2_bms\@
        ldx.w hx_fv2_box
        beq _f2_bms\@
        ldx.w hx_fv2_tmon
        cpx #F2_TM_ON
        bne _f2_bms\@
        lda #F2_BOXMATH
_f2_bms\@:
        sta.w f2_tmon+2
.ENDM

; ---- the band's state at a start: no box yet, lines 176 and 200 (A 16) ----
.MACRO F2_BOXINIT
        lda #F2_TMON
        sta.w f2_tl
        lda #F2_TMOFF
        sta.w f2_bl
        stz.w f2_bxv
        lda #F2_MASKON
        sta.w f2_tmon
        lda #F2_MASKOFF
        sta.w f2_tmoff
        lda.w hx_fv2_math                ; F2_MATH, or the families' subtract
        sta.w f2_tmon+2
        sta.w f2_tmoff+2
        lda #$00FF
        sta.w $2128                      ; window 2 empty
        sta.w f2_mp                      ; the moon: WH2 > WH3, none yet
        stz.w f2_mp+2
        stz.w f2_mp+4
        lda.w hx_fv2_moon
        beq _f2_bi\@
        lda #F2_MASKOFF                  ; the moon: BG2 masked on every line, t too
        sta.w f2_tmon
_f2_bi\@:
.ENDM

; ---- V2's moon bytes from the port, kept for the flip (A 16 in and out, DB 0) ----
.MACRO F2_MOONREAD
        sep #$20
.accu 8
        lda.l $336000
        sta.w f2_mp
        lda.l $336000
        sta.w f2_mp+1
        lda.l $336000
        sta.w f2_mp+2
        lda.l $336000
        sta.w f2_mp+3
        lda.l $336000
        sta.w f2_mp+4
        lda.l $336000
        sta.w f2_mp+5
        rep #$20
.accu 16
.ENDM

; ---- the moon at the flip: window 2, BG2's scroll (A 8, in the window) ----
.MACRO F2_MOONFLIP
        lda.w f2_mp
        sta.w $2128                      ; WH2
        lda.w f2_mp+1
        sta.w $2129                      ; WH3
        lda.w f2_mp+2
        sta.w $210F                      ; BG2HOFS, low then high
        lda.w f2_mp+3
        sta.w $210F
        lda.w f2_mp+4
        sta.w $2110                      ; BG2VOFS
        lda.w f2_mp+5
        sta.w $2110
.ENDM

; ---- the colour families (hx_fv2_fam, a 3D clip from tools/r3d_hxv.c on r3d_ref -fam; docs/3d-core.md):
; the light layer is subtracted (hx_fv2_math $A142: CGADSUB $A1, BG1 and the backdrop, BG3 taken away;
; CGWSEL $42, the main screen black outside colour window 1, the side columns), and each record carries
; 4 bytes after V2's runs (after the moon's 6): COLDATA's three writes ($20|r, $40|g, $80|b; BG3's
; transparent index, the brightest shade) and the master brightness. Read at V2 (A 16 in and out) ----
.MACRO F2_FAMREAD
        sep #$20
.accu 8
        lda.l $336000
        sta.w f2_fp
        lda.l $336000
        sta.w f2_fp+1
        lda.l $336000
        sta.w f2_fp+2
        lda.l $336000
        sta.w f2_fp+3
        rep #$20
.accu 16
.ENDM

; ---- and at the flip (A 8, X 16, in the window): COLDATA; a new brightness into ch7's unblank bytes
; (128, one a line) and the line-16 unblank. It changes seldom, so the fill is rare ----
.MACRO F2_FAMFLIP
        lda.w f2_fp
        sta.w $2132
        lda.w f2_fp+1
        sta.w $2132
        lda.w f2_fp+2
        sta.w $2132
        lda.w f2_fp+3
        cmp.w f2_bright
        beq _f2_ff_same\@
        sta.w f2_bright
        sta.w f2_bw
        sta.w f2_bw+1
        rep #$20
.accu 16
        phx
        lda.w f2_bw
        ldx #126
_f2_ff_fill\@:
        sta.w f2_b0f,x
        dex
        dex
        bpl _f2_ff_fill\@
        plx
        sep #$20
.accu 8
_f2_ff_same\@:
.ENDM

; ---- the gradient (hx_fv2_grad): arm channel 5 for this picture, in the window before line 16
; (A 8, X 16, DB 0). Its first line (the dummy, which the hardware may or may not transfer: its
; flag isn't set by a register write) is row 0, which the CPU writes too while the screen is still
; blank; then its table, rows 1-191, on lines 17-207's hblanks. Enabled at line 16, early.
; f2_hen: HDMAEN for the siphon's line 35 ----
.MACRO F2_GRADON
        lda #$FF
        sta.w f2_hen
        lda.w hx_fv2_grad
        beq _f2_go_no\@
        lda #$DF
        sta.w f2_hen
        rep #$20
.accu 16
        lda.w f2_gt
        sta.w $4358                      ; the table (bank $7F, $4354)
        lda.w f2_gb
        sta.w $4355                      ; the dummy line: row 0 (bank $7F, $4357)
        tax
        lda #$2143                       ; indirect, mode 3: $2121, $2121, $2122, $2122
        sta.w $4350
        sep #$20
.accu 8
        lda #$01
        sta.w $435A
        stz.w $2121                      ; row 0 by hand
        lda.l $7F0002,x
        sta.w $2122
        lda.l $7F0003,x
        sta.w $2122
        F2_AT F2_TOP, F2_HE
        lda #$20
        sta.w $420C                      ; channel 5 on
        lda #$FF
        sta.w f2_hen
_f2_go_no\@:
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
        F2_BOXINIT                       ; the band's bytes and lines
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
        sta.w f2_bright                  ; (A 16: and f2_bw's low byte) the brightness the table holds
        lda #(hx_fv2_gbuf & $FFFF)       ; the gradient: buffer 0, black until frame 0's flip
        sta.w f2_gb
        lda #(hx_fv2_code + (f2_tg0 - f2_src))
        sta.w f2_gt
        lda #$FFFF
        sta.w f2_hen
        ldx #0
        lda #0
-       sta.l hx_fv2_gbuf,x
        inx
        inx
        cpx #1536
        bne -
        sep #$20
.accu 8

        ; the registers the loop owns
        lda #$80
        sta.w $2115                      ; VRAM +1 after $2119
        stz.w $420C                      ; no HDMA
        lda.w hx_fv2_tmon                ; BG2 too, masked off the band (subtitles off: BG1 only)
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
        lda.w hx_fv2_grad
        beq +
        lda #$7F
        sta.w $4357                      ; the gradient's rows are in $7F (ch5 isn't the siphon's then)
+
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
        cmp #2
        beq f2_run_wr
        sep #$20
.accu 8
        stz.w $2121
        rep #$20
.accu 16
        lda #$2208                       ; fixed source, one register, $2122
        bra f2_run_go
f2_run_wr:                               ; target 2: the gradient's buffer in $7F
        lda.w hx_fv2_rv,x
        clc
        adc #(hx_fv2_gbuf & $FFFF)
        sta.w $2181
        sep #$20
.accu 8
        lda #$01
        sta.w $2183
        rep #$20
.accu 16
        lda #$8008                       ; fixed source, one register, $2180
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
        ; V2: the subtitle box follows its runs
        lda.w f2_act
        cmp #2
        beq +
        brl f2_nobox
+       lda.w hx_fv2_boxn
        bne +
        brl f2_nobox
+       lda.w hx_fv2_moon                ; a 3D clip's bytes (the moon's, the families'), or the box's
        ora.w hx_fv2_fam
        beq +
        brl f2_3db
+       F2_BOXREAD
        brl f2_nobox
f2_3db:
        lda.w hx_fv2_moon
        beq +
        F2_MOONREAD
+       lda.w hx_fv2_fam
        beq f2_nobox
        F2_FAMREAD
f2_nobox:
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
        beq +
        brl f2_noburst                ; (the flip grew past a short branch: the families' bytes)
+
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
        lda.w hx_fv2_moon
        beq +
        F2_MOONFLIP
+       lda.w hx_fv2_fam
        beq +
        F2_FAMFLIP
+       rep #$20
.accu 16
        lda.w hx_fv2_grad                ; the gradient: channel 5 to this frame's buffer
        beq ++
        lda #(hx_fv2_gbuf & $FFFF)
        ldy #(hx_fv2_code + (f2_tg0 - f2_src))
        ldx.w f2_par
        beq +
        lda #((hx_fv2_gbuf + 768) & $FFFF)
        ldy #(hx_fv2_code + (f2_tg1 - f2_src))
+       sta.w f2_gb
        sty.w f2_gt
++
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
        lda #$DF                         ; (late: ch5 isn't armed; the sky keeps the last row's colour)
        ldy.w hx_fv2_grad
        bne +
        lda #$FF
+       sta.w f2_hen
-       bit.w $4212                      ; out of any hblank we are in...
        bvs -
-       bit.w $4212                      ; ...and into the next
        bvc -
        bra f2_ub_go
f2_ub_wait:
        sep #$20
.accu 8
        F2_GRADON
        F2_AT F2_TOP, F2_HB
f2_ub_go:
        lda.w f2_bright                  ; $0F, or the families' brightness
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
        ldy.w hx_fv2_grad                ; (the gradient: ch5 is running, leave it)
        bne +
        lda #(hx_fv2_code + (f2_t5 - f2_src))
        sta.w $4358
        lda #f2_b80
        sta.w $4355
        lda #$1845
        sta.w $4350
        lda #$0001
        sta.w $435A                      ; (and $435B, unused)
+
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
        sta.w $436A
        sta.w $437A
        F2_AT F2_ON, F2_HE
        lda.w f2_hen                     ; $FF (ch5's gradient armed, or the siphon's), $DF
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
        ; ---- SELECT: the subtitle box on / off ----
        lda.w f2_cnt
        and #F2_K_SELECT
        beq +
        lda.w hx_fv2_box
        eor #1
        sta.w hx_fv2_box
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
        sep #$20
.accu 8
        sta.w $212C                      ; any time: BG2 shows on the band's lines only
        rep #$20
.accu 16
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
        ; ---- the subtitle band's writes: the masks and the box's math (ch6) ----
        F2_BOXMATHSET
        sep #$20
.accu 8
        lda.w f2_ran
        bne +
        brl f2_tm_cpu
+
        F2_ATV f2_tl, 0, F2_HE           ; ch6 writes at line t's hblank
        rep #$20
.accu 16
        lda #F2_CH6BAND
        sta.w $4360
        sep #$20
.accu 8
        F2_ATV f2_tl, 1, F2_HE
        rep #$20
.accu 16
        lda #F2_CH6DATA
        sta.w $4360
        sep #$20
.accu 8
        F2_ATV f2_bl, 0, F2_HE
        rep #$20
.accu 16
        lda #F2_CH6BAND
        sta.w $4360
        sep #$20
.accu 8
        F2_ATV f2_bl, 1, F2_HE
        rep #$20
.accu 16
        lda #F2_CH6DATA
        sta.w $4360
        sep #$20
.accu 8
        brl f2_window
f2_tm_cpu:
        F2_ATGV f2_tl, F2_HB             ; no HDMA: the CPU, in the hblank
        rep #$20
.accu 16
        lda.w f2_tmon
        sta.w $212E                      ; TMW, TSW
        lda.w f2_tmon+2
        sta.w $2130                      ; CGWSEL, CGADSUB
        sep #$20
.accu 8
        F2_ATGV f2_bl, F2_HB
        rep #$20
.accu 16
        lda.w f2_tmoff
        sta.w $212E
        lda.w f2_tmoff+2
        sta.w $2130
        sep #$20
.accu 8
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
        sta.w $2100                      ; left blanked: the letterbox lines,
                                         ; no longer blanked a frame, showed garbage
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
; ch6, 36-205, with the band's lines t and b in the middle (F2_BOXREAD
; rewrites the counts at +3, +9 and +15): here t = 176, b = 200
f2_t6:  .db $80|127                      ; data 36-162
        .dw $6000
        .db $80|13                       ; 163..t-1
        .dw $6000
        .db $01                          ; t: TMW, TSW, CGWSEL, CGADSUB
        .dw f2_tmon
        .db $80|23                       ; t+1..b-1
        .dw $6000
        .db $01                          ; b
        .dw f2_tmoff
        .db $80|5                        ; b+1..205
        .dw $6000
        .db 0
f2_t7:  .db $80|113                      ; unblank, lines 36-207
        .dw f2_b0f
        .db $80|59
        .dw f2_b0f
        .db $01                          ; line 208: blank, the window
        .dw f2_b80
        .db 0
; ch5 under the gradient (hx_fv2_grad): rows 1-191 of the shown frame's buffer
; (row 0 is the dummy line), on lines 17-207's hblanks; then the window's off
f2_tg0: .db $80|127
        .dw (hx_fv2_gbuf & $FFFF) + 4
        .db $80|64
        .dw (hx_fv2_gbuf & $FFFF) + 4 + 127 * 4
        .db 0
f2_tg1: .db $80|127
        .dw (hx_fv2_gbuf & $FFFF) + 768 + 4
        .db $80|64
        .dw (hx_fv2_gbuf & $FFFF) + 768 + 4 + 127 * 4
        .db 0
f2_src_end:

; ===================================================================
;  The 192hq mode under a game (hx_fmv_start): the loop above, split
;  into IRQs, so the game's code runs from PSRAM in between. No release:
;  the ARM fills the ring from its main loop (op 18, mailbox $2BC0, as
;  the 200 mode's background engine). Three IRQs a frame (H+V timer, NMI
;  off):
;
;    window, line 208   blank, the burst, the flip, a seek, the unblank at
;                       16, the siphon primed and on (to line 36); then
;                       the vblank handler's work (the pads, the frame
;                       count and hx_wait_vblank's release, ticks) and the
;                       housekeeping: the clock, the ring, the next burst
;    band on, line t-2  channel 6 to the band's registers for line t (or
;    band off, line b-2 b), or the CPU writes them itself with no siphon,
;                       polled to the dot. t, b = 176, 200, or the box's
;                       lines (see the loop)
;
;  The game gets lines 37 to t-1 and t+2 to b-1, less what the siphon's HDMA
;  takes from every line (about a fifth): some 8 ms a frame. Its rules
;  are stricter than the 200 mode's: no sprites (no VRAM is free and OAM
;  isn't uploaded); no PPU register, no DMA or HDMA at all (every channel
;  is the engine's); no sei. A window held off past the frame's end is
;  counted in hx_fv2_stale and the record starts again; a TM switch held
;  off past its line, in hx_fv2_tmlate (that frame's picture is torn).
;
;  The handler goes into hx_fmvbg_code (fmv.asm: the two modes' engines
;  never run together), through the same trampoline and vector.
; ===================================================================
.DEFINE FC_MBOX   $2BC0                  ; +0 used, +3 sub, +12 written, +15 ARM state
.DEFINE FC_VEC    $0033EE
.DEFINE FC_TICKS  $003C08
.DEFINE FC_HIRQ   10                     ; the window IRQ: ~300 dots of entry put it late in line 208; then wait for its hblank

; ---- the H+V timer two lines before a line held in a variable (A 8) ----
.MACRO FC_TIMERV
        rep #$20
.accu 16
        lda #\2
        sta.w $4207
        lda.w \1
        sec
        sbc #2
        sta.w $4209
        sep #$20
.accu 8
        lda.w $4211
        lda.w $4211
.ENDM

; ---- set the H+V timer to (line, H) and drop a stale flag (A 8 bit) ----
.MACRO FC_TIMER
        rep #$20
.accu 16
        lda #\2
        sta.w $4207
        lda #\1
        sta.w $4209
        sep #$20
.accu 8
        lda.w $4211
        lda.w $4211
.ENDM

; ---------------------------------------------------------------
;  void hx_fv2bg_begin(void)
;
;  C (hx_fmv_start) has filled hx_fv2_* as for the loop, set the PPU and
;  the port up and started op 18. Copies the HDMA tables (with the loop,
;  to where it keeps them) and the handler to WRAM, starts the state,
;  points the IRQ vector at it, and turns the timer on.
; ---------------------------------------------------------------
.accu 16
.index 16
hx_fv2bg_begin:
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
        ldx #0
-       lda.l fc_src,x
        sta.l hx_fmvbg_code,x
        inx
        cpx #(fc_src_end - fc_src)
        bne -
        sei
        phb
        lda #0
        pha
        plb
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
        stz.w hx_fv2_stale
        stz.w hx_fv2_tmlate
        stz.w hx_fv2_wins
        stz.w hx_fv2_bgstop
        stz.w fc_phase
        stz.w fc_end
        stz.w fc_rsync
        lda.w hx_fv2_sub
        sta.w fc_lsub
        lda.w hx_fv2_ring
        sta.w f2_saddr
        lda.w hx_fv2_ring+2
        sta.w f2_saddr+2
        F2_BOXINIT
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
        sta.w f2_bright                  ; (A 16: and f2_bw's low byte) the brightness the table holds
        stz.w FC_MBOX                    ; nothing consumed yet
        sep #$20
.accu 8
        lda #$80
        sta.w $2115
        stz.w $420C
        lda.w hx_fv2_tmon
        sta.w $212C
        lda #F2_TS
        sta.w $212D
        lda #$FF
        sta.w $4201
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
        ; the trampoline, and the vector pointed at it
        lda #$5C                         ; JML long
        sta.w fb_jml
        rep #$20
.accu 16
        lda #(hx_fmvbg_code + (fc_irq - fc_src))
        sta.w fb_jml+1
        sep #$20
.accu 8
        lda #$7F
        sta.w fb_jml+3
        rep #$20
.accu 16
        lda.l FC_VEC
        sta.w fb_oldirq
        lda #fb_jml
        sta.l FC_VEC
        sep #$20
.accu 8
        FC_TIMER F2_BOT, FC_HIRQ           ; the first IRQ: a window (with nothing to burst)
        lda #$31                         ; H+V timer, auto-joypad, no NMI
        sta.w $4200
        lda.w $4211
        lda #1
        sta.w hx_fmvbg_on
        stz.w hx_fmvbg_on+1
        plb
        plp
        cli
        rtl

; ---------------------------------------------------------------
;  void hx_fv2bg_end(void)
;
;  Stops the engine (hx_fmv_stop): it's asked to, and does it at the next
;  window, in its blank (a frame, at most), which it leaves on. If it never
;  gets there, it's stopped here.
; ---------------------------------------------------------------
hx_fv2bg_end:
        php
        sep #$20
.accu 8
        rep #$10
.index 16
        lda.l hx_fmvbg_on
        beq fc_e_done
        lda #1
        sta.l hx_fv2_bgstop
        ldy #16                          ; ~3 s
fc_e_outer:
        ldx #0
fc_e_inner:
        lda.l hx_fmvbg_on
        beq fc_e_done
        dex
        bne fc_e_inner
        dey
        bne fc_e_outer
        sei
        lda #$80
        sta.l $002100                    ; blanked, as at a clip's end
        lda #0
        sta.l $00420C
        lda #F2_TM_OFF
        sta.l $00212C
        lda.l hx_nmitimen
        sta.l $004200
        lda.l $004211
        rep #$20
.accu 16
        lda.l fb_oldirq
        sta.l FC_VEC
        lda #0
        sta.l hx_fmvbg_on
        sep #$20
.accu 8
fc_e_done:
        plp
        rtl

; ---------------------------------------------------------------
;  The handler, copied to WRAM. Position-independent; DB = 0 inside, no
;  direct page.
; ---------------------------------------------------------------
.accu 16
.index 16
fc_src:
fc_irq:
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
        brl fc_out                       ; not the timer
+       lda.w fc_phase
        bne +
        brl fc_window
+       cmp #1
        bne +
        brl fc_tmon
+       cmp #2
        bne +
        brl fc_tmoff
+       brl fc_unend

; ===================== the window =====================
.accu 8
fc_window:
        ; in time: lines 208-261. Later, the frame has wrapped and HDMA has
        ; started the siphon again from line 0: off with it, and the record
        ; starts again from its first pass, after a seek
        F2_VREAD
.accu 16
        cmp #F2_BOT
        bcs fc_w_open
        sep #$20
.accu 8
        stz.w $420C
        rep #$20
.accu 16
        inc.w hx_fv2_stale
        lda #1
        sta.w fc_rsync
        stz.w f2_st
        stz.w f2_act
        stz.w f2_plan
        stz.w f2_ran
        brl fc_to_window
fc_w_open:
.accu 16
        cmp #F2_BOT                      ; still line 208: blank in its hblank
        sep #$20
.accu 8
        bne +
-       bit.w $4212
        bvc -
+
        lda #$80
        sta.w $2100                      ; force blank (ch7 already did, with a siphon)
        ; then out of the hblank before HDMA goes off and the burst starts:
        ; line 208's HDMA runs at its start, and a burst on channel 0 begun
        ; on top of it lost whole frames (the chain ran one in 2.3 on the
        ; cart, and every missed window let HDMA run the siphon again from
        ; line 0: the picture mangled)
-       bit.w $4212
        bvs -
        rep #$20
.accu 16
        inc.w hx_fv2_wins                ; windows run (a missing one isn't stale: it never came)
        sep #$20
.accu 8
        stz.w $420C                      ; HDMA off across line 0
        lda.w hx_fv2_bgstop
        ora.w fc_end
        beq +
        brl fc_ending

+       rep #$20
.accu 16
        lda.w f2_act
        bne +
        brl fc_noburst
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
fc_run:
        lda.w f2_cnt
        beq fc_runs_done
        lda.w hx_fv2_rt,x
        bne fc_run_cg
        lda.w hx_fv2_rv,x
        sta.w $2116
        lda #$1809                       ; fixed source, two registers, $2118
        bra fc_run_go
fc_run_cg:
        sep #$20
.accu 8
        stz.w $2121
        rep #$20
.accu 16
        lda #$2208                       ; fixed source, one register, $2122
fc_run_go:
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
        bra fc_run
fc_runs_done:
.accu 16
        lda.w f2_act                     ; V2: the subtitle box follows its runs
        cmp #2
        beq +
        brl fc_nobox
+       lda.w hx_fv2_boxn
        bne +
        brl fc_nobox
+       lda.w hx_fv2_moon                ; a 3D clip's bytes (the moon's, the families'), or the box's
        ora.w hx_fv2_fam
        beq +
        brl fc_3db
+       F2_BOXREAD
        brl fc_nobox
fc_3db:
        lda.w hx_fv2_moon
        beq +
        F2_MOONREAD
+       lda.w hx_fv2_fam
        beq fc_nobox
        F2_FAMREAD
fc_nobox:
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
        beq +
        brl fc_noburst                ; (the flip grew past a short branch: the families' bytes)
+
        ; V0: the flip, and the record is finished
        inc.w f2_used
        inc.w hx_fv2_shown
        lda.w f2_par
        asl a
        tax
        sep #$20
.accu 8
        lda.w hx_fv2_flip,x
        sta.w $210B
        lda.w hx_fv2_flip+1,x
        sta.w $210C
        lda.w hx_fv2_moon
        beq +
        F2_MOONFLIP
+       lda.w hx_fv2_fam
        beq +
        F2_FAMFLIP
+       rep #$20
.accu 16
        lda.w f2_on
        bne fc_noburst
        sep #$20                         ; frame 0 is up: the sound starts
.accu 8
        lda.w hx_fv2_keys
        sta.w $3C95
        lda.w hx_fv2_keys+1
        sta.w $3C96
        rep #$20
.accu 16
        lda #2
        sta.w f2_on

fc_noburst:
.accu 16
        ; a skip, or starting a record again: the port goes to f2_n
        lda.w f2_seek
        ora.w fc_rsync
        beq fc_noseek
        lda.w f2_seek
        clc
        adc.w f2_used
        sta.w f2_used                    ; a skipped pair is done with too
        stz.w f2_seek
        stz.w fc_rsync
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
        sta.w $3C4D
        rep #$20
.accu 16
fc_noseek:

        ; unblank in line 16's hblank, or now if the burst ran late
        sep #$20
.accu 8
        F2_VREAD
.accu 16
        cmp #209
        bcs fc_ub_wait
        cmp #F2_TOP
        bcc fc_ub_wait
        beq +
        inc.w hx_fv2_late
+       sep #$20
.accu 8
-       bit.w $4212
        bvs -
-       bit.w $4212
        bvc -
        bra fc_ub_go
fc_ub_wait:
        sep #$20
.accu 8
        F2_AT F2_TOP, F2_HB
fc_ub_go:
        lda.w f2_bright                  ; $0F, or the families' brightness
        sta.w $2100

        ; ---- the siphon: prime the channels, HDMA on at line 35 ----
        stz.w f2_ran
        stz.w f2_ran+1
        lda.w f2_plan
        bne +
        brl fc_vbl
+       F2_VREAD
.accu 16
        cmp #F2_ON-2
        bcc +
        inc.w hx_fv2_sipmiss
        brl fc_vbl
+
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
        lda #$0040
        sta.w $4300
        lda #$1845
        sta.w $4310
        sta.w $4320
        sta.w $4330
        sta.w $4340
        sta.w $4350
        sta.w $4360
        lda #$0040
        sta.w $4370
        lda #F2_SCRATCH
        sta.w $2116
        sep #$20
.accu 8
        lda #$7F
        sta.w $4304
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
        lda.w f2_st
        asl a
        sta.w f2_tmp
        lda.w f2_n
        and #$0001
        ora.w f2_tmp
        asl a
        tax
        sep #$20
.accu 8
        F2_AT F2_SIP, F2_HE
        rep #$20
.accu 16
        lda.w hx_fv2_sv,x
        sta.w $2116

        ; ---- the vblank handler's work: the pads, the frame ----
fc_vbl:
        rep #$30
.accu 16
        ldx #0
fc_v_pad:
        lda.l hx_pad_held,x              ; new = held now and not before
        eor #$FFFF
        and.w $4218,x
        sta.l hx_pad_new,x
        lda.w $4218,x
        sta.l hx_pad_held,x
        inx
        inx
        cpx #8
        bne fc_v_pad
        lda.l FC_TICKS
        sta.l hx_vblank_ticks
        lda.l FC_TICKS+2
        sta.l hx_vblank_ticks+2
        lda.l hx_tick_gen
        inc a
        sta.l hx_tick_gen
        sep #$20
.accu 8
        lda.l hx_waiting
        bne fc_v_frame
        rep #$20
.accu 16
        lda.l hx_lag_frames              ; the game wasn't waiting: a lag frame
        inc a
        sta.l hx_lag_frames
        bra fc_hk
fc_v_frame:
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

; ---- housekeeping: the coming window's burst and the next picture's siphon ----
fc_hk:
.accu 16
        lda.w f2_n
        cmp.w hx_fv2_frames
        bcc +
        lda #1                           ; the last flip was this window: done
        sta.w fc_end
        brl fc_hk_sub
+
        lda.w f2_on
        bne +
        brl fc_noclock
+       cmp #2
        bne fc_clock
        lda #1
        sta.w f2_on
        brl fc_noclock
fc_clock:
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
        lda.w f2_tmp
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
fc_noclock:

        ; ---- records written; the ARM's run failed? ----
        sep #$20
.accu 8
        lda.w FC_MBOX+15
        bpl +
        rep #$20
.accu 16
        lda #1
        sta.w hx_fv2_timeout
        sta.w fc_end
        brl fc_hk_sub
+       rep #$20
.accu 16
-       lda.w FC_MBOX+12                 ; two equal reads (the ARM writes bytes)
        cmp.w FC_MBOX+12
        bne -
        sta.w f2_wr
        lda.w f2_used
        sta.w FC_MBOX                    ; what is finished, so it can refill
        lda.w f2_seek                    ; a seek pending: GRANT goes with it
        ora.w fc_rsync
        bne +
        lda.w f2_wr
        sec
        sbc.w f2_sbase
        bcs ++
+       lda #0
++      ldy.w f2_seek
        bne +
        ldy.w fc_rsync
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
        beq fc_hk_v0
        lda.w f2_ran
        and #$00FF
        bne +
        brl fc_hk_planned
+       lda.w f2_st
        inc a
        sta.w f2_act
        sta.w f2_st
        brl fc_hk_planned
fc_hk_v0:
        lda.w f2_on
        bne fc_hk_clock
        lda.w f2_wr                      ; frame 0: once the ring has filled
        cmp.w hx_fv2_prefill
        bcs fc_hk_due
        bra fc_hk_hold
fc_hk_clock:
        lda.w f2_heard+2
        cmp.w f2_due+2
        bcc fc_hk_hold
        bne fc_hk_due
        lda.w f2_heard
        cmp.w f2_due
        bcs fc_hk_due
fc_hk_hold:
        inc.w hx_fv2_waits
        brl fc_hk_planned
fc_hk_due:
        lda #3
        sta.w f2_act
        stz.w f2_st
        F2_ADVANCE
        lda.w f2_on
        bne +
        brl fc_hk_planned
+       lda.w hx_fv2_spf
        asl a
        clc
        adc.w f2_due
        sta.w f2_tmp
        lda.w f2_due+2
        adc #0
        sta.w f2_tmp+2                   ; tmp = due + 2 frames
        lda.w f2_heard+2
        cmp.w f2_tmp+2
        bcc fc_hk_noskip
        bne fc_hk_skip
        lda.w f2_heard
        cmp.w f2_tmp
        bcs fc_hk_skip
fc_hk_noskip:
        brl fc_hk_planned
fc_hk_skip:
        F2_ADVANCE
        F2_ADVANCE
        inc.w hx_fv2_skipped
        inc.w hx_fv2_skipped
        lda #2
        sta.w f2_seek
fc_hk_planned:
        stz.w f2_plan
        lda.w f2_st
        cmp #1
        beq fc_hk_sip
        cmp #2
        beq fc_hk_sub
        lda.w f2_n
        cmp.w hx_fv2_frames
        bcs fc_hk_sub
        cmp.w f2_wr
        bcc fc_hk_sip
        inc.w hx_fv2_stalls
        bra fc_hk_sub
fc_hk_sip:
        lda #1
        sta.w f2_plan

        ; ---- the game changed the subtitle track (hx_fmv_set_sub) ----
fc_hk_sub:
        rep #$20
.accu 16
        lda.w hx_fv2_sub
        cmp.w fc_lsub
        beq fc_hk_tm
        sta.w fc_lsub
        sep #$20
.accu 8
        sta.w FC_MBOX+3                  ; the ARM swaps the ring's subtitles to it
        rep #$20
.accu 16
        cmp #$00FF
        beq +
        lda #F2_TM_ON
        bra ++
+       lda #F2_TM_OFF                   ; off: BG2 never on
++      sta.w hx_fv2_tmon
        sep #$20
.accu 8
        sta.w $212C
        rep #$20
.accu 16
fc_hk_tm:
.accu 16
        F2_BOXMATHSET
        sep #$20
.accu 8
        lda #1
        sta.w fc_phase
        FC_TIMERV f2_tl, F2_HE
        brl fc_out

; ===================== the subtitle band's TM =====================
.accu 8
; The IRQ comes two lines early and the switch is then polled to the dot, as
; in the loop: the way in (the vector, the trampoline, the saves, the
; dispatch, the line check) is ~300 dots on the cart. A line early wasn't
; enough: the poll's target (t, H 40) had often just gone by when it was
; set, and it waited a whole frame (40% of windows lost, the siphon run
; again from line 0: the picture mangled, frames blank). Two lines early
; leaves a line spare. About three lines of the game's time each.
.accu 8
fc_tmon:
        F2_VREAD
.accu 16
        cmp.w f2_tl                      ; IRQ at t-2: t-2 or t-1 is in time
        sep #$20
.accu 8
        bcc +
        rep #$20                         ; held off past it: no switch this frame
.accu 16
        inc.w hx_fv2_tmlate
        sep #$20
.accu 8
        brl fc_tm1_done
+       lda.w f2_ran
        beq fc_tm1_cpu
        F2_ATV f2_tl, 0, F2_HE
        rep #$20
.accu 16
        lda #F2_CH6BAND
        sta.w $4360                      ; this line's entry goes to the band's registers
        sep #$20
.accu 8
        F2_ATV f2_tl, 1, F2_HE
        rep #$20
.accu 16
        lda #F2_CH6DATA
        sta.w $4360                      ; and back to VRAM
        sep #$20
.accu 8
        brl fc_tm1_done
fc_tm1_cpu:
        F2_ATV f2_tl, 0, F2_HB           ; no HDMA: the CPU, in line t's hblank
        rep #$20
.accu 16
        lda.w f2_tmon
        sta.w $212E                      ; TMW, TSW
        lda.w f2_tmon+2
        sta.w $2130                      ; CGWSEL, CGADSUB
        sep #$20
.accu 8
fc_tm1_done:
        lda #2
        sta.w fc_phase
        FC_TIMERV f2_bl, F2_HE
        brl fc_out

fc_tmoff:
        F2_VREAD
.accu 16
        cmp.w f2_bl
        sep #$20
.accu 8
        bcc +
        rep #$20
.accu 16
        inc.w hx_fv2_tmlate
        sep #$20
.accu 8
        brl fc_to_window
+       lda.w f2_ran
        beq fc_tm2_cpu
        F2_ATV f2_bl, 0, F2_HE
        rep #$20
.accu 16
        lda #F2_CH6BAND
        sta.w $4360
        sep #$20
.accu 8
        F2_ATV f2_bl, 1, F2_HE
        rep #$20
.accu 16
        lda #F2_CH6DATA
        sta.w $4360
        sep #$20
.accu 8
        brl fc_to_window
fc_tm2_cpu:
        F2_ATV f2_bl, 0, F2_HB
        rep #$20
.accu 16
        lda.w f2_tmoff
        sta.w $212E
        lda.w f2_tmoff+2
        sta.w $2130
        sep #$20
.accu 8
fc_to_window:
        sep #$20
.accu 8
        stz.w fc_phase
        FC_TIMER F2_BOT, FC_HIRQ
        brl fc_out

; ===================== the end =====================
; the window, blanked, HDMA off: the engine stops here and the screen stays
; blanked (unblanked, the letterbox lines nothing blanks any more showed
; garbage until the game's next screen)
.accu 8
fc_ending:
        lda #F2_TM_OFF
        sta.w $212C
fc_unend:
        lda.l hx_nmitimen                ; NMI and its vblank handler back
        sta.w $4200
        lda.w $4211
        rep #$20
.accu 16
        lda.w fb_oldirq
        sta.l FC_VEC
        stz.w hx_fmvbg_on
        sep #$20
.accu 8

fc_out:
        rep #$30
.accu 16
        plb
        ply
        plx
        pla
        rti
fc_src_end:

.ENDS
