; ============================================================
;  map.asm -- the overhead map: two scrolling layers of 16x16 tiles, the
;  animated tile block and streamed characters, on the video queue.
;
;  A frame is one call and everything in it is inline: both layers are the
;  same macro twice, and each DMA is written straight into the queue's chains
;  (gfx.asm), so nothing here calls anything. Direct page holds the variables
;  and DB is the chains' bank.
;
;  The tilemaps are 32x32 16x16 cells, 512 pixels each way. They hold a
;  window of the map, cells l..l+31 by t..t+31, kept around the camera and
;  clamped to the map, and tilemap slot (x & 31, y & 31) holds cell (x, y).
;  The window moves at most one cell a frame each way, so one row and one
;  column at most: a camera can do 16 pixels a frame for as long as it likes,
;  and a jump needs hx_map_goto. The map is one metatile a cell
;  (docs/map-format.md), as the offset of its record: the number times 8. The
;  record holds what each layer draws, so a strip is built for all three
;  layers at once, a read of the map and then one of the record for each,
;  into a buffer the DMA takes. It can wrap the tilemap, so it's one or two.
;
;  Bodies are positions in 13.3 fixed point, so velocities and positions are
;  one 16-bit add. A body is one point, its feet: hx-map grew everything solid
;  by the footprint, an oval, so that point being clear means all of it is.
;  hx_map_move
;  takes each axis alone, so walls are slid along. When an axis is blocked, a
;  table baked by the tool says what to add to the other: that's what steers a
;  body around a curve or a clipped corner, and a flat wall adds nothing.
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

.DEFINE HM_VMAP1   $0400                 ; BG1's tilemap, VRAM words
.DEFINE HM_VMAP2   $0800                 ; BG2's
.DEFINE HM_VCHR    $2000                 ; the tiles
.DEFINE HM_VOBJ    $6000                 ; sprites

.ENUM 0
hm_w        dw                           ; the map, in cells
hm_h        dw
hm_maxl     dw                           ; furthest a window goes: size - 32
hm_maxt     dw
hm_rstr     dw                           ; bytes between rows of the map
hm_fbank    dw                           ; where the file is
hm_on1      dw                           ; the layers there: nonzero for each
hm_on2      dw
hm_on3      dw                           ; BG3, in a zone with a bg3.png
hm_wl       dw                           ; the window: its left and top cells
hm_wt       dw
hm_rbk      dw                           ; the records' bank: they start it
hm_ra       dsb 4                        ; the records, bank:0000
hm_rb       dsb 4                        ; the attributes and actions
hm_sp       dsb 4                        ; a strip's first cell
hm_brow     dw                           ; this frame's row and column, + 1, while
hm_bcol     dw                           ;   their buffers wait for the vblank
hm_aofs     dw                           ; nonzero in a zone
hm_pal      dsb 3*18                     ; three palette timelines: see HP_*
hm_pgo      dw                           ; changes in this frame's list, * 2
hm_lhold    dw                           ; bit n: the game has liquid n, not its timeline
hm_bx_y     dw                           ; the box: its top line, 0-223
hm_bx_lines dw                           ; lines showing: 0 = hidden
hm_bx_show  dw                           ; 1 = tables wanted, 2 = turn it off
hm_bx_dirty dw                           ; its map changed
hm_bx_buf   dw                           ; the buffer being built, 0 or 1
hm_bx_t     dw                           ; its first table
hm_bx_y1    dw                           ; lines above it, as HDMA can count them
hm_bx_y2    dw
hm_bo       dsb 4                        ; a channel's values, outside the box
hm_bb       dsb 4                        ;   and inside it
hm_col      dw                           ; this layer's new column, + 1
hm_row      dw                           ; and row
hm_strips   dw                           ; nonzero: strips in this frame's list
hm_tsrc     dw                           ; the DMA being written: source
hm_tbl      dw                           ;   bank | length << 8
hm_tvram    dw                           ;   VRAM
hm_tmp      dw
hm_dv       dw                           ; a strip's DMAs: the first's slot, the second's
hm_dv2      dw
hm_d1       dw                           ;   bank | length << 8, the second 0 for none
hm_d2       dw
hm_dn       dw                           ;   the first's bytes
hm_aentry   dsb 8                        ; where each turn's chain is entered
hm_turn     dw                           ; this frame's turn, 0-3
hm_ticked   dw                           ; its animations ran
hm_tmp2     dw
hm_tp       dsb 4                        ; the file's header; the spare byte takes a word's write
hm_cp       dsb 4                        ; a cell's address
.ENDE

; Movement has this page's successor to itself
.ENUM 0
hb_tb       dsb 4                        ; a deflection table: page, then y << 4 | x
hb_cp       dsb 4                        ; the collision map, at a cell
hb_bt       dsb 4                        ; the body tables' distances, indexed by Y
hb_bd       dsb 4                        ; and the deflection this axis uses
hb_tsel     dw                           ; the bank of the table this axis uses
hb_th       dw                           ; the horizontal table's bank
hb_tv       dw                           ; and the vertical's
hb_rbk      dw                           ; the records' bank
hb_pxw      dw                           ; the map's size in pixels
hb_pxh      dw
hb_qx       dw                           ; a pixel to look at
hb_qy       dw
hb_hit      dw                           ; solid things found
hb_sum      dw                           ; what the table says to add, summed
hb_n        dw                           ; a body, * 2
hb_nx       dw                           ; where it's trying to go
hb_ny       dw
hb_cx       dw                           ; where it is
hb_cy       dw
hb_r        dw                           ; its radius
hb_tmp      dw
hb_i        dw
hb_entry    dw                           ; where hm_free enters the bodies
hb_rp       dsb 4                        ; a route's step
hb_bx       dsb 32                       ; bodies, in 13.3
hb_by       dsb 32
hb_lx       dsb 32                       ; each body's slide under way, by axis: 0 = none
hb_ly       dsb 32
hb_br       dsb 32                       ; radius in pixels: 0 = collides with no body
hb_reg      dsb 32                       ; its region, as an offset: $FFFF = none
hb_mask     dw                           ; the bodies near this move
hb_mp       dsb 4                        ; the regions' masks: y >> 6 << 8 | x >> 6 << 1
.ENDE

; Routes, the page after that: a step and the route's start for each body, and
; the frames left of its step
.ENUM 0
hr_ptr      dsb 64
hr_start    dsb 64
hr_left     dsb 32
.ENDE

; The animations, the page after that: 12 on each of the four turns. Each has
; a countdown, and everything else about it is in the file
.ENUM 0
ha_left     dsb 96                       ; turns of its own until it changes
ha_p        dsb 96                       ; its next timeline entry, in the records' bank
ha_tp       dsb 4
ha_rp       dsb 4                        ; its record
ha_spn      dsb 4                        ; its DMAs
ha_recs     dw                           ; where the records start
ha_n        dw                           ; this animation, * 2
ha_src      dw                           ; its frame
ha_bk       dw
ha_cnt      dw                           ; DMAs still to write
ha_v        dw
ha_s        dw
ha_tmp      dw
ha_tmp2     dw
.ENDE

; Characters, the page after that: 32, in four groups of 8. A group's whole
; frame goes on one vblank, so the group moves in unison, and 1, 2 or 4 phases
; say how often its turn comes
.ENUM 0
hc_src      dsb 64
hc_bk       dsb 64
hc_on       dsb 8                        ; by group, bit n: its character n has a frame
hc_cur      dw                           ; the group going now
hc_now      dw                           ; a character that can't wait, + 1
hc_phase    dw                           ; phases - 1
hc_s        dw
hc_b        dw
hc_v        dw
hc_tmp      dw
hc_pmask    dw                           ; pages: a flip waits for these turn bits. 0 = off
hc_hide     dw                           ; the hidden page's first group, * 2: 0 or 4
hc_page     dw                           ; the page showing, as tile bit 7: 0 or 128
hc_sent     dsb 4                        ; by group of the page: went to the hidden one
hc_flip     dw                           ; a flip is waiting
hc_ff       dw                           ; its first slot
hc_fc       dw                           ; how many
.ENDE

.DEFINE HP_P     0                       ; its next entry
.DEFINE HP_START 4                       ; its first
.DEFINE HP_END   8                       ; bytes of timeline
.DEFINE HP_DONE  10                      ; bytes of it read
.DEFINE HP_LEFT  12                      ; vblanks until it changes; 0 = none
.DEFINE HP_FIRST 14                      ; its first colour
.DEFINE HP_LEN   16                      ; bytes in a state

.DEFINE HM_VM3 $0000                    ; BG3's tilemap, in a zone

.BASE $00
.RAMSECTION ".hx_map_vars" BANK 0 SLOT 1 ALIGN 256
hx_map_dp         dsb 256+hb_bx          ; five pages: the map's, movement's, routes', animations', characters'
hx_map_bx         dsb 32                 ;   hb_bx and hb_by, named for hx_map.h's macros
hx_map_by         dsb 32
hx_map_dp_end     dsb 1280-256-hb_bx-64
.ENDS

; each row of the map: its address, low word then bank. Then the strips being
; built: a row of each layer, then a column of each, 32 cells
.RAMSECTION ".hx_map_rows" BANK $7F SLOT 3
hx_map_rows       dsb 512*4
hx_map_strip      dsb 64                 ; a row of BG1: real labels, since a .DEFINE of
hx_map_r2         dsb 64                 ;   one loses its bank in a long address
hx_map_r3         dsb 64
hx_map_c1         dsb 64
hx_map_c2         dsb 64
hx_map_c3         dsb 64
.ENDS

.RAMSECTION ".hx_box_cv" BANK $7F SLOT 3
hx_box_cv         dsb 7*480              ; the text's canvas: 7 rows of 30 2-bpp characters
hx_box_drawn      dsb 7*30               ; each character: 1 once drawn on since its row was cleared
.ENDS

.DEFINE HX_BOX_SEAT_L 1                 ; hx_box_side's bits: a face on the left, on the right
.DEFINE HX_BOX_SEAT_R 2

.RAMSECTION ".hx_box_vars" BANK 0 SLOT 1
hx_box_fine       dsw 1                  ; the text's fine scroll, 0-7
hx_box_side       dsw 1                  ; the faces showing: HX_BOX_SEAT_L | HX_BOX_SEAT_R
hx_box_top        dsw 1                  ; the ring's row at the top of the box
hx_box_fbank      dsw 1                  ; the font's bank
hx_box_dmin       dsb 8                  ; each ring row's columns to send: dmin > dmax, none
hx_box_dmax       dsb 8
hx_box_seg        dsw 6                  ; the scroll's three parts: lines, value
hx_box_dp         dsb 32                 ; hx_box_glyph's direct page
.ENDS

; hx_box_glyph's direct page
.ENUM 0
bg_gp       dsb 4                        ; the glyph's record
bg_c        dw                           ; its first column
bg_nc       dw                           ; columns it reaches
bg_col      dw                           ; that column's place in a row
bg_yy       dw                           ; the ring line being drawn
bg_j        dw
bg_sh       dw
bg_t0       db                           ; a row's text and shadow, shifted: three bytes each
bg_t1       db
bg_t2       db
bg_s0       db
bg_s1       db
bg_s2       db
bg_adv      dw
.ENDE

.RAMSECTION ".hx_box_ram" BANK $7F SLOT 3
hx_box_map        dsb 576                ; the box's tilemap, 9 rows: border, the ring's 7, border
hx_box_tab        dsb 2*4*40             ; TM/TS, BG3SC, BGMODE, BG3 scroll: two buffers
hx_box_grad       dsb 2*272              ; head, 64 lines of fill colour, end: two buffers
.ENDS

.BASE $C0
.SECTION "hx_map" SEMIFREE ORG ORG_0

.accu 16
.index 16

; ---- one DMA, written into a chain: hm_tsrc, hm_tbl, hm_tvram ----
; \1 the chain's entry in hx_vq_o, \2 its slot size, \3 where its load of the
; source starts in the slot
.MACRO VQ_PATCH
        lda.l hx_vq_o+\1
        sec
        sbc #\2
        sta.l hx_vq_o+\1
        tax
        lda.b hm_tsrc
        sta.w hx_vq_code+\3+1,x
        lda.b hm_tbl
        sta.w hx_vq_code+\3+6,x
        lda.b hm_tvram
        sta.w hx_vq_code+\3+11,x
.ENDM

; ---- the window follows a camera: \1 and \2 its x and y on the stack. Leaves
; hm_col and hm_row the new column and row, + 1, or 0 for none ----
.MACRO HM_WINDOW
        stz.b hm_col
        stz.b hm_row
        lda \1,s
        lsr a
        lsr a
        lsr a
        lsr a
        sec
        sbc #8
        bcs +
        lda #0
+       cmp.b hm_maxl
        bcc +
        lda.b hm_maxl
+       cmp.b hm_wl
        beq _hmw_x\@
        bcc +
        lda.b hm_wl                      ; right: the new column is on the far side
        inc a
        sta.b hm_wl
        clc
        adc #32
        sta.b hm_col
        bra _hmw_x\@
+       lda.b hm_wl                      ; left: the new column is the window's edge
        sta.b hm_col
        dec a
        sta.b hm_wl
_hmw_x\@:
        lda \2,s
        lsr a
        lsr a
        lsr a
        lsr a
        sec
        sbc #7
        bcs +
        lda #0
+       cmp.b hm_maxt
        bcc +
        lda.b hm_maxt
+       cmp.b hm_wt
        beq _hmw_y\@
        bcc +
        lda.b hm_wt
        inc a
        sta.b hm_wt
        clc
        adc #32
        sta.b hm_row
        bra _hmw_y\@
+       lda.b hm_wt
        sta.b hm_row
        dec a
        sta.b hm_wt
_hmw_y\@:
.ENDM

; ---- a strip's two DMAs, before and after the tilemap's wrap: hm_d1 and hm_d2
; bank | length << 8, hm_d2 0 for no wrap, hm_dn the first's bytes, hm_dv and
; hm_dv2 their slots. \1 the layer's buffer, \2 its tilemap, \3 its flag, \4 the
; chain, \5 its slot size, \6 where its load of the source starts ----
.MACRO HM_STRIPDMA
        lda.b \3
        beq _hmsd\@
        lda #\1
        sta.b hm_tsrc
        lda.b hm_d1
        sta.b hm_tbl
        lda.b hm_dv
        clc
        adc #\2
        sta.b hm_tvram
        VQ_PATCH \4, \5, \6
        lda.b hm_d2
        beq _hmsd\@
        sta.b hm_tbl
        lda #\1
        clc
        adc.b hm_dn
        sta.b hm_tsrc
        lda.b hm_dv2
        clc
        adc #\2
        sta.b hm_tvram
        VQ_PATCH \4, \5, \6
_hmsd\@:
.ENDM

; ---- hm_d1, hm_d2 and hm_dn from A, the cells before the wrap's start ----
.MACRO HM_SPLIT
        tay
        eor #31
        inc a                            ; 32 - that: the first DMA's cells
        asl a
        sta.b hm_dn
        xba
        ora #:hx_map_strip
        sta.b hm_d1
        stz.b hm_d2
        tya
        beq +
        asl a
        xba
        ora #:hx_map_strip
        sta.b hm_d2
+
.ENDM

; ---- hm_sp = row A's address, + the cell in hm_tmp * 2 ----
.MACRO HM_STRIP_AT
        asl a
        asl a
        tax
        lda.b hm_tmp
        asl a
        clc
        adc.l hx_map_rows,x
        sta.b hm_sp
        lda.l hx_map_rows+2,x
        adc #0
        sta.b hm_sp+2
.ENDM

; a scroll register's two bytes; x & $3FF on the way: the map repeats anyway
.MACRO HM_SCROLL
        lda \2,s
.IF \3 == 1
        dec a                            ; y - 1: line 0 of the tilemap is the top line
.ENDIF
        sep #$20
.accu 8
        sta.l hx_vq_sc_l+\1
        xba
        and #$03
        sta.l hx_vq_sc_h+\1
        rep #$20
.accu 16
.ENDM

; ---- an animation's countdown: exactly 10 bytes, so a chain can be entered
; partway. \1 the turn, \2 its place on it ----
.MACRO HA_TICK
        dec.b ha_left+(\1*12+\2)*2
        bne _hat\@
        ldx #(\1*12+\2)*2
        jsr hm_anim_step
_hat\@:
.ENDM

.MACRO HA_CHAIN
        HA_TICK \1, 11
        HA_TICK \1, 10
        HA_TICK \1, 9
        HA_TICK \1, 8
        HA_TICK \1, 7
        HA_TICK \1, 6
        HA_TICK \1, 5
        HA_TICK \1, 4
        HA_TICK \1, 3
        HA_TICK \1, 2
        HA_TICK \1, 1
        HA_TICK \1, 0
.ENDM

; ---- the chain's entry for turn \1: the record count is at 124 in the file ----
.MACRO HA_ENTRY
        ldy #124+\1*2
        lda [hm_tp],y
        sta.b hm_tmp
        asl a
        asl a
        clc
        adc.b hm_tmp
        asl a                            ; each has 10 bytes of chain
        sta.b hm_tmp
        lda #\2
        sec
        sbc.b hm_tmp
        sta.b hm_aentry+\1*2
.ENDM

; ---- a palette timeline, \1 bytes into hm_pal ----
.MACRO HM_PAL
        lda.b hm_pal+\1+HP_LEFT
        bne +
        brl _hmp_out\@
+       dec a
        sta.b hm_pal+\1+HP_LEFT
        beq +
        brl _hmp_out\@
+
        lda [hm_pal+\1+HP_P]
        sta.b hm_cp
        ldy #2
        lda [hm_pal+\1+HP_P],y
        clc
        adc.b hm_fbank
        sta.b hm_cp+2
        ldy #4
        lda [hm_pal+\1+HP_P],y
        sta.b hm_pal+\1+HP_LEFT
        lda.b hm_pal+\1+HP_FIRST
        cmp #12
        bcs _hmp_up\@
        ; a liquid: into the table, unless the game has it
        lsr a
        and #$0006
        tax
        lda.l hx_map_bits,x
        and.b hm_lhold
        bne _hmp_next\@
        lda.b hm_pal+\1+HP_FIRST
        asl a
        tax
_hmp_copy\@:
        ldy #0
-       lda [hm_cp],y
        sta.l hx_palette,x
        inx
        inx
        iny
        iny
        cpy.b hm_pal+\1+HP_LEN
        bne -
        bra _hmp_next\@
_hmp_up\@:
        ; other colours: their own upload, unless the whole palette goes up
        lda.l hx_pal_bytes
        cmp #25
        bcc +
        lda.b hm_pal+\1+HP_FIRST
        asl a
        tax
        bra _hmp_copy\@
+       ldx.b hm_pgo
        lda.b hm_cp
        sta.l hx_pal_src,x
        lda.b hm_cp+2
        sta.l hx_pal_bank,x
        lda.b hm_pal+\1+HP_FIRST
        sta.l hx_pal_idx,x
        lda.b hm_pal+\1+HP_LEN
        sta.l hx_pal_len,x
        inx
        inx
        stx.b hm_pgo
_hmp_next\@:
        lda.b hm_pal+\1+HP_DONE
        clc
        adc #6
        cmp.b hm_pal+\1+HP_END
        bcc +
        lda.b hm_pal+\1+HP_START
        sta.b hm_pal+\1+HP_P
        lda.b hm_pal+\1+HP_START+2
        sta.b hm_pal+\1+HP_P+2
        stz.b hm_pal+\1+HP_DONE
        bra _hmp_out\@
+       sta.b hm_pal+\1+HP_DONE
        lda.b hm_pal+\1+HP_P
        clc
        adc #6
        sta.b hm_pal+\1+HP_P
_hmp_out\@:
.ENDM

; ---- the same timeline from the file: \1 into hm_pal, \2 its header's offset ----
.MACRO HM_PAL_SETUP
        stz.b hm_pal+\1+HP_LEFT
        stz.b hm_pal+\1+HP_DONE
        ldy #\2+4
        lda [hm_tp],y
        beq _hmps_out\@
        sta.b hm_tmp
        asl a
        clc
        adc.b hm_tmp
        asl a
        sta.b hm_pal+\1+HP_END
        ldy #\2+6
        lda [hm_tp],y
        sta.b hm_pal+\1+HP_FIRST
        ldy #\2+8
        lda [hm_tp],y
        sta.b hm_pal+\1+HP_LEN
        ldy #\2
        lda [hm_tp],y
        sta.b hm_pal+\1+HP_START
        sta.b hm_pal+\1+HP_P
        ldy #\2+2
        lda [hm_tp],y
        clc
        adc.b hm_fbank
        sta.b hm_pal+\1+HP_START+2
        sta.b hm_pal+\1+HP_P+2
        ldy #4
        lda [hm_pal+\1+HP_P],y
        sta.b hm_pal+\1+HP_LEFT
        lda.b hm_pal+\1+HP_END
        cmp #12
        bcc _hmps_out\@
        lda #6
        sta.b hm_pal+\1+HP_DONE
        lda.b hm_pal+\1+HP_P
        clc
        adc #6
        sta.b hm_pal+\1+HP_P
_hmps_out\@:
.ENDM

; ---------------------------------------------------------------
;  u16 hx_map_frame(u16 x1, u16 y1, u16 x2, u16 y2)
;
;  Builds this frame's list: strips, animations that change, the scroll.
;  Each layer has its own camera, in map pixels. Then any hx_map_char and
;  hx_map_set, then hx_map_end. Returns 1 if last frame's list is still
;  waiting for a release, and does nothing: call it again next frame.
;    after php, phb, phd: 8,s x1   10,s y1   12,s x2   14,s y2
; ---------------------------------------------------------------
hx_map_frame:
        php
        rep #$30
        lda.l hx_vq_go
        and #$00FF
        beq +
        lda #1
        sta.b tcc__r0
        plp
        rtl
+       phb
        phd
        lda #hx_map_dp
        tcd
        sep #$20
.accu 8
        lda #:hx_vq_code
        pha
        plb
        lda #0
        sta.l hx_vq_opts                 ; hx_map_end arms it, with the scroll
        rep #$20
.accu 16
        lda #VQ_L_TAIL                   ; hx_vq_begin, inline: every chain empty
        sta.l hx_vq_o
        lda #VQ_C_TAIL
        sta.l hx_vq_o+2
        lda #VQ_S_TAIL
        sta.l hx_vq_o+4
        stz.b hm_strips
        stz.b hm_brow
        stz.b hm_bcol

        ; one window for the three layers, on the ground's camera
        HM_WINDOW 12, 14
        lda.b hm_col
        bne +
        brl hm_frame_nocol
+       sta.b hm_bcol
        sta.b hm_strips
        dec a
        sta.b hm_tmp                     ; its cell
        lda.b hm_wt
        HM_STRIP_AT
        jsr hm_strip_col
        lda.b hm_tmp
        and #31
        sta.b hm_dv2                     ; its slot, at the tilemap's top
        lda.b hm_wt
        and #31
        pha
        asl a
        asl a
        asl a
        asl a
        asl a
        ora.b hm_dv2
        sta.b hm_dv
        pla
        HM_SPLIT
        HM_STRIPDMA hx_map_c1, HM_VMAP1, hm_on1, 2, VQ_C_SIZE, 6
        HM_STRIPDMA hx_map_c2, HM_VMAP2, hm_on2, 2, VQ_C_SIZE, 6
        HM_STRIPDMA hx_map_c3, HM_VM3, hm_on3, 2, VQ_C_SIZE, 6
hm_frame_nocol:
        lda.b hm_row
        bne +
        brl hm_frame_norow
+       sta.b hm_brow
        sta.b hm_strips
        dec a
        pha
        lda.b hm_wl
        sta.b hm_tmp
        lda 1,s
        HM_STRIP_AT
        jsr hm_strip_row
        pla
        and #31
        asl a
        asl a
        asl a
        asl a
        asl a
        sta.b hm_dv2                     ; its slot row, at the tilemap's left
        lda.b hm_wl
        and #31
        pha
        ora.b hm_dv2
        sta.b hm_dv
        pla
        HM_SPLIT
        HM_STRIPDMA hx_map_strip, HM_VMAP1, hm_on1, 4, VQ_S_SIZE, 0
        HM_STRIPDMA hx_map_r2, HM_VMAP2, hm_on2, 4, VQ_S_SIZE, 0
        HM_STRIPDMA hx_map_r3, HM_VM3, hm_on3, 4, VQ_S_SIZE, 0
hm_frame_norow:

        HM_SCROLL 0, 8, 0
        HM_SCROLL 1, 10, 1
        HM_SCROLL 2, 12, 0
        HM_SCROLL 3, 14, 1
        lda.b hm_on3
        beq +
        HM_SCROLL 4, 12, 0
        HM_SCROLL 5, 14, 1
+

        ; ---- the animations of this turn ----
        ; A text upload takes vblank too, so everything holds a vblank, together
        stz.b hm_ticked
        lda.l hx_stage_ready
        and #$00FF
        beq +
        brl hx_map_noblock
+       inc.b hm_ticked
        lda.b hm_turn
        asl a
        tax
        lda.b hm_aentry,x
        sta.b hm_tmp
        lda #hx_map_dp+768
        tcd
        jmp (hx_map_dp+hm_tmp)           ; none: straight to the end
        HA_CHAIN 0
hm_ae0: brl hm_anim_done
        HA_CHAIN 1
hm_ae1: brl hm_anim_done
        HA_CHAIN 2
hm_ae2: brl hm_anim_done
        HA_CHAIN 3
hm_ae3:
hm_anim_done:
        lda #hx_map_dp
        tcd
hx_map_noblock:

        ; ---- the palettes: as an animation, and small ----
        HM_PAL 0
        HM_PAL 18
        HM_PAL 36
        pld
        plb
        lda #0
        sta.b tcc__r0
        plp
        rtl

; ---- animation X/2's frame changes ----
; Direct page is the animations', the data bank the chains'. Writes each DMA of
; the frame into a chain. hx-map has seen that a turn's fit.
hm_anim_step:
        stx.b ha_n
        txa
        asl a
        asl a
        asl a
        clc
        adc.b ha_recs
        sta.b ha_rp
        ldx.b ha_n
        lda.b ha_p,x
        sta.b ha_tp
        lda [ha_tp]
        sta.b ha_src
        ldy #2
        lda [ha_tp],y
        clc
        adc.l hx_map_dp+hm_fbank
        sta.b ha_bk
        ldy #4
        lda [ha_tp],y
        sta.b ha_left,x
        lda.b ha_tp                      ; the next entry, wrapping
        clc
        adc #6
        ldy #6
        cmp [ha_rp],y
        bcc +
        ldy #4
        lda [ha_rp],y
+       sta.b ha_p,x
        ldy #8
        lda [ha_rp],y
        sta.b ha_spn
        ldy #2
        lda [ha_rp],y
        sta.b ha_cnt
        ldy #0
ha_span:
        lda [ha_spn],y
        sta.b ha_v
        iny
        iny
        lda [ha_spn],y
        clc
        adc.b ha_src
        sta.b ha_s
        iny
        iny
        lda [ha_spn],y
        iny
        iny
        cmp #256
        bcs ha_large
        xba                              ; bank | length << 8
        ora.b ha_bk
        sta.b ha_tmp
        lda.l hx_vq_o+4
        sec
        sbc #VQ_S_SIZE
        sta.l hx_vq_o+4
        tax
        lda.b ha_s
        sta.w hx_vq_code+1,x
        lda.b ha_tmp
        sta.w hx_vq_code+6,x
        lda.b ha_v
        sta.w hx_vq_code+11,x
        dec.b ha_cnt
        bne ha_span
        rts
ha_large:
        xba
        sta.b ha_tmp2                    ; length, its bytes swapped
        and #$FF00
        ora.b ha_bk
        sta.b ha_tmp
        lda.b ha_tmp2
        and #$00FF
        sta.b ha_tmp2
        lda.l hx_vq_o
        sec
        sbc #VQ_L_SIZE
        sta.l hx_vq_o
        tax
        lda.b ha_s
        sta.w hx_vq_code+1,x
        lda.b ha_tmp
        sta.w hx_vq_code+6,x
        lda.b ha_tmp2
        sta.w hx_vq_code+11,x
        lda.b ha_v
        sta.w hx_vq_code+16,x
        dec.b ha_cnt
        bne ha_span
        rts

; ---- a strip of the map into the buffers, every layer at once: hm_sp its
; first cell. Direct page is the map's, and the data bank the records': a
; cell's number is its record's offset, so X reads each layer's entry. A row's
; cells are 2 bytes apart and a column's a row apart. Takes X and Y ----
hm_strip_row:
        phb
        sep #$20
.accu 8
        lda.b hm_rbk
        pha
        plb
        rep #$20
.accu 16
        ldy #0
        lda.b hm_on3
        beq hm_row2
        brl hm_row3
hm_strip_col:
        phb
        sep #$20
.accu 8
        lda.b hm_rbk
        pha
        plb
        rep #$20
.accu 16
        ldy #0
        lda.b hm_on3
        bne +
        brl hm_col2
+       brl hm_col3
hm_row2:
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+0
        lda.w $0002,x
        sta.l hx_map_r2+0
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+2
        lda.w $0002,x
        sta.l hx_map_r2+2
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+4
        lda.w $0002,x
        sta.l hx_map_r2+4
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+6
        lda.w $0002,x
        sta.l hx_map_r2+6
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+8
        lda.w $0002,x
        sta.l hx_map_r2+8
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+10
        lda.w $0002,x
        sta.l hx_map_r2+10
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+12
        lda.w $0002,x
        sta.l hx_map_r2+12
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+14
        lda.w $0002,x
        sta.l hx_map_r2+14
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+16
        lda.w $0002,x
        sta.l hx_map_r2+16
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+18
        lda.w $0002,x
        sta.l hx_map_r2+18
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+20
        lda.w $0002,x
        sta.l hx_map_r2+20
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+22
        lda.w $0002,x
        sta.l hx_map_r2+22
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+24
        lda.w $0002,x
        sta.l hx_map_r2+24
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+26
        lda.w $0002,x
        sta.l hx_map_r2+26
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+28
        lda.w $0002,x
        sta.l hx_map_r2+28
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+30
        lda.w $0002,x
        sta.l hx_map_r2+30
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+32
        lda.w $0002,x
        sta.l hx_map_r2+32
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+34
        lda.w $0002,x
        sta.l hx_map_r2+34
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+36
        lda.w $0002,x
        sta.l hx_map_r2+36
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+38
        lda.w $0002,x
        sta.l hx_map_r2+38
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+40
        lda.w $0002,x
        sta.l hx_map_r2+40
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+42
        lda.w $0002,x
        sta.l hx_map_r2+42
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+44
        lda.w $0002,x
        sta.l hx_map_r2+44
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+46
        lda.w $0002,x
        sta.l hx_map_r2+46
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+48
        lda.w $0002,x
        sta.l hx_map_r2+48
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+50
        lda.w $0002,x
        sta.l hx_map_r2+50
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+52
        lda.w $0002,x
        sta.l hx_map_r2+52
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+54
        lda.w $0002,x
        sta.l hx_map_r2+54
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+56
        lda.w $0002,x
        sta.l hx_map_r2+56
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+58
        lda.w $0002,x
        sta.l hx_map_r2+58
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+60
        lda.w $0002,x
        sta.l hx_map_r2+60
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+62
        lda.w $0002,x
        sta.l hx_map_r2+62
        plb
        rts
hm_row3:
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+0
        lda.w $0002,x
        sta.l hx_map_r2+0
        lda.w $0004,x
        sta.l hx_map_r3+0
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+2
        lda.w $0002,x
        sta.l hx_map_r2+2
        lda.w $0004,x
        sta.l hx_map_r3+2
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+4
        lda.w $0002,x
        sta.l hx_map_r2+4
        lda.w $0004,x
        sta.l hx_map_r3+4
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+6
        lda.w $0002,x
        sta.l hx_map_r2+6
        lda.w $0004,x
        sta.l hx_map_r3+6
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+8
        lda.w $0002,x
        sta.l hx_map_r2+8
        lda.w $0004,x
        sta.l hx_map_r3+8
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+10
        lda.w $0002,x
        sta.l hx_map_r2+10
        lda.w $0004,x
        sta.l hx_map_r3+10
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+12
        lda.w $0002,x
        sta.l hx_map_r2+12
        lda.w $0004,x
        sta.l hx_map_r3+12
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+14
        lda.w $0002,x
        sta.l hx_map_r2+14
        lda.w $0004,x
        sta.l hx_map_r3+14
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+16
        lda.w $0002,x
        sta.l hx_map_r2+16
        lda.w $0004,x
        sta.l hx_map_r3+16
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+18
        lda.w $0002,x
        sta.l hx_map_r2+18
        lda.w $0004,x
        sta.l hx_map_r3+18
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+20
        lda.w $0002,x
        sta.l hx_map_r2+20
        lda.w $0004,x
        sta.l hx_map_r3+20
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+22
        lda.w $0002,x
        sta.l hx_map_r2+22
        lda.w $0004,x
        sta.l hx_map_r3+22
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+24
        lda.w $0002,x
        sta.l hx_map_r2+24
        lda.w $0004,x
        sta.l hx_map_r3+24
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+26
        lda.w $0002,x
        sta.l hx_map_r2+26
        lda.w $0004,x
        sta.l hx_map_r3+26
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+28
        lda.w $0002,x
        sta.l hx_map_r2+28
        lda.w $0004,x
        sta.l hx_map_r3+28
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+30
        lda.w $0002,x
        sta.l hx_map_r2+30
        lda.w $0004,x
        sta.l hx_map_r3+30
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+32
        lda.w $0002,x
        sta.l hx_map_r2+32
        lda.w $0004,x
        sta.l hx_map_r3+32
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+34
        lda.w $0002,x
        sta.l hx_map_r2+34
        lda.w $0004,x
        sta.l hx_map_r3+34
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+36
        lda.w $0002,x
        sta.l hx_map_r2+36
        lda.w $0004,x
        sta.l hx_map_r3+36
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+38
        lda.w $0002,x
        sta.l hx_map_r2+38
        lda.w $0004,x
        sta.l hx_map_r3+38
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+40
        lda.w $0002,x
        sta.l hx_map_r2+40
        lda.w $0004,x
        sta.l hx_map_r3+40
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+42
        lda.w $0002,x
        sta.l hx_map_r2+42
        lda.w $0004,x
        sta.l hx_map_r3+42
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+44
        lda.w $0002,x
        sta.l hx_map_r2+44
        lda.w $0004,x
        sta.l hx_map_r3+44
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+46
        lda.w $0002,x
        sta.l hx_map_r2+46
        lda.w $0004,x
        sta.l hx_map_r3+46
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+48
        lda.w $0002,x
        sta.l hx_map_r2+48
        lda.w $0004,x
        sta.l hx_map_r3+48
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+50
        lda.w $0002,x
        sta.l hx_map_r2+50
        lda.w $0004,x
        sta.l hx_map_r3+50
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+52
        lda.w $0002,x
        sta.l hx_map_r2+52
        lda.w $0004,x
        sta.l hx_map_r3+52
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+54
        lda.w $0002,x
        sta.l hx_map_r2+54
        lda.w $0004,x
        sta.l hx_map_r3+54
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+56
        lda.w $0002,x
        sta.l hx_map_r2+56
        lda.w $0004,x
        sta.l hx_map_r3+56
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+58
        lda.w $0002,x
        sta.l hx_map_r2+58
        lda.w $0004,x
        sta.l hx_map_r3+58
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+60
        lda.w $0002,x
        sta.l hx_map_r2+60
        lda.w $0004,x
        sta.l hx_map_r3+60
        iny
        iny
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_strip+62
        lda.w $0002,x
        sta.l hx_map_r2+62
        lda.w $0004,x
        sta.l hx_map_r3+62
        plb
        rts
hm_col2:
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+0
        lda.w $0002,x
        sta.l hx_map_c2+0
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+2
        lda.w $0002,x
        sta.l hx_map_c2+2
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+4
        lda.w $0002,x
        sta.l hx_map_c2+4
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+6
        lda.w $0002,x
        sta.l hx_map_c2+6
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+8
        lda.w $0002,x
        sta.l hx_map_c2+8
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+10
        lda.w $0002,x
        sta.l hx_map_c2+10
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+12
        lda.w $0002,x
        sta.l hx_map_c2+12
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+14
        lda.w $0002,x
        sta.l hx_map_c2+14
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+16
        lda.w $0002,x
        sta.l hx_map_c2+16
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+18
        lda.w $0002,x
        sta.l hx_map_c2+18
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+20
        lda.w $0002,x
        sta.l hx_map_c2+20
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+22
        lda.w $0002,x
        sta.l hx_map_c2+22
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+24
        lda.w $0002,x
        sta.l hx_map_c2+24
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+26
        lda.w $0002,x
        sta.l hx_map_c2+26
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+28
        lda.w $0002,x
        sta.l hx_map_c2+28
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+30
        lda.w $0002,x
        sta.l hx_map_c2+30
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+32
        lda.w $0002,x
        sta.l hx_map_c2+32
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+34
        lda.w $0002,x
        sta.l hx_map_c2+34
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+36
        lda.w $0002,x
        sta.l hx_map_c2+36
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+38
        lda.w $0002,x
        sta.l hx_map_c2+38
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+40
        lda.w $0002,x
        sta.l hx_map_c2+40
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+42
        lda.w $0002,x
        sta.l hx_map_c2+42
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+44
        lda.w $0002,x
        sta.l hx_map_c2+44
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+46
        lda.w $0002,x
        sta.l hx_map_c2+46
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+48
        lda.w $0002,x
        sta.l hx_map_c2+48
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+50
        lda.w $0002,x
        sta.l hx_map_c2+50
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+52
        lda.w $0002,x
        sta.l hx_map_c2+52
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+54
        lda.w $0002,x
        sta.l hx_map_c2+54
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+56
        lda.w $0002,x
        sta.l hx_map_c2+56
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+58
        lda.w $0002,x
        sta.l hx_map_c2+58
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+60
        lda.w $0002,x
        sta.l hx_map_c2+60
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+62
        lda.w $0002,x
        sta.l hx_map_c2+62
        plb
        rts
hm_col3:
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+0
        lda.w $0002,x
        sta.l hx_map_c2+0
        lda.w $0004,x
        sta.l hx_map_c3+0
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+2
        lda.w $0002,x
        sta.l hx_map_c2+2
        lda.w $0004,x
        sta.l hx_map_c3+2
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+4
        lda.w $0002,x
        sta.l hx_map_c2+4
        lda.w $0004,x
        sta.l hx_map_c3+4
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+6
        lda.w $0002,x
        sta.l hx_map_c2+6
        lda.w $0004,x
        sta.l hx_map_c3+6
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+8
        lda.w $0002,x
        sta.l hx_map_c2+8
        lda.w $0004,x
        sta.l hx_map_c3+8
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+10
        lda.w $0002,x
        sta.l hx_map_c2+10
        lda.w $0004,x
        sta.l hx_map_c3+10
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+12
        lda.w $0002,x
        sta.l hx_map_c2+12
        lda.w $0004,x
        sta.l hx_map_c3+12
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+14
        lda.w $0002,x
        sta.l hx_map_c2+14
        lda.w $0004,x
        sta.l hx_map_c3+14
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+16
        lda.w $0002,x
        sta.l hx_map_c2+16
        lda.w $0004,x
        sta.l hx_map_c3+16
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+18
        lda.w $0002,x
        sta.l hx_map_c2+18
        lda.w $0004,x
        sta.l hx_map_c3+18
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+20
        lda.w $0002,x
        sta.l hx_map_c2+20
        lda.w $0004,x
        sta.l hx_map_c3+20
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+22
        lda.w $0002,x
        sta.l hx_map_c2+22
        lda.w $0004,x
        sta.l hx_map_c3+22
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+24
        lda.w $0002,x
        sta.l hx_map_c2+24
        lda.w $0004,x
        sta.l hx_map_c3+24
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+26
        lda.w $0002,x
        sta.l hx_map_c2+26
        lda.w $0004,x
        sta.l hx_map_c3+26
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+28
        lda.w $0002,x
        sta.l hx_map_c2+28
        lda.w $0004,x
        sta.l hx_map_c3+28
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+30
        lda.w $0002,x
        sta.l hx_map_c2+30
        lda.w $0004,x
        sta.l hx_map_c3+30
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+32
        lda.w $0002,x
        sta.l hx_map_c2+32
        lda.w $0004,x
        sta.l hx_map_c3+32
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+34
        lda.w $0002,x
        sta.l hx_map_c2+34
        lda.w $0004,x
        sta.l hx_map_c3+34
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+36
        lda.w $0002,x
        sta.l hx_map_c2+36
        lda.w $0004,x
        sta.l hx_map_c3+36
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+38
        lda.w $0002,x
        sta.l hx_map_c2+38
        lda.w $0004,x
        sta.l hx_map_c3+38
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+40
        lda.w $0002,x
        sta.l hx_map_c2+40
        lda.w $0004,x
        sta.l hx_map_c3+40
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+42
        lda.w $0002,x
        sta.l hx_map_c2+42
        lda.w $0004,x
        sta.l hx_map_c3+42
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+44
        lda.w $0002,x
        sta.l hx_map_c2+44
        lda.w $0004,x
        sta.l hx_map_c3+44
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+46
        lda.w $0002,x
        sta.l hx_map_c2+46
        lda.w $0004,x
        sta.l hx_map_c3+46
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+48
        lda.w $0002,x
        sta.l hx_map_c2+48
        lda.w $0004,x
        sta.l hx_map_c3+48
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+50
        lda.w $0002,x
        sta.l hx_map_c2+50
        lda.w $0004,x
        sta.l hx_map_c3+50
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+52
        lda.w $0002,x
        sta.l hx_map_c2+52
        lda.w $0004,x
        sta.l hx_map_c3+52
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+54
        lda.w $0002,x
        sta.l hx_map_c2+54
        lda.w $0004,x
        sta.l hx_map_c3+54
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+56
        lda.w $0002,x
        sta.l hx_map_c2+56
        lda.w $0004,x
        sta.l hx_map_c3+56
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+58
        lda.w $0002,x
        sta.l hx_map_c2+58
        lda.w $0004,x
        sta.l hx_map_c3+58
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+60
        lda.w $0002,x
        sta.l hx_map_c2+60
        lda.w $0004,x
        sta.l hx_map_c3+60
        tya
        clc
        adc.b hm_rstr
        tay
        lda [hm_sp],y
        tax
        lda.w $0000,x
        sta.l hx_map_c1+62
        lda.w $0002,x
        sta.l hx_map_c2+62
        lda.w $0004,x
        sta.l hx_map_c3+62
        plb
        rts

; ---------------------------------------------------------------
;  void hx_map_char(u16 n, u32 src)
;
;  Character n's new frame: 192 bytes, three rows of 2 characters, which
;  mustn't cross a bank. The list takes it at hx_map_end, unless a text upload
;  is waiting: then it stays and goes next frame.
;    after php: 5,s n   7,s src low   9,s src high
; ---------------------------------------------------------------
hx_map_char:
        php
        rep #$30
        lda 5,s
        asl a
        tax
        lda 7,s
        sta.l hx_map_dp+1024+hc_src,x
        lda 9,s
        and #$00FF
        sta.l hx_map_dp+1024+hc_bk,x
        lda 5,s
        and #7
        asl a
        tax
        lda.l hx_map_bits,x
        tay
        lda 5,s
        lsr a
        lsr a
        and #$0006
        tax
        tya
        ora.l hx_map_dp+1024+hc_on,x
        sta.l hx_map_dp+1024+hc_on,x
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_map_char_now(u16 n, u32 src)   the next vblank, whatever the turn
;
;  One a frame: another this frame just waits for its group.
;    after php: 5,s n   7,s src low   9,s src high
; ---------------------------------------------------------------
hx_map_char_now:
        php
        rep #$30
        lda.l hx_map_dp+1024+hc_now
        beq +
        plp
        brl hx_map_char
+       lda 5,s
        asl a
        tax
        lda 7,s
        sta.l hx_map_dp+1024+hc_src,x
        lda 9,s
        and #$00FF
        sta.l hx_map_dp+1024+hc_bk,x
        lda 5,s
        inc a
        sta.l hx_map_dp+1024+hc_now
        lda 5,s                          ; it won't go twice
        and #7
        asl a
        tax
        lda.l hx_map_bits,x
        eor #$FFFF
        tay
        lda 5,s
        lsr a
        lsr a
        and #$0006
        tax
        tya
        and.l hx_map_dp+1024+hc_on,x
        sta.l hx_map_dp+1024+hc_on,x
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_map_phases(u16 n)    1, 2 or 4: how many groups of characters take
;                               turns, so 8, 16 or 32, at 60, 30 or 15 fps
; ---------------------------------------------------------------
hx_map_phases:
        php
        rep #$30
        lda 5,s
        dec a
        sta.l hx_map_dp+1024+hc_phase
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_map_pages(u16 n)     0 off; 2 or 4: 16 characters on two pages, and
;                               a flip every 2 or every 4 frames at most
; ---------------------------------------------------------------
hx_map_pages:
        php
        rep #$30
        lda 5,s
        beq +
        dec a
+       sta.l hx_map_dp+1024+hc_pmask
        lda #0
        sta.l hx_map_dp+1024+hc_flip
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_map_page_char(u16 n, u32 src)
;
;  Character 0-15's new frame, into the hidden page. Both pages' slots keep the
;  source: a flip sends what's newest to the page that needs catching up.
;    after php: 5,s n   7,s src low   9,s src high
; ---------------------------------------------------------------
hx_map_page_char:
        php
        rep #$30
        lda 5,s
        and #15
        asl a
        tax
        lda 7,s
        sta.l hx_map_dp+1024+hc_src,x
        sta.l hx_map_dp+1024+hc_src+32,x
        lda 9,s
        and #$00FF
        sta.l hx_map_dp+1024+hc_bk,x
        sta.l hx_map_dp+1024+hc_bk+32,x
        lda 5,s
        and #7
        asl a
        tax
        lda.l hx_map_bits,x
        tay
        lda 5,s
        lsr a
        lsr a
        and #$0002
        ora.l hx_map_dp+1024+hc_hide
        tax
        tya
        ora.l hx_map_dp+1024+hc_on,x
        sta.l hx_map_dp+1024+hc_on,x
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_map_flip(u16 first, u16 count)
;
;  Shows the hidden page once its frames are all up: count actors from slot
;  first move to it, in the same vblank as the last of them.
; ---------------------------------------------------------------
hx_map_flip:
        php
        rep #$30
        lda.l hx_map_dp+1024+hc_pmask
        beq +
        lda 5,s
        sta.l hx_map_dp+1024+hc_ff
        lda 7,s
        sta.l hx_map_dp+1024+hc_fc
        lda #1
        sta.l hx_map_dp+1024+hc_flip
+       plp
        rtl

; ---- u16 hx_map_flip_waiting(void), u16 hx_map_page(void) ----
hx_map_flip_waiting:
        php
        rep #$30
        lda.l hx_map_dp+1024+hc_flip
        sta.b tcc__r0
        plp
        rtl

hx_map_page:
        php
        rep #$30
        lda.l hx_map_dp+1024+hc_page
        sta.b tcc__r0
        plp
        rtl

; ---- group \1's character \2: three rows, in three small slots, at once ----
.MACRO HM_CHAR
        lda.b hc_cur
        and #(1 << \2)
        beq _hmc_no\@
        lda.l hx_vq_o+4
        sec
        sbc #3*VQ_S_SIZE
        sta.l hx_vq_o+4
        tax
        lda.b hc_src+2*(\1*8+\2)
        sta.w hx_vq_code+1,x
        clc
        adc #64
        sta.w hx_vq_code+VQ_S_SIZE+1,x
        adc #64
        sta.w hx_vq_code+2*VQ_S_SIZE+1,x
        lda.b hc_bk+2*(\1*8+\2)
        ora #$4000                       ; 64 bytes
        sta.w hx_vq_code+6,x
        sta.w hx_vq_code+VQ_S_SIZE+6,x
        sta.w hx_vq_code+2*VQ_S_SIZE+6,x
        lda #(HM_VOBJ + \1 * $400 + \2 * $20)
        sta.w hx_vq_code+11,x
        lda #(HM_VOBJ + \1 * $400 + \2 * $20 + $100)
        sta.w hx_vq_code+VQ_S_SIZE+11,x
        lda #(HM_VOBJ + \1 * $400 + \2 * $20 + $200)
        sta.w hx_vq_code+2*VQ_S_SIZE+11,x
_hmc_no\@:
.ENDM

.MACRO HM_GROUP
        HM_CHAR \1, 0
        HM_CHAR \1, 1
        HM_CHAR \1, 2
        HM_CHAR \1, 3
        HM_CHAR \1, 4
        HM_CHAR \1, 5
        HM_CHAR \1, 6
        HM_CHAR \1, 7
.ENDM

; ---- the character that can't wait ----
hm_char_now:
        lda.b hc_now
        dec a
        stz.b hc_now
        sta.b hc_tmp
        and #7
        asl a
        asl a
        asl a
        asl a
        asl a
        sta.b hc_v
        lda.b hc_tmp
        and #$0018                       ; its group, * $400
        xba
        lsr a
        ora.b hc_v
        clc
        adc #HM_VOBJ
        sta.b hc_v
        lda.b hc_tmp
        asl a
        tax
        lda.b hc_src,x
        sta.b hc_s
        lda.b hc_bk,x
        ora #$4000                       ; 64 bytes
        sta.b hc_b
        lda.l hx_vq_o+4
        sec
        sbc #3*VQ_S_SIZE
        sta.l hx_vq_o+4
        tax
        lda.b hc_s
        sta.w hx_vq_code+1,x
        clc
        adc #64
        sta.w hx_vq_code+VQ_S_SIZE+1,x
        adc #64
        sta.w hx_vq_code+2*VQ_S_SIZE+1,x
        lda.b hc_b
        sta.w hx_vq_code+6,x
        sta.w hx_vq_code+VQ_S_SIZE+6,x
        sta.w hx_vq_code+2*VQ_S_SIZE+6,x
        lda.b hc_v
        sta.w hx_vq_code+11,x
        clc
        adc #$100
        sta.w hx_vq_code+VQ_S_SIZE+11,x
        adc #$100
        sta.w hx_vq_code+2*VQ_S_SIZE+11,x
        rts

; ---- the flip: the pages swap, and the listed actors move over ----
;
; Whatever just went to one page is now owed to the other. The tiles are one
; unrolled line a slot, entered partway: the table's base is one table lower so
; X can stay positive and still end on the last line.
hm_flip:
        stz.b hc_flip
        lda.b hc_page
        eor #$0080
        sta.b hc_page
        lda.b hc_hide
        eor #4
        sta.b hc_hide
        tax
        lda.b hc_sent
        ora.b hc_on,x
        sta.b hc_on,x
        lda.b hc_sent+2
        ora.b hc_on+2,x
        sta.b hc_on+2,x
        stz.b hc_sent
        stz.b hc_sent+2
        lda.b hc_fc
        bne +
        rts
+       asl a                            ; 9 bytes a slot
        asl a
        asl a
        clc
        adc.b hc_fc
        sta.b hc_tmp
        lda.b hc_ff
        clc
        adc.b hc_fc
        asl a
        asl a
        asl a
        asl a
        tax
        phb
        pea $0000
        plb
        plb
        pea hm_flip_back-1
        lda #hm_flip_end-1
        sec
        sbc.b hc_tmp
        pha
        rts
.REPT 128 INDEX hm_i
        lda.w $3400-$800+12+hm_i*16,x
        eor #$0080
        sta.w $3400-$800+12+hm_i*16,x
.ENDR
hm_flip_end:
        rts
hm_flip_back:
        plb
        rts

; ---------------------------------------------------------------
;  void hx_map_end(void)   last in the frame: the list goes at the next
;                          waited vblank
; ---------------------------------------------------------------
hx_map_end:
        php
        phb
        phd
        rep #$30
        lda #hx_map_dp
        tcd
        sep #$20
.accu 8
        lda #:hx_vq_code
        pha
        plb
        rep #$20
.accu 16
        lda.l hx_stage_ready
        and #$00FF
        beq +
        brl hx_map_nochars
+       lda #hx_map_dp+1024
        tcd
        lda.b hc_now
        beq +
        jsr hm_char_now
+       lda.b hc_pmask
        beq hm_end_plain
        lda.l hx_map_dp+hm_turn          ; pages: the hidden page's groups in turn
        and #1
        asl a
        sta.b hc_tmp
        ora.b hc_hide
        tax
        lda.b hc_on,x
        bne +
        brl hx_map_nogroup
+       sta.b hc_cur
        stz.b hc_on,x
        phx
        ldx.b hc_tmp
        ora.b hc_sent,x
        sta.b hc_sent,x
        plx
        bra hm_end_group
hm_end_plain:
        lda.l hx_map_dp+hm_turn
        and.b hc_phase
        asl a
        tax
        lda.b hc_on,x
        bne +
        brl hx_map_nogroup
+       sta.b hc_cur
        stz.b hc_on,x
hm_end_group:
        cpx #0
        beq hx_map_group0
        cpx #2
        beq hx_map_group1a
        cpx #4
        beq hx_map_group2a
        brl hx_map_group3
hx_map_group1a:
        brl hx_map_group1
hx_map_group2a:
        brl hx_map_group2
hx_map_group0:
        HM_GROUP 0
        brl hx_map_nogroup
hx_map_group1:
        HM_GROUP 1
        brl hx_map_nogroup
hx_map_group2:
        HM_GROUP 2
        brl hx_map_nogroup
hx_map_group3:
        HM_GROUP 3
hx_map_nogroup:
        lda.b hc_flip                    ; on its turn, with the page all up
        beq hm_end_noflip
        lda.l hx_map_dp+hm_turn
        and.b hc_pmask
        cmp.b hc_pmask
        bne hm_end_noflip
        ldx.b hc_hide
        lda.b hc_on,x
        ora.b hc_on+2,x
        bne hm_end_noflip
        jsr hm_flip
hm_end_noflip:
        lda #hx_map_dp
        tcd
hx_map_nochars:
        lda.b hm_ticked                  ; the next turn, unless this one held
        beq +
        lda.b hm_turn
        inc a
        and #3
        sta.b hm_turn
+
        ; enter each chain at its last slot used
        lda.l hx_vq_o
        clc
        adc #hx_vq_code
        sta.l hx_vq_e_large
        lda.l hx_vq_o+2
        clc
        adc #hx_vq_code
        sta.l hx_vq_e_col
        lda.l hx_vq_o+4
        clc
        adc #hx_vq_code
        sta.l hx_vq_e_small
        lda.b hm_bx_dirty                ; the box's map, 576 bytes
        beq hx_map_nobox
        stz.b hm_bx_dirty
        lda.l hx_vq_o
        sec
        sbc #VQ_L_SIZE
        sta.l hx_vq_o
        tax
        clc
        adc #hx_vq_code
        sta.l hx_vq_e_large
        lda #hx_box_map
        sta.w hx_vq_code+1,x
        lda #:hx_box_map                 ; 576: $40 is its low byte
        ora #$4000
        sta.w hx_vq_code+6,x
        lda #2
        sta.w hx_vq_code+11,x
        lda #$0C00
        sta.w hx_vq_code+16,x
hx_map_nobox:
        lda #$0003                       ; the list and the scroll
        ldx.b hm_bx_show
        beq hx_map_go
        jsr hx_box_build
        lda #$0007                       ; and the box's tables
hx_map_go:
        ldx.b hm_aofs                    ; a zone: the liquids, every frame
        bne +
        pha
        lda.l hx_pal_bytes               ; or the whole palette, on any map
        cmp #25
        pla
        bcc ++
+       ora #$0010
++      ldx.b hm_pgo
        beq +
        stz.b hm_pgo
        pha
        txa
        sta.l hx_pal_n
        pla
        ora #$0008                       ; and the palettes
+       sep #$20
.accu 8
        sta.l hx_vq_go
        rep #$20
.accu 16
        pld
        plb
        plp
        rtl

; ---- a channel's table: above it, in it, and one line after ----
.MACRO HB_VALS
        lda.b \1
        sta.l hx_box_tab,x
        inx
.IF \2 > 1
        lda.b \1+1
        sta.l hx_box_tab,x
        inx
.ENDIF
.IF \2 > 2
        lda.b \1+2
        sta.l hx_box_tab,x
        inx
        lda.b \1+3
        sta.l hx_box_tab,x
        inx
.ENDIF
.ENDM

.MACRO HB_TABLE
        lda.b hm_bx_t
        clc
        adc #\1*40
        tax
        adc #hx_box_tab
        sta.l hx_box_a1+\1*2
        sep #$20
.accu 8
        lda.b hm_bx_y1
        beq _hbt_a\@
        sta.l hx_box_tab,x
        inx
        HB_VALS hm_bo, \2
        lda.b hm_bx_y2
        beq _hbt_a\@
        sta.l hx_box_tab,x
        inx
        HB_VALS hm_bo, \2
_hbt_a\@:
        lda.b hm_bx_lines
        sta.l hx_box_tab,x
        inx
        HB_VALS hm_bb, \2
        lda #1
        sta.l hx_box_tab,x
        inx
        HB_VALS hm_bo, \2
        lda #0
        sta.l hx_box_tab,x
        rep #$20
.accu 16
.ENDM

; one part of the box's scroll: \1 its place in hx_box_seg. 8-bit A
.MACRO HBS_SEG
        lda.l hx_box_seg+\1
        beq _hbss\@
        sta.l hx_box_tab,x
        inx
        lda #0
        sta.l hx_box_tab,x
        inx
        sta.l hx_box_tab,x
        inx
        lda.l hx_box_seg+\1+2
        sta.l hx_box_tab,x
        inx
        lda.l hx_box_seg+\1+3
        sta.l hx_box_tab,x
        inx
_hbss\@:
.ENDM

; Builds the buffer the PPU isn't reading. The handler swaps it in, with the
; scroll, so a sliding box can't tear. Direct page is the map's.
hx_box_build:
        lda.b hm_bx_show
        cmp #2
        bne +
        stz.b hm_bx_show                 ; hidden: only the handler's $420C is left
        sep #$20
.accu 8
        lda #0
        sta.l hx_box_en
        rep #$20
.accu 16
        rts
+       lda.b hm_bx_buf
        eor #1
        sta.b hm_bx_buf
        beq +
        lda #160
+       sta.b hm_bx_t
        lda.b hm_bx_y                    ; HDMA counts 127 at a time
        stz.b hm_bx_y2
        cmp #128
        bcc +
        sec
        sbc #127
        sta.b hm_bx_y2
        lda #127
+       sta.b hm_bx_y1

        ; TM and TS: on its lines BG3 joins the main screen, and water's off
        lda #$0413
        sta.b hm_bo
        lda #$0014                       ; just BG3 and sprites: the face shows in the cutout
        sta.b hm_bb
        HB_TABLE 0, 2
        ; BG3SC: the box's map, in the font's slot
        stz.b hm_bo
        lda #$000C
        sta.b hm_bb
        HB_TABLE 1, 1
        ; BGMODE: 8x8 tiles on BG3 for the font
        lda #$0079
        sta.b hm_bo
        lda #$0039
        sta.b hm_bb
        HB_TABLE 2, 1
        ; BG3's scroll: the camera outside, and row 0 on its top line inside
        sep #$20
.accu 8
        lda.l hx_vq_sc_l+4
        sta.b hm_bo
        lda.l hx_vq_sc_h+4
        sta.b hm_bo+1
        lda.l hx_vq_sc_l+5
        sta.b hm_bo+2
        lda.l hx_vq_sc_h+5
        sta.b hm_bo+3
        rep #$20
.accu 16
        lda.b hm_bx_y
        eor #$FFFF                       ; -y - 1: map row 0 on the box's top line
        and #$03FF
        ; inside, three parts with their own scroll: the border's top row, the
        ; ring's 7 rows at the text's fine scroll, then the bottom row, map row 8
        sta.l hx_box_seg+2
        clc
        adc.l hx_box_fine
        and #$03FF
        sta.l hx_box_seg+6
        lda.l hx_box_seg+2
        clc
        adc #8
        and #$03FF
        sta.l hx_box_seg+10
        lda.b hm_bx_lines
        cmp #8
        bcc +
        lda #8
+       sta.l hx_box_seg
        lda.b hm_bx_lines
        sec
        sbc #8
        bcs +
        lda #0
+       cmp #48
        bcc +
        lda #48
+       sta.l hx_box_seg+4
        lda.b hm_bx_lines
        sec
        sbc #56
        bcs +
        lda #0
+       sta.l hx_box_seg+8
        lda.b hm_bx_t
        clc
        adc #3*40
        tax
        adc #hx_box_tab
        sta.l hx_box_a1+3*2
        sep #$20
.accu 8
        lda.b hm_bx_y1
        beq _hbs_a
        sta.l hx_box_tab,x
        inx
        HB_VALS hm_bo, 4
        lda.b hm_bx_y2
        beq _hbs_a
        sta.l hx_box_tab,x
        inx
        HB_VALS hm_bo, 4
_hbs_a:
        HBS_SEG 0
        HBS_SEG 4
        HBS_SEG 8
        lda #1
        sta.l hx_box_tab,x
        inx
        HB_VALS hm_bo, 4
        lda #0
        sta.l hx_box_tab,x
        rep #$20
.accu 16

        ; the gradient only needs its start: it always runs 64 lines, and that
        ; colour only shows inside the box
        lda.b hm_bx_buf
        beq +
        lda #272
+       tax
        lda.b hm_bx_y2
        beq +
        sep #$20
.accu 8
        lda #127
        sta.l hx_box_grad,x
        lda.b hm_bx_y2
        sta.l hx_box_grad+5,x
        rep #$20
.accu 16
        txa
        bra ++
+       lda.b hm_bx_y1
        bne +
        txa
        clc
        adc #10
        bra ++
+       sep #$20
.accu 8
        sta.l hx_box_grad+5,x
        rep #$20
.accu 16
        txa
        clc
        adc #5
++      clc
        adc #hx_box_grad
        sta.l hx_box_a1+8
        sep #$20
.accu 8
        lda #$7C                         ; channels 2-6
        sta.l hx_box_en
        rep #$20
.accu 16
        rts

; ---------------------------------------------------------------
;  void hx_box_place(u16 y, u16 lines)   (hx_box_show, in hx_box.c, calls it)
;
;  The box's top line, and how many of its 64 show: 0 hides it. Any frame, any
;  line, so sliding and opening are just calling this.
;    after php: 5,s y   7,s lines
; ---------------------------------------------------------------
hx_box_place:
        php
        rep #$30
        lda 5,s
        sta.l hx_map_dp+hm_bx_y
        lda 7,s
        sta.l hx_map_dp+hm_bx_lines
        beq +
        lda #1
        bra ++
+       lda #2
++      sta.l hx_map_dp+hm_bx_show
        plp
        rtl

; ---- the box's text is a canvas: BG3 characters of its own, drawn into a copy
; in WRAM a glyph at a time and sent as they change (hx_box.c, docs/dialogue.md).
; Its 7 rows are a ring, 30 characters a row, and the box's map shows them from
; the ring's top row down, at a fine scroll, so text can scroll a pixel at a
; time. Ring character t is VRAM character 421 + t, or past the old font's
; room, 805 + t: BG2's last two rows of tiles. Character 420 is plain fill.

.MACRO HBG_COL                           ; 8-bit A, X the column's row: text over fill and shadow
        lda.b \1
        ora.b \2
        ora.l hx_box_cv+1,x
        sta.l hx_box_cv+1,x
        lda.b \2
        eor #$FF
        and.l hx_box_cv,x
        ora.b \1
        sta.l hx_box_cv,x
.ENDM

; ---------------------------------------------------------------
;  u16 hx_box_glyph(u16 g, u16 x, u16 y)
;
;  Glyph g of the font into the canvas, its left edge at pixel x (0-239) and
;  its top at ring line y (0-55). Returns its advance. The multiplier shifts
;  each row: (L << 8 | R) * 2^(8 - x & 7) is the row's three bytes at once.
;    after php, phd: 7,s g   9,s x   11,s y
; ---------------------------------------------------------------
hx_box_glyph:
        php
        phd
        rep #$30
        lda #hx_box_dp
        tcd
        lda 7,s                          ; its record: 64 bytes, 1,024 a bank
        and #$03FF
        asl a
        asl a
        asl a
        asl a
        asl a
        asl a
        sta.b bg_gp
        lda 7,s
        xba
        and #$00FF
        lsr a
        lsr a
        clc
        adc.l hx_box_fbank
        sta.b bg_gp+2
        lda [bg_gp]
        and #$00FF
        sta.b bg_adv
        ldy #1
        lda [bg_gp],y
        and #$00FF                       ; 1: nothing to draw, a space
        beq +
        brl hbg_out
+       lda 9,s
        and #7
        asl a
        tax
        lda.l hx_box_pow,x
        sta.l $003C32
        lda 9,s
        lsr a
        lsr a
        lsr a
        sta.b bg_c
        asl a
        asl a
        asl a
        asl a
        sta.b bg_col
        lda #30                          ; columns it reaches, short of the edge
        sec
        sbc.b bg_c
        cmp #3
        bcc +
        lda #3
+       sta.b bg_nc
        lda 11,s                         ; the ring rows it touches go up
        sta.b bg_yy
        lsr a
        lsr a
        lsr a
        jsr hbg_dirty
        lda 11,s
        clc
        adc #11
        cmp #56
        bcc +
        sbc #56
+       lsr a
        lsr a
        lsr a
        jsr hbg_dirty
        ldy #16
hbg_row:
        lda [bg_gp],y                    ; the text, L << 8 | R
        sta.l $003C30
        sta.b bg_sh
        iny
        iny
        lda [bg_gp],y                    ; the shadow
        iny
        iny
        tax
        ora.b bg_sh
        bne +
        brl hbg_next                     ; an empty row
+       sep #$20
.accu 8
        lda.l $003C36
        sta.b bg_t0
        lda.l $003C35
        sta.b bg_t1
        lda.l $003C34
        sta.b bg_t2
        rep #$20
.accu 16
        txa
        sta.l $003C30
        sep #$20
.accu 8
        lda.l $003C36
        sta.b bg_s0
        lda.l $003C35
        sta.b bg_s1
        lda.l $003C34
        sta.b bg_s2
        rep #$20
.accu 16
        lda.b bg_yy
        asl a
        tax
        lda.l hx_box_rowoff,x
        clc
        adc.b bg_col
        tax
        sep #$20
.accu 8
        HBG_COL bg_t0, bg_s0
        lda.b bg_nc
        cmp #2
        bcc hbg_next
        rep #$21
.accu 16
        txa
        adc #16
        tax
        sep #$20
.accu 8
        HBG_COL bg_t1, bg_s1
        lda.b bg_nc
        cmp #3
        bcc hbg_next
        rep #$21
.accu 16
        txa
        adc #16
        tax
        sep #$20
.accu 8
        HBG_COL bg_t2, bg_s2
hbg_next:
        rep #$20
.accu 16
        lda.b bg_yy
        inc a
        cmp #56
        bcc +
        lda #0
+       sta.b bg_yy
        cpy #64
        beq hbg_out
        brl hbg_row
hbg_out:
        lda.b bg_adv
        pld
        sta.b tcc__r0
        plp
        rtl

; ---- ring row A has columns bg_c to bg_c + bg_nc - 1 to send. Takes X ----
hbg_dirty:
        tax
        sep #$20
.accu 8
        lda.b bg_c
        cmp.l hx_box_dmin,x
        bcs +
        sta.l hx_box_dmin,x
+       clc
        adc.b bg_nc
        dec a
        cmp.l hx_box_dmax,x
        bcc +
        sta.l hx_box_dmax,x
+       rep #$20
.accu 16
        rts

hx_box_pow:
        .dw 256, 128, 64, 32, 16, 8, 4, 2

; each ring line's place in the canvas: its row of 30 characters, its line in them
hx_box_rowoff:
        .dw 0, 2, 4, 6, 8, 10, 12, 14, 480, 482, 484, 486, 488, 490, 492, 494
        .dw 960, 962, 964, 966, 968, 970, 972, 974, 1440, 1442, 1444, 1446, 1448, 1450, 1452, 1454
        .dw 1920, 1922, 1924, 1926, 1928, 1930, 1932, 1934, 2400, 2402, 2404, 2406, 2408, 2410, 2412, 2414
        .dw 2880, 2882, 2884, 2886, 2888, 2890, 2892, 2894

; ---------------------------------------------------------------
;  void hx_box_clear_row(u16 r)
;
;  Ring row r back to fill in the copy, and its characters not drawn: the map
;  shows plain fill there until a glyph lands, so a clear sends no characters.
;    after php: 5,s r
; ---------------------------------------------------------------
hx_box_clear_row:
        php
        rep #$30
        lda 5,s
        tax
        sep #$20
.accu 8
        lda #$FF                         ; nothing of it to send
        sta.l hx_box_dmin,x
        lda #0
        sta.l hx_box_dmax,x
        rep #$20
.accu 16
        txa
        asl a
        sta.l hx_box_dp+bg_sh            ; r * 2
        asl a
        asl a
        asl a
        asl a
        sec
        sbc.l hx_box_dp+bg_sh            ; r * 30
        tax
        ldy #30
        sep #$20
.accu 8
        lda #0
-       sta.l hx_box_drawn,x
        inx
        dey
        bne -
        rep #$20
.accu 16
        lda 5,s
        asl a
        asl a
        asl a
        asl a
        asl a
        sta.l hx_box_dp+bg_sh            ; r * 32
        lda 5,s
        xba
        asl a                            ; r * 512
        sec
        sbc.l hx_box_dp+bg_sh            ; r * 480
        tax
        ldy #240
        lda #$00FF                       ; plane 0 set, plane 1 clear: colour 1
-       sta.l hx_box_cv,x
        inx
        inx
        dey
        bne -
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_box_ring(u16 top)
;
;  Rows 1-7 of the box's map: ring rows from top down. A character drawn on
;  shows itself, one not drawn on since its row was cleared shows plain fill,
;  and the faces' cutouts are plain fill at priority 0, so their sprites show
;  over it.
;    after php, phd: 7,s top
; ---------------------------------------------------------------
hx_box_ring:
        php
        phd
        rep #$30
        lda #hx_box_dp
        tcd
        lda 7,s
        sta.l hx_box_top
        sta.b bg_yy
        stz.b bg_c                       ; the left cutout's last column, 0 for none
        lda #31
        sta.b bg_nc                      ; the right one's first, 31 for none
        lda.l hx_box_side
        and #HX_BOX_SEAT_L
        beq +
        lda #6
        sta.b bg_c
+       lda.l hx_box_side
        and #HX_BOX_SEAT_R
        beq +
        lda #25
        sta.b bg_nc
+       ldx #64+2                        ; row 1, column 1
        lda #7
        sta.b bg_j
hbr_row:
        lda.b bg_yy                      ; its first character: row * 30
        asl a
        sta.b bg_adv
        asl a
        asl a
        asl a
        asl a
        sec
        sbc.b bg_adv
        sta.b bg_col
        lda #1
        sta.b bg_sh                      ; the column
hbr_col:
        lda.b bg_sh
        cmp.b bg_c
        beq hbr_cut
        bcc hbr_cut
        cmp.b bg_nc
        bcs hbr_cut
        phx
        ldx.b bg_col
        lda.l hx_box_drawn,x
        plx
        and #$00FF
        bne hbr_text
        lda #$2C00+420                   ; not drawn on: plain fill, in front
        bra hbr_put
hbr_cut:
        lda #$0C00+420
        bra hbr_put
hbr_text:
        lda.b bg_col
        cmp #91
        bcc +
        adc #805-1                       ; carry set: 805 + t
        bra ++
+       adc #421
++      ora #$2C00                       ; palette 3, in front
hbr_put:
        sta.l hx_box_map,x
        inx
        inx
        inc.b bg_col
        inc.b bg_sh
        lda.b bg_sh
        cmp #31
        bne hbr_col
        inx                              ; past column 31 and the next row's column 0
        inx
        inx
        inx
        lda.b bg_yy
        inc a
        cmp #7
        bne +
        lda #0
+       sta.b bg_yy
        dec.b bg_j
        bne hbr_row
        lda #1
        sta.l hx_map_dp+hm_bx_dirty
        pld
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_box_live(u16 r, u16 c, u16 n)
;
;  Ring row r's characters c to c + n - 1 are being sent: their map entries
;  point at them now, and that run of the map goes in the same vblank, a
;  small write. hx_box_ring has the row's place in the map.
;    after php, phd: 7,s r   9,s c   11,s n
; ---------------------------------------------------------------
hx_box_live:
        php
        phd
        rep #$30
        lda #hx_box_dp
        tcd
        lda 7,s                          ; t = r * 30 + c
        asl a
        sta.b bg_adv
        asl a
        asl a
        asl a
        asl a
        sec
        sbc.b bg_adv
        clc
        adc 9,s
        sta.b bg_col
        lda 7,s                          ; the map's row for it: 1 + (r - top) mod 7
        sec
        sbc.l hx_box_top
        bcs +
        adc #7
+       inc a
        asl a
        asl a
        asl a
        asl a
        asl a
        sec                              ; + column c + 1
        adc 9,s
        asl a
        sta.b bg_yy                      ; its byte in the map
        tax
        lda 11,s
        sta.b bg_j
-       phx
        ldx.b bg_col
        sep #$20
.accu 8
        lda #1
        sta.l hx_box_drawn,x
        rep #$20
.accu 16
        plx
        lda.b bg_col
        cmp #91
        bcc +
        adc #805-1
        bra ++
+       adc #421
++      ora #$2C00
        sta.l hx_box_map,x
        inx
        inx
        inc.b bg_col
        dec.b bg_j
        bne -
        pea $0080                        ; that run of the map
        lda 13,s
        asl a
        pha
        lda #:hx_box_map
        pha
        lda.b bg_yy
        clc
        adc #hx_box_map
        pha
        lda.b bg_yy
        lsr a
        clc
        adc #$0C00
        pha
        jsl hx_vq_add
        tsc
        clc
        adc #10
        tcs
        pld
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_box_frame(void)   the border: rows 0 and 8, and columns 0 and 31
;
;  Corner char 622, top 623, side 638; flips make the rest. Nothing beside
;  the box on BG3's lines would have water, so it's edge to edge.
; ---------------------------------------------------------------
hx_box_frame:
        php
        rep #$30
        lda #$2C00+622
        sta.l hx_box_map
        ora #$4000
        sta.l hx_box_map+31*2
        ora #$8000
        sta.l hx_box_map+8*64+31*2
        and #$BFFF
        sta.l hx_box_map+8*64
        ldx #30*2-2
-       lda #$2C00+623
        sta.l hx_box_map+1*2,x
        ora #$8000
        sta.l hx_box_map+8*64+1*2,x
        dex
        dex
        bpl -
        ldx #6*64
-       lda #$2C00+638
        sta.l hx_box_map+64,x
        ora #$4000
        sta.l hx_box_map+64+31*2,x
        txa
        sec
        sbc #64
        tax
        bpl -
        lda #1
        sta.l hx_map_dp+hm_bx_dirty
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_box_send(u16 t, u16 n)
;
;  Canvas characters t to t + n - 1 to VRAM, by the queue: one run, so it
;  mustn't cross character 91, where VRAM jumps.
;    after php: 5,s t   7,s n
; ---------------------------------------------------------------
hx_box_send:
        php
        rep #$30
        pea $0080                        ; a word at a time
        lda 9,s                          ; n: the length
        asl a
        asl a
        asl a
        asl a
        pha
        lda #:hx_box_cv
        pha
        lda 11,s                         ; t: the source
        asl a
        asl a
        asl a
        asl a
        clc
        adc #hx_box_cv
        pha
        lda 13,s                         ; and its VRAM, 8 words a character
        cmp #91
        bcc +
        adc #805-1
        bra ++
+       adc #421
++      asl a
        asl a
        asl a
        pha
        jsl hx_vq_add
        tsc
        clc
        adc #10
        tcs
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_box_vram(void)    forced blank: the canvas, its fill and the border
; ---------------------------------------------------------------
hx_box_vram:
        php
        sep #$20
.accu 8
        rep #$10
        lda #$80
        sta.l $002115
        rep #$20
.accu 16
        lda #$0D20                       ; character 420, then the canvas's first 91
        sta.l $002116
        ldx #736
        lda #$00FF
-       sta.l $002118
        dex
        bne -
        lda #$1C00                       ; and its other 119
        sta.l $002116
        ldx #952
-       sta.l $002118
        dex
        bne -
        lda #$1370                       ; the border, in the last tile of BG3's first row
        sta.l $002116
        ldx #0
-       lda.l hx_box_art,x
        sta.l $002118
        inx
        inx
        cpx #32
        bne -
        lda #$13F0                       ; character 638
        sta.l $002116
-       lda.l hx_box_art,x
        sta.l $002118
        inx
        inx
        cpx #48
        bne -
        ldx #0                           ; the copy, the same, with nothing to send
        lda #$00FF
-       sta.l hx_box_cv,x
        inx
        inx
        cpx #7*480
        bne -
        sep #$20
.accu 8
        ldx #7*30-1                      ; nothing drawn on
        lda #0
-       sta.l hx_box_drawn,x
        dex
        bpl -
        ldx #7
-       lda #$FF
        sta.l hx_box_dmin,x
        lda #0
        sta.l hx_box_dmax,x
        dex
        bpl -
        plp
        rtl

.accu 16
; ---------------------------------------------------------------
;  void hx_map_cgram(u16 index, u32 src, u16 len)
;
;  Colours from src to CGRAM at index, at this frame's vblank: between
;  hx_map_frame and hx_map_end. One a frame past the palette timelines'.
;    after php: 5,s index   7,s src low   9,s src high   11,s len
; ---------------------------------------------------------------
hx_map_cgram:
        php
        rep #$30
        lda.l hx_map_dp+hm_pgo
        cmp #8
        bcs +
        tax
        lda 7,s
        sta.l hx_pal_src,x
        lda 9,s
        sta.l hx_pal_bank,x
        lda 5,s
        sta.l hx_pal_idx,x
        lda 11,s
        sta.l hx_pal_len,x
        inx
        inx
        txa
        sta.l hx_map_dp+hm_pgo
+       plp
        rtl


hx_box_art:
        .db $3F, $3F, $7F, $40, $FF, $80, $FF, $80, $FF, $80, $FF, $80, $FF, $80, $FF, $80
        .db $FF, $FF, $FF, $00, $FF, $00, $FF, $00, $FF, $00, $FF, $00, $FF, $00, $FF, $00
        .db $FF, $80, $FF, $80, $FF, $80, $FF, $80, $FF, $80, $FF, $80, $FF, $80, $FF, $80

; ---------------------------------------------------------------
;  void hx_box_setup(void)   its HDMA channels and the gradient's frame
; ---------------------------------------------------------------
hx_box_setup:
        php
        rep #$30
        lda #$2C01                       ; TM and TS
        sta.l $004320
        lda #$0900                       ; BG3SC
        sta.l $004330
        lda #$0500                       ; BGMODE
        sta.l $004340
        lda #$1103                       ; BG3's scrolls
        sta.l $004350
        lda #$2103                       ; CGRAM
        sta.l $004360
        sep #$20
.accu 8
        lda #:hx_box_tab
        sta.l $004324
        sta.l $004334
        sta.l $004344
        sta.l $004354
        sta.l $004364
        lda #0
        sta.l hx_box_en
        rep #$20
.accu 16
        lda #0
        sta.l hx_map_dp+hm_bx_show
        sta.l hx_map_dp+hm_bx_buf
        sta.l hx_map_dp+hm_bx_dirty
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_box_line(u16 line, u16 colour)    the fill colour at one line, 0-63
;    after php: 5,s line   7,s colour
; ---------------------------------------------------------------
hx_box_line:
        php
        rep #$30
        lda 5,s
        asl a
        asl a
        tax
        lda #$0D0D                       ; CGRAM address 13, written twice
        sta.l hx_box_grad+11,x
        sta.l hx_box_grad+272+11,x
        lda 7,s
        sta.l hx_box_grad+11+2,x
        sta.l hx_box_grad+272+11+2,x
        sep #$20
.accu 8
        lda #0
        sta.l hx_box_grad+267            ; the end
        sta.l hx_box_grad+272+267
        lda #$C0                         ; 64 lines, a write each
        sta.l hx_box_grad+10
        sta.l hx_box_grad+272+10
        rep #$20
.accu 16
        lda 5,s
        bne +
        lda #$0D0D                       ; the heads hold the first colour
        sta.l hx_box_grad+1
        sta.l hx_box_grad+6
        sta.l hx_box_grad+272+1
        sta.l hx_box_grad+272+6
        lda 7,s
        sta.l hx_box_grad+3
        sta.l hx_box_grad+8
        sta.l hx_box_grad+272+3
        sta.l hx_box_grad+272+8
+       plp
        rtl

; ---- everything below is for a load, or for the odd call: not hurried ----

; ---------------------------------------------------------------
;  u16 hx_map_setup(u16 bank, u16 at)   the header at bank:at
;
;  Reads the header of the file at bank:0000 into the variables, and the
;  attributes into WRAM. Returns 0, or 1 if it isn't a .hxm.
;    after php, phd: 7,s bank
; ---------------------------------------------------------------
hx_map_setup:
        php
        phd
        rep #$30
        lda #hx_map_dp
        tcd
        lda #0                           ; nothing left of the last map, or of
        ldx #254                         ;   power-on: bodies set their own below
-       sta.b 0,x
        dex
        dex
        bpl -
        ldx #766
-       sta.l hx_map_dp+512,x
        dex
        dex
        bpl -
        lda 9,s
        sta.b hm_tp
        lda 7,s
        and #$00FF
        sta.b hm_fbank
        sta.b hm_tp+2
        lda [hm_tp]
        cmp #$5848                       ; "HX"
        beq +
        lda #1
        brl hx_map_setup_out
+       ldy #4
        lda [hm_tp],y
        sta.b hm_w
        sec
        sbc #32
        sta.b hm_maxl
        ldy #6
        lda [hm_tp],y
        sta.b hm_h
        sec
        sbc #32
        sta.b hm_maxt
        ldy #64
        lda [hm_tp],y
        sta.b hm_rstr

        ; the layers there
        ldy #8
        lda [hm_tp],y
        sta.b hm_tmp
        and #1
        sta.b hm_on1
        lda.b hm_tmp
        and #2
        sta.b hm_on2
        lda.b hm_tmp
        and #4
        sta.b hm_on3
        stz.b hm_aofs
        ldy #88
        lda [hm_tp],y
        beq +
        lda #64
        sta.b hm_aofs
+
        ; the records start a bank, so the third byte is all of their address
        ldy #20+2
        lda [hm_tp],y
        clc
        adc.b hm_fbank
        sta.b hm_rbk
        sta.b hm_ra+2
        sta.l hx_map_dp+256+hb_rbk
        stz.b hm_ra
        ldy #44
        lda [hm_tp],y
        sta.b hm_rb
        ldy #44+2
        lda [hm_tp],y
        clc
        adc.b hm_fbank
        sta.b hm_rb+2

        ; each row of the map's address, so finding a cell is a lookup
        ldy #40
        lda [hm_tp],y
        sta.b hm_cp
        ldy #40+2
        lda [hm_tp],y
        clc
        adc.b hm_fbank
        sta.b hm_cp+2
        ldx #0
        ldy.b hm_h
-       lda.b hm_cp
        sta.l hx_map_rows,x
        clc
        adc.b hm_rstr
        sta.b hm_cp
        lda.b hm_cp+2                    ; the carry runs on into the bank
        sta.l hx_map_rows+2,x
        adc #0
        sta.b hm_cp+2
        inx
        inx
        inx
        inx
        dey
        bne -

        ; the deflection tables: on banks, so the third byte is all of it
        ldy #68+2
        lda [hm_tp],y
        clc
        adc.b hm_fbank
        sta.l hx_map_dp+256+hb_th
        ldy #72+2
        lda [hm_tp],y
        clc
        adc.b hm_fbank
        sta.l hx_map_dp+256+hb_tv
        lda.b hm_w
        asl a
        asl a
        asl a
        asl a
        sta.l hx_map_dp+256+hb_pxw
        lda.b hm_h
        asl a
        asl a
        asl a
        asl a
        sta.l hx_map_dp+256+hb_pxh
        lda #hm_body_end
        sta.l hx_map_dp+256+hb_entry
        lda #0
        ldx #62
-       sta.l hx_map_dp+512+hr_start,x
        dex
        dex
        bpl -
        ldx #30
-       sta.l hx_map_dp+512+hr_left,x    ; and none has a route
        sta.l hx_map_dp+256+hb_br,x      ; no body collides until it has a radius
        lda #$FFFF
        sta.l hx_map_dp+256+hb_reg,x
        lda #0
        sta.l hx_map_dp+256+hb_lx,x
        sta.l hx_map_dp+256+hb_ly,x
        dex
        dex
        bpl -

        ; the liquids' table starts as the palette, which is at +104+30 in the file
        ldy #16
        lda [hm_tp],y
        sta.b hm_cp
        lda.b hm_fbank
        sta.b hm_cp+2
        ldy #0
        tyx
-       lda [hm_cp],y
        sta.l hx_palette,x
        iny
        iny
        inx
        inx
        cpy #24
        bne -

        ; the palettes' timelines: the first state is already in CGRAM
        stz.b hm_pgo
        stz.b hm_lhold
        HM_PAL_SETUP 0, 94
        HM_PAL_SETUP 18, 104
        HM_PAL_SETUP 36, 114

        ; the animations: the first frames are already in VRAM
        lda #3
        sta.l hx_map_dp+1024+hc_phase    ; four groups, unless told
        lda #4                           ; one page: 0 and 1 show
        sta.l hx_map_dp+1024+hc_hide
        stz.b hm_turn
        stz.b hm_ticked
        HA_ENTRY 0, hm_ae0
        HA_ENTRY 1, hm_ae1
        HA_ENTRY 2, hm_ae2
        HA_ENTRY 3, hm_ae3
        ldy #12
        lda [hm_tp],y
        sta.b hm_tmp
        lda.b hm_tmp
        beq hx_map_setup_ok
        ldy #54
        lda [hm_tp],y
        clc
        adc.b hm_fbank
        sta.b hm_cp+2
        sta.l hx_map_dp+768+ha_rp+2
        sta.l hx_map_dp+768+ha_tp+2
        sta.l hx_map_dp+768+ha_spn+2
        ldy #52
        lda [hm_tp],y
        sta.b hm_cp
        sta.l hx_map_dp+768+ha_recs
        ldx #0
-       ldy #12                          ; all 48: an unused one never ticks
        lda [hm_cp],y
        sta.l hx_map_dp+768+ha_left,x
        ldy #14
        lda [hm_cp],y
        sta.l hx_map_dp+768+ha_p,x
        lda.b hm_cp
        clc
        adc #16
        sta.b hm_cp
        inx
        inx
        cpx #96
        bne -
hx_map_setup_ok:
        lda #0
hx_map_setup_out:
        pld
        sta.b tcc__r0
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_map_seed(u16 l, u16 t)
;
;  Sets the window and fills the tilemaps, each row built for all three
;  layers and sent at once: forced blank.
;    after php, phd: 7,s l   9,s t
; ---------------------------------------------------------------
.MACRO HM_SEED_DMA                       ; \1 the layer's flag, \2 its buffer, \3 its tilemap
        lda.b \1
        beq _hmsdd\@
        lda.b hm_col
        ora.b hm_dv2
        clc
        adc #\3
        sta.l $002116
        lda #\2
        sta.l $004312
        lda.b hm_col
        eor #31
        inc a
        asl a
        sta.l $004315
        sep #$20
.accu 8
        lda #$02
        sta.l $00420B
        rep #$20
.accu 16
        lda.b hm_col
        beq _hmsdd\@
        lda.b hm_dv2                     ; the wrapped part: the source runs on
        clc
        adc #\3
        sta.l $002116
        lda.b hm_col
        asl a
        sta.l $004315
        sep #$20
.accu 8
        lda #$02
        sta.l $00420B
        rep #$20
.accu 16
_hmsdd\@:
.ENDM

hx_map_seed:
        php
        phd
        rep #$30
        lda #hx_map_dp
        tcd
        lda 7,s
        sta.b hm_wl
        lda 9,s
        sta.b hm_wt
        stz.b hm_brow
        stz.b hm_bcol
        sep #$20
.accu 8
        lda #$80
        sta.l $002115
        lda #$01
        sta.l $004310
        lda #$18
        sta.l $004311
        lda #:hx_map_strip
        sta.l $004314
        rep #$20
.accu 16
        stz.b hm_row                     ; rows done
hx_map_seed_row:
        lda.b hm_wl
        sta.b hm_tmp
        lda.b hm_wt
        clc
        adc.b hm_row
        pha
        HM_STRIP_AT
        jsr hm_strip_row
        pla
        and #31                          ; into slot row (t + n) & 31
        asl a
        asl a
        asl a
        asl a
        asl a
        sta.b hm_dv2
        lda.b hm_wl
        and #31
        sta.b hm_col                     ; slots before the wrap's start
        HM_SEED_DMA hm_on1, hx_map_strip, HM_VMAP1
        HM_SEED_DMA hm_on2, hx_map_r2, HM_VMAP2
        HM_SEED_DMA hm_on3, hx_map_r3, HM_VM3
        inc.b hm_row
        lda.b hm_row
        cmp #32
        beq +
        brl hx_map_seed_row
+       pld
        plp
        rtl

; ---------------------------------------------------------------
;  u16 hx_map_size(u16 which)   0 width, 1 height, in cells
; ---------------------------------------------------------------
hx_map_size:
        php
        rep #$30
        lda 5,s
        beq +
        lda.l hx_map_dp+hm_h
        bra ++
+       lda.l hx_map_dp+hm_w
++      sta.b tcc__r0
        plp
        rtl

hx_map_bits:
        .dw 1, 2, 4, 8, 16, 32, 64, 128
hx_map_notbit:                           ; a body's * 2 reads its bit off
        .dw $FFFE, $FFFD, $FFFB, $FFF7, $FFEF, $FFDF, $FFBF, $FF7F
        .dw $FEFF, $FDFF, $FBFF, $F7FF, $EFFF, $DFFF, $BFFF, $7FFF
hx_map_around:                           ; a region and the 8 around it, as offsets
        .dw -258, -256, -254, -2, 0, 2, 254, 256, 258

; ---------------------------------------------------------------
;  Movement. No maths: the tool baked it. The collision map says what kind of
;  cell a pixel is in, 0 for nothing solid, and a deflection table says what to
;  add to the other axis if a move is blocked there.
; ---------------------------------------------------------------
.DEFINE HM_FRAC 3                        ; 13.3

; ---- a position in A to whole pixels ----
.MACRO HM_WHOLE
.REPT HM_FRAC
        lsr a
.ENDR
.ENDM

; Is pixel hb_qx, hb_qy solid? hb_hit counts it, and hb_sum adds up the table
; at hb_tb's deflection. Past the map's edge is solid: a position below 0
; wraps far past it.
hm_probe:
        lda.b hb_qx
        cmp.b hb_pxw
        bcs hm_probe_off
        lda.b hb_qy
        cmp.b hb_pxh
        bcc +
hm_probe_off:
        inc.b hb_hit
        rts
+       lsr a                            ; the cell's row: its address
        lsr a
        and #$FFFC
        tax
        lda.l hx_map_rows,x
        sta.b hb_cp
        lda.l hx_map_rows+2,x
        sta.b hb_cp+2
        lda.b hb_qx
        lsr a
        lsr a
        lsr a
        and #$FFFE
        tay
        lda [hb_cp],y                    ; its metatile's record
        tay
        lda #6                           ; and the record's collision type
        sta.b hb_tb
        lda.b hb_rbk
        sta.b hb_tb+2
        lda [hb_tb],y
        bne +
        rts                              ; nothing solid in the cell
+       sta.b hb_tmp                     ; a type's low byte is its page, the high its bank
        and #$FF00
        xba
        clc
        adc.b hb_tsel
        sta.b hb_tb+2
        lda.b hb_tmp
        xba
        and #$FF00
        sta.b hb_tb
        lda.b hb_qy
        and #15
        asl a
        asl a
        asl a
        asl a
        ora.b hb_tb
        sta.b hb_tb
        lda.b hb_qx
        and #15
        ora.b hb_tb
        sta.b hb_tb
        lda [hb_tb]
        and #$00FF
        bne +
        rts                              ; free
+       inc.b hb_hit
        cmp #$0080
        beq +
        eor #$0080                       ; the byte's sign, into the word
        sec
        sbc #$0080
        clc
        adc.b hb_sum
        sta.b hb_sum
+       rts

; ---- body \1 (* 2) against the point at hb_nx, hb_ny ----
; Only the bodies near this move get this far, and the range checks stop most
; of those. A body already overlapping can always move further away, so two
; can never lock together.
.MACRO HM_BODY
        lda.b hb_mask
        bit #(1 << (\1 / 2))
        beq _hmb_far\@
        lda.b hb_nx
        sec
        sbc.b hb_bx+\1
        clc
        adc #512
        cmp #1024
        bcs _hmb_far\@
        sta.b hb_i
        lda.b hb_ny
        sec
        sbc.b hb_by+\1
        clc
        adc #512
        cmp #1024
        bcc _hmb_near\@
_hmb_far\@:
        brl _hmb_no\@
_hmb_near\@:
        asl a
        asl a
        asl a
        asl a
        and #$3F80
        sta.b hb_tmp
        lda.b hb_i
        lsr a
        lsr a
        lsr a
        ora.b hb_tmp
        tay
        lda [hb_bt],y
        and #$00FF
        sta.b hb_tmp
        lda.b hb_br+\1
        clc
        adc.b hb_r
        cmp.b hb_tmp
        bcc _hmb_no\@                    ; radii < distance: clear
        beq _hmb_no\@
        sty.b hb_i
        ; touching. Where it is now: is this move going away?
        lda.b hb_cx
        sec
        sbc.b hb_bx+\1
        clc
        adc #512
        cmp #1024
        bcs _hmb_hit\@
        lsr a
        lsr a
        lsr a
        tax
        lda.b hb_cy
        sec
        sbc.b hb_by+\1
        clc
        adc #512
        cmp #1024
        bcs _hmb_hit\@
        asl a
        asl a
        asl a
        asl a
        and #$3F80
        phx
        ora 1,s
        plx
        tay
        lda [hb_bt],y
        and #$00FF
        cmp.b hb_tmp
        beq _hmb_no\@                    ; no closer than now: let it go
        bcc _hmb_no\@
_hmb_hit\@:
        inc.b hb_hit
        ldy.b hb_i
        lda [hb_bd],y
        and #$00FF
        eor #$0080
        sec
        sbc #$0080
        clc
        adc.b hb_sum
        sta.b hb_sum
_hmb_no\@:
.ENDM

; hb_hit = is the point at hb_nx, hb_ny solid, on the map or against a body.
; Z: it's free
hm_free:
        stz.b hb_hit
        lda.b hb_nx
        HM_WHOLE
        sta.b hb_qx
        lda.b hb_ny
        HM_WHOLE
        sta.b hb_qy
        jsr hm_probe
        lda.b hb_hit
        beq +
        rts                              ; the map says no: no need to ask
+       lda.b hb_mask
        bne +
        rts                              ; A = 0: nobody near, and far apart is the usual
+       jmp (hx_map_dp+256+hb_entry)     ; in partway: only the bodies in use
hm_body15:
        HM_BODY 30
        HM_BODY 28
        HM_BODY 26
        HM_BODY 24
        HM_BODY 22
        HM_BODY 20
        HM_BODY 18
        HM_BODY 16
        HM_BODY 14
        HM_BODY 12
        HM_BODY 10
        HM_BODY 8
        HM_BODY 6
        HM_BODY 4
        HM_BODY 2
hm_body0:
        HM_BODY 0
hm_body_end:
        lda.b hb_hit
        rts

; ---- who's near: every body's bit is in the masks of its region and the 8
; around it, and a region is 64 pixels, as far as two bodies can reach. So
; one word says who a move need think about.
.MACRO HM_NEAR
        lda.b hb_by,x
        and #$FE00
        lsr a
        sta.b hb_tmp
        lda.b hb_bx,x
        xba
        and #$00FE
        ora.b hb_tmp
        tay
        lda [hb_mp],y
        and.l hx_map_notbit,x
        sta.b hb_mask
.ENDM

; After a move: has body hb_n crossed into another region? Takes X, Y.
hm_regions:
        ldx.b hb_n
        lda.b hb_by,x
        and #$FE00
        lsr a
        sta.b hb_tmp
        lda.b hb_bx,x
        xba
        and #$00FE
        ora.b hb_tmp
        cmp.b hb_reg,x
        bne +
        rts
+       sta.b hb_cy                      ; the new one
        lda.b hb_reg,x
        sta.b hb_cx                      ; the old
        lda.b hb_cy
        sta.b hb_reg,x
        lda.l hx_map_notbit,x
        sta.b hb_i
        ldx #16
        lda.b hb_cx
        bmi hm_reg_add                   ; it wasn't in any
-       lda.l hx_map_around,x
        clc
        adc.b hb_cx
        tay
        lda [hb_mp],y
        and.b hb_i
        sta [hb_mp],y
        dex
        dex
        bpl -
hm_reg_add:
        lda.b hb_i
        eor #$FFFF
        sta.b hb_i
        ldx #16
-       lda.l hx_map_around,x
        clc
        adc.b hb_cy
        tay
        lda [hb_mp],y
        ora.b hb_i
        sta [hb_mp],y
        dex
        dex
        bpl -
        rts

; ---- an axis is blocked: move on the other by what the table said ----
; \1 where the other axis goes, \2 that axis's body table, \3 this axis's try,
; \4 this axis's body table, \5 on to next, \6 the other axis's slide under way,
; \7 the other axis's velocity on the stack.
;
; In a groove between two grown shapes, the two sides would steer it back and
; forth every frame, and the camera would shake with it. So a slide once started
; keeps its direction until the body is free: it commits, or in a pocket it just
; stops. And it never goes against what's being held.
.MACRO HM_SLIDE
        ldx.b hb_n
        lda.b hb_sum
        bne +
        stz.b \6,x                       ; a flat wall ends a slide
        brl \5
+       ldy.b \6,x
        beq _hms_new\@
        eor.b \6,x
        bpl _hms_new\@
        lda.b hb_sum                     ; against the slide under way: turn it round
        eor #$FFFF
        inc a
        sta.b hb_sum
_hms_new\@:
        lda.b hb_sum
        sta.b \6,x
        lda \7,s
        beq +
        eor.b hb_sum
        bpl +
        brl \5
+       lda.b hb_sum
        clc
        adc.b \2,x
        sta.b \1
        jsr hm_free
        beq _hms_ok\@
        ldx.b hb_n
        lda.b \4,x                       ; along the surface alone
        sta.b \3
        jsr hm_free
        beq _hms_ok\@
        brl \5
_hms_ok\@:
        ldx.b hb_n
        lda.b hb_nx
        sta.b hb_bx,x
        lda.b hb_ny
        sta.b hb_by,x
.ENDM

; ---------------------------------------------------------------
;  void hx_map_move(u16 n, s16 vx, s16 vy)
;
;  Moves body n by a velocity in 13.3, colliding with the map.
;    after php, phd: 7,s n   9,s vx   11,s vy
; ---------------------------------------------------------------
hx_map_move:
        php
        phd
        rep #$30
        lda #hx_map_dp+256
        tcd
        lda 7,s
        asl a
        sta.b hb_n
        tax
        lda.b hb_br,x
        sta.b hb_r
        HM_NEAR
        ldx.b hb_n

        ; ---- x: the vertical table says where it slides ----
        lda 9,s
        bne +
        brl hm_move_y
+       clc
        adc.b hb_bx,x
        sta.b hb_nx
        lda 9,s                          ; carry still says if it wrapped
        bmi +
        bcc ++
        brl hm_move_y
+       bcs ++
        brl hm_move_y
++      lda.b hb_by,x
        sta.b hb_ny
        stz.b hb_sum
        lda.b hb_bx,x
        sta.b hb_cx
        lda.b hb_by,x
        sta.b hb_cy
        lda #$8000                       ; the bodies' vertical table
        sta.b hb_bd
        lda.b hb_tv
        sta.b hb_tsel
        jsr hm_free
        bne hm_x_blocked
        ldx.b hb_n
        lda.b hb_nx
        sta.b hb_bx,x
        stz.b hb_ly,x                    ; free: no slide under way
        brl hm_move_y
hm_x_blocked:
        HM_SLIDE hb_ny, hb_by, hb_nx, hb_bx, hm_move_y, hb_ly, 11

        ; ---- y, from wherever x got to: the horizontal table ----
hm_move_y:
        ldx.b hb_n
        lda 11,s
        bne +
        brl hm_move_out
+       clc
        adc.b hb_by,x
        sta.b hb_ny
        lda 11,s
        bmi +
        bcc ++
        brl hm_move_out
+       bcs ++
        brl hm_move_out
++      lda.b hb_bx,x
        sta.b hb_nx
        stz.b hb_sum
        lda.b hb_bx,x
        sta.b hb_cx
        lda.b hb_by,x
        sta.b hb_cy
        lda #$4000                       ; the bodies' horizontal table
        sta.b hb_bd
        lda.b hb_th
        sta.b hb_tsel
        jsr hm_free
        bne hm_y_blocked
        ldx.b hb_n
        lda.b hb_ny
        sta.b hb_by,x
        stz.b hb_lx,x
        brl hm_move_out
hm_y_blocked:
        HM_SLIDE hb_nx, hb_bx, hb_ny, hb_by, hm_move_out, hb_lx, 9
hm_move_out:
        ldx.b hb_n
        lda.b hb_br,x
        beq +
        jsr hm_regions
+       pld
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_map_body(u16 n, u16 x, u16 y)    body n at these whole pixels
;  u16  hx_map_x(u16 n), hx_map_y(u16 n)    where it is, in whole pixels
;  void hx_map_place(u16 n, u16 slot)       writes it to actors slot, slot + 1
;
;  The actors get whole pixels: the fraction stops here.
; ---------------------------------------------------------------
hx_map_body:
        php
        rep #$30
        lda 5,s
        asl a
        tax
        lda 7,s
.REPT HM_FRAC
        asl a
.ENDR
        sta.l hx_map_dp+256+hb_bx,x
        lda 9,s
.REPT HM_FRAC
        asl a
.ENDR
        sta.l hx_map_dp+256+hb_by,x
        lda.l hx_map_dp+256+hb_br,x      ; a jump can be to another region
        beq +
        phd
        lda #hx_map_dp+256
        tcd
        stx.b hb_n
        jsr hm_regions
        pld
+       plp
        rtl

; ---------------------------------------------------------------
;  void hx_map_liquid_hold(u16 p, u16 on)     1: the game has liquid p's colours
;    after php: 5,s p   7,s on
; ---------------------------------------------------------------
hx_map_liquid_hold:
        php
        rep #$30
        lda 5,s
        asl a
        tax
        lda 7,s
        bne +
        lda.l hx_map_bits,x
        eor #$FFFF
        and.l hx_map_dp+hm_lhold
        bra ++
+       lda.l hx_map_bits,x
        ora.l hx_map_dp+hm_lhold
++      sta.l hx_map_dp+hm_lhold
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_map_route(u16 n, const hx_route *r)   body n follows these steps
;    after php: 5,s n   7,s r low   9,s r bank
;
;  u16 hx_map_route_step(u16 n)
;
;  A frame of its route. It doesn't slide: if the map or a body is in the way
;  it stays put and keeps its place, and carries on when the way is clear.
;  Returns 0 if it waited, or its step's tag + 1.
;    after php, phd: 7,s n
; ---------------------------------------------------------------
hx_map_route:
        php
        rep #$30
        lda 5,s
        asl a
        tax
        lda #0
        sta.l hx_map_dp+512+hr_left,x
        txa
        asl a
        tax
        lda 7,s
        sta.l hx_map_dp+512+hr_start,x
        sta.l hx_map_dp+512+hr_ptr,x
        lda 9,s
        and #$00FF
        sta.l hx_map_dp+512+hr_start+2,x
        sta.l hx_map_dp+512+hr_ptr+2,x
        plp
        rtl

hx_map_route_step:
        php
        phd
        rep #$30
        lda #hx_map_dp+256
        tcd
        lda 7,s
        asl a
        sta.b hb_n
        tax
        lda.b hb_br,x
        sta.b hb_r
        lda.b hb_bx,x
        sta.b hb_cx
        lda.b hb_by,x
        sta.b hb_cy
        lda.b hb_tv
        sta.b hb_tsel
        lda #$8000
        sta.b hb_bd
        HM_NEAR
        ldx.b hb_n
        txa
        asl a
        tax                              ; X: the route, by 4
        lda.l hx_map_dp+512+hr_ptr,x
        sta.b hb_rp
        lda.l hx_map_dp+512+hr_ptr+2,x
        sta.b hb_rp+2
        ora.b hb_rp                      ; a route in bank 0 is fine: all of it is 0
        bne +
        brl hm_route_out                 ; A = 0: no route
+       ldx.b hb_n
        lda.l hx_map_dp+512+hr_left,x
        bne hm_route_go
        ldy #4                           ; a new step, or the end
        lda [hb_rp],y
        bne +
        lda.b hb_n
        asl a
        tax
        lda.l hx_map_dp+512+hr_start,x
        sta.b hb_rp
        sta.l hx_map_dp+512+hr_ptr,x
        ldy #4
        lda [hb_rp],y
+       ldx.b hb_n
        sta.l hx_map_dp+512+hr_left,x
hm_route_go:
        lda [hb_rp]
        clc
        adc.b hb_cx
        sta.b hb_nx
        ldy #2
        lda [hb_rp],y
        clc
        adc.b hb_cy
        sta.b hb_ny
        stz.b hb_sum
        jsr hm_free
        beq +
        lda #0
        brl hm_route_out
+       ldx.b hb_n
        lda.b hb_nx
        sta.b hb_bx,x
        lda.b hb_ny
        sta.b hb_by,x
        lda.l hx_map_dp+512+hr_left,x
        dec a
        sta.l hx_map_dp+512+hr_left,x
        bne +
        txa                              ; that step's done: on to the next
        asl a
        tax
        lda.b hb_rp
        clc
        adc #8
        sta.l hx_map_dp+512+hr_ptr,x
+       ldy #6
        lda [hb_rp],y
        inc a
        sta.b hb_rp                      ; what it returns, past the region's update
        ldx.b hb_n
        lda.b hb_br,x
        beq +
        jsr hm_regions
+       lda.b hb_rp
hm_route_out:
        pld
        sta.b tcc__r0
        plp
        rtl

;    after php: 5,s n   7,s r
hx_map_radius:
        php
        rep #$30
        lda 5,s
        asl a
        tax
        lda 7,s
        sta.l hx_map_dp+256+hb_br,x
        phd
        lda #hx_map_dp+256
        tcd
        txa
        sta.b hb_n
        lda 7+2,s
        beq hm_rad_leave
        jsr hm_regions
        bra hm_rad_done
hm_rad_leave:
        lda.b hb_reg,x                   ; out of the regions
        bmi hm_rad_done
        sta.b hb_cx
        lda #$FFFF
        sta.b hb_reg,x
        lda.l hx_map_notbit,x
        sta.b hb_i
        ldx #16
-       lda.l hx_map_around,x
        clc
        adc.b hb_cx
        tay
        lda [hb_mp],y
        and.b hb_i
        sta [hb_mp],y
        dex
        dex
        bpl -
hm_rad_done:
        pld
        ; the highest body with a radius sets how far in the checks are entered
        ldx #30
-       lda.l hx_map_dp+256+hb_br,x
        bne +
        dex
        dex
        bpl -
+       inx
        inx
        txa
        lsr a
        sta.l $003C30                    ; bodies in use, times a check's size
        lda #hm_body_end-hm_body0
        sta.l $003C32
        lda #hm_body_end
        sec
        sbc.l $003C34
        sta.l hx_map_dp+256+hb_entry
        plp
        rtl

;  void hx_map_body_tables(u16 bank)
;
;  bodies.tab is at bank:0000, and the bank after it is the regions' masks,
;  which this clears. In forced blank, and after hx_map_setup.
hx_map_body_tables:
        php
        phd
        rep #$30
        lda #hx_map_dp+256
        tcd
        lda 7,s
        sta.b hb_bt+2
        sta.b hb_bd+2
        inc a
        sta.b hb_mp+2
        stz.b hb_bt
        stz.b hb_mp
        ldy #0
        tya
-       sta [hb_mp],y
        iny
        iny
        bne -
        pld
        plp
        rtl

; Every body out of the regions it marked, instead of clearing all 64 KB,
; which is 130 ms: hx_map_enter's way to start clean. In a window that holds
; its own masks, what the last visit left is only a body checked for nothing.
hx_map_regions_clear:
        php
        phd
        rep #$30
        lda #hx_map_dp+256
        tcd
        ldx #30
hm_rc_body:
        lda.b hb_reg,x
        bmi hm_rc_next
        sta.b hb_cx
        stx.b hb_n
        lda #$FFFF
        sta.b hb_reg,x
        lda.l hx_map_notbit,x
        sta.b hb_i
        ldx #16
-       lda.l hx_map_around,x
        clc
        adc.b hb_cx
        tay
        lda [hb_mp],y
        and.b hb_i
        sta [hb_mp],y
        dex
        dex
        bpl -
        ldx.b hb_n
hm_rc_next:
        dex
        dex
        bpl hm_rc_body
        pld
        plp
        rtl

hx_map_x:
        php
        rep #$30
        lda 5,s
        asl a
        tax
        lda.l hx_map_dp+256+hb_bx,x
        HM_WHOLE
        sta.b tcc__r0
        plp
        rtl

hx_map_y:
        php
        rep #$30
        lda 5,s
        asl a
        tax
        lda.l hx_map_dp+256+hb_by,x
        HM_WHOLE
        sta.b tcc__r0
        plp
        rtl

;    after php: 5,s n   7,s slot
hx_map_place3:                           ; three pieces: a 16x16 and two 8x8s
        php
        rep #$30
        lda 7,s
        asl a
        asl a
        asl a
        asl a
        tay
        lda 5,s
        asl a
        tax
        lda.l hx_map_dp+256+hb_bx,x
        HM_WHOLE
        phx
        tyx
        sta.l $003400,x
        sta.l $003410,x
        sta.l $003420,x
        plx
        lda.l hx_map_dp+256+hb_by,x
        HM_WHOLE
        tyx
        sta.l $003402,x
        sta.l $003412,x
        sta.l $003422,x
        plp
        rtl

hx_map_place:
        php
        rep #$30
        lda 7,s
        asl a
        asl a
        asl a
        asl a
        tay
        lda 5,s
        asl a
        tax
        lda.l hx_map_dp+256+hb_bx,x
        HM_WHOLE
        phx
        tyx
        sta.l $003400,x
        sta.l $003410,x
        plx
        lda.l hx_map_dp+256+hb_by,x
        HM_WHOLE
        tyx
        sta.l $003402,x
        sta.l $003412,x
        plp
        rtl

; ---- a cell's record: \1 and \2 its x and y on the stack, already checked
; to be on the map. Leaves A its record's offset, the metatile * 8, with hm_cp
; and Y on the cell itself ----
.MACRO HM_META
        lda \2,s
        asl a
        asl a
        tax
        lda.l hx_map_rows,x
        sta.b hm_cp
        lda.l hx_map_rows+2,x
        sta.b hm_cp+2
        lda \1,s
        asl a
        tay
        lda [hm_cp],y
.ENDM

; ---- branch to \3 if x, y (\1 and \2 on the stack) are past the map ----
.MACRO HM_ON_MAP
        lda \1,s
        cmp.b hm_w
        bcs _hmom\@
        lda \2,s
        cmp.b hm_h
        bcc _hmok\@
_hmom\@:
        brl \3
_hmok\@:
.ENDM

; ---------------------------------------------------------------
;  u16 hx_map_meta(u16 x, u16 y)              the cell's metatile, 0 past the edge
;  u16 hx_map_cell(u16 layer, u16 x, u16 y)   what a layer draws there: 0 past it
;  u16 hx_map_shape_at(u16 x, u16 y)          its collision type, 0 = nothing solid
;  u16 hx_map_attr(u16 x, u16 y)              its attribute
;  u16 hx_map_action(u16 x, u16 y)            its action
;    after php, phd: 7,s the first
; ---------------------------------------------------------------
hx_map_meta:
        php
        phd
        rep #$30
        lda #hx_map_dp
        tcd
        HM_ON_MAP 7, 9, hm_cell_none
        HM_META 7, 9
        lsr a
        lsr a
        lsr a
        brl hm_cell_out

hx_map_cell:
        php
        phd
        rep #$30
        lda #hx_map_dp
        tcd
        HM_ON_MAP 9, 11, hm_cell_none
        HM_META 9, 11
        sta.b hm_tmp
        lda 7,s                          ; the layer's entry: 2 bytes each
        asl a
        clc
        adc.b hm_tmp
        tay
        lda [hm_ra],y
        brl hm_cell_out
hm_cell_none:
        lda #0
hm_cell_out:
        pld
        sta.b tcc__r0
        plp
        rtl

hx_map_shape_at:
        php
        phd
        rep #$30
        lda #hx_map_dp
        tcd
        HM_ON_MAP 7, 9, hm_cell_none
        HM_META 7, 9
        clc
        adc #6
        tay
        lda [hm_ra],y
        brl hm_cell_out

; the attributes and actions are 4 bytes a metatile: half the record's offset
hx_map_attr:
        php
        phd
        rep #$30
        lda #hx_map_dp
        tcd
        HM_ON_MAP 7, 9, hm_cell_none
        HM_META 7, 9
        lsr a
        tay
        lda [hm_rb],y
        brl hm_cell_out

hx_map_action:
        php
        phd
        rep #$30
        lda #hx_map_dp
        tcd
        HM_ON_MAP 7, 9, hm_cell_none
        HM_META 7, 9
        lsr a
        inc a
        inc a
        tay
        lda [hm_rb],y
        brl hm_cell_out

; ---- a layer's entry into this frame's strips, if they hold the cell: \1
; its offset in the record, \2 its row buffer, \3 its column buffer. hm_tmp2 is
; the record, hm_dn and hm_dv where in a row's buffer and a column's, or $FFFF ----
.MACRO HM_SET_STRIP
        lda.b hm_tmp2
        clc
        adc #\1
        tay
        lda [hm_ra],y
        ldx.b hm_dn
        bmi +
        sta.l \2,x
+       ldx.b hm_dv
        bmi +
        sta.l \3,x
+
.ENDM

; ---- a layer's DMA of its 2 bytes: \1 its flag, \2 its offset in the record,
; \3 its tilemap ----
.MACRO HM_SET_DMA
        lda.b \1
        beq _hmsx\@
        lda.b hm_tmp2
        clc
        adc #\2
        sta.b hm_tsrc
        lda.b hm_dv2
        clc
        adc #\3
        sta.b hm_tvram
        VQ_PATCH 4, VQ_S_SIZE, 0
_hmsx\@:
.ENDM

; ---------------------------------------------------------------
;  void hx_map_set(u16 x, u16 y, u16 m)
;
;  Gives a cell metatile m: what it draws, its collision, attribute and
;  action. Shows it if it's in the window. Between hx_map_frame and
;  hx_map_end.
;    after php, phb, phd: 8,s x   10,s y   12,s m
; ---------------------------------------------------------------
hx_map_set:
        php
        phb
        phd
        rep #$30
        lda #hx_map_dp
        tcd
        sep #$20
.accu 8
        lda #:hx_vq_code
        pha
        plb
        rep #$20
.accu 16
        HM_ON_MAP 8, 10, hx_map_set_out
        HM_META 8, 10
        lda 12,s
        asl a
        asl a
        asl a
        sta [hm_cp],y
        sta.b hm_tmp2                    ; its record

        ; in the window?
        lda 8,s
        sec
        sbc.b hm_wl
        cmp #32
        bcs +
        asl a
        sta.b hm_tmp                     ; where in a row
        lda 10,s
        sec
        sbc.b hm_wt
        cmp #32
        bcc hx_map_set_show
+       brl hx_map_set_out
hx_map_set_show:
        ; a strip built this frame holds the cell as it was: it changes too
        asl a
        sta.b hm_dv                      ; where in a column
        lda #$FFFF
        sta.b hm_dn
        lda 10,s
        inc a
        cmp.b hm_brow
        bne +
        lda.b hm_tmp
        sta.b hm_dn
+       lda 8,s
        inc a
        cmp.b hm_bcol
        beq +
        lda #$FFFF
        sta.b hm_dv
+       HM_SET_STRIP 0, hx_map_strip, hx_map_c1
        HM_SET_STRIP 2, hx_map_r2, hx_map_c2
        HM_SET_STRIP 4, hx_map_r3, hx_map_c3

        ; then each layer's 2 bytes, from the record itself
        lda 10,s
        and #31
        asl a
        asl a
        asl a
        asl a
        asl a
        sta.b hm_dv2
        lda 8,s
        and #31
        ora.b hm_dv2
        sta.b hm_dv2                     ; its slot
        lda.l hx_vq_o+4                  ; a chain too full just doesn't show it yet
        sec
        sbc #VQ_S_BASE
        cmp #3*VQ_S_SIZE
        bcs +
        brl hx_map_set_out
+       lda.b hm_rbk
        ora #$0200                       ; 2 bytes
        sta.b hm_tbl
        HM_SET_DMA hm_on1, 0, HM_VMAP1
        HM_SET_DMA hm_on2, 2, HM_VMAP2
        HM_SET_DMA hm_on3, 4, HM_VM3
hx_map_set_out:
        pld
        plb
        plp
        rtl

.ENDS
