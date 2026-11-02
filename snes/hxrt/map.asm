; ============================================================
;  map.asm -- the overhead map: two scrolling layers of 16x16 tiles, the
;  animated tile block and streamed characters, on the video queue.
;
;  A frame is one call and everything in it is inline: both layers are the
;  same macro twice, and each DMA is written straight into the queue's chains
;  (gfx.asm), so nothing here calls anything. Direct page holds the variables
;  and DB is the chains' bank.
;
;  The tilemaps are 32x32 16x16 cells, 512 pixels each way. Each holds a
;  window of its layer, cells l..l+31 by t..t+31, kept around the camera and
;  clamped to the map, and tilemap slot (x & 31, y & 31) holds cell (x, y).
;  The window moves at most one cell a frame each way, so one row and one
;  column at most: a camera can do 16 pixels a frame for as long as it likes,
;  and a jump needs hx_map_goto. The .hxm has each layer by rows and by
;  columns (docs/map-format.md), so a strip is a DMA straight from PSRAM. It
;  can wrap the tilemap, so it's one or two.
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
hm_rstr     dw                           ; bytes between rows, between columns
hm_cstr     dw
hm_fbank    dw                           ; where the file is
; a layer: on, window left, top, tilemap, bank of the rows, of the columns
hm_ly1      dsb 12
hm_ly2      dsb 12
hm_ly3      dsb 12                       ; BG3, in a zone with a bg3.png
hm_lylow    dsb 28                       ; each layer's HM_RL and HM_CL
hm_aofs     dw                           ; BG1's tile number to its attribute: 64 in a zone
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
hm_aentry   dsb 8                        ; where each turn's chain is entered
hm_turn     dw                           ; this frame's turn, 0-3
hm_ticked   dw                           ; its animations ran
hm_tmp2     dw
hm_tp       dsb 4                        ; the file's header; the spare byte takes a word's write
hm_cp       dsb 4                        ; a cell's address
hm_attr     dsb 4                        ; tile records, in the file
hm_cell     dw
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
hb_cbank    dw                           ; the collision map's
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

.DEFINE HM_ON  0
.DEFINE HM_L   2
.DEFINE HM_T   4
.DEFINE HM_VM  6
.DEFINE HM_RB  8
.DEFINE HM_CB  10
.DEFINE HM_RL  36                        ; low words of the rows and columns, past hm_ly3
.DEFINE HM_CL  38                        ;   at the same 12 bytes a layer: 0 on a bank

.BASE $00
.RAMSECTION ".hx_map_vars" BANK 0 SLOT 1 ALIGN 256
hx_map_dp         dsb 256+hb_bx          ; five pages: the map's, movement's, routes', animations', characters'
hx_map_bx         dsb 32                 ;   hb_bx and hb_by, named for hx_map.h's macros
hx_map_by         dsb 32
hx_map_dp_end     dsb 1280-256-hb_bx-64
hx_map_attrs      dsb 320                ; by slot: animated tiles from 232
.ENDS

.RAMSECTION ".hx_box_ram" BANK $7F SLOT 3
hx_box_map        dsb 512                ; the box's tilemap, 8 rows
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

; ---- a layer's frame ----
; \1 the layer's block in direct page, \2 and \3 its camera x and y on the stack
.MACRO HM_LAYER
        lda.b \1+HM_ON
        bne +
        brl _hml_end\@
+
        stz.b hm_col
        stz.b hm_row

        ; where the window should be
        lda \2,s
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
+       cmp.b \1+HM_L
        beq _hml_x\@
        bcc +
        lda.b \1+HM_L                    ; right: the new column is on the far side
        inc a
        sta.b \1+HM_L
        clc
        adc #32
        sta.b hm_col
        bra _hml_x\@
+       lda.b \1+HM_L                    ; left: the new column is the window's edge
        sta.b hm_col
        dec a
        sta.b \1+HM_L
_hml_x\@:
        lda \3,s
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
+       cmp.b \1+HM_T
        beq _hml_y\@
        bcc +
        lda.b \1+HM_T
        inc a
        sta.b \1+HM_T
        clc
        adc #32
        sta.b hm_row
        bra _hml_y\@
+       lda.b \1+HM_T
        sta.b hm_row
        dec a
        sta.b \1+HM_T
_hml_y\@:

        ; ---- the column ----
        lda.b hm_col
        bne +
        brl _hml_nocol\@
+       dec a
        sta.b hm_col
        sta.b hm_strips
        inc.b hm_strips
        sta.l $003C30                    ; the hardware multiplier
        lda.b hm_cstr
        sta.l $003C32
        lda.b \1+HM_T
        asl a
        clc
        adc.l $003C34
        adc.b \1+HM_CL                    ; no carry: no strip crosses a bank
        sta.b hm_tsrc
        lda.b \1+HM_CB
        clc
        adc.l $003C36                    ; bank, high byte clear
        sta.b hm_tmp                     ; the bank
        lda.b hm_col
        and #31
        sta.b hm_col                     ; its slot
        lda.b \1+HM_T
        and #31
        tay                              ; rows above the wrap: Y
        asl a
        asl a
        asl a
        asl a
        asl a
        ora.b hm_col
        clc
        adc.b \1+HM_VM
        sta.b hm_tvram
        tya
        eor #31
        inc a                            ; 32 - rows
        asl a
        xba
        ora.b hm_tmp
        sta.b hm_tbl
        phy
        VQ_PATCH 2, VQ_C_SIZE, 6
        ply
        tya
        beq _hml_nocol\@                 ; no wrap
        asl a
        xba
        ora.b hm_tmp
        sta.b hm_tmp                     ; second length, for its slot
        lda.b hm_tbl
        xba
        and #$00FF
        clc
        adc.b hm_tsrc
        sta.b hm_tsrc
        lda.b hm_tmp
        sta.b hm_tbl
        lda.b hm_col
        clc
        adc.b \1+HM_VM
        sta.b hm_tvram
        VQ_PATCH 2, VQ_C_SIZE, 6
_hml_nocol\@:

        ; ---- the row ----
        lda.b hm_row
        bne +
        brl _hml_end\@
+       dec a
        sta.b hm_row
        sta.l $003C30
        lda.b hm_rstr
        sta.l $003C32
        lda.b \1+HM_L
        asl a
        clc
        adc.l $003C34
        adc.b \1+HM_RL
        sta.b hm_tsrc
        lda.b \1+HM_RB
        clc
        adc.l $003C36
        sta.b hm_tmp
        lda.b hm_row
        and #31
        asl a
        asl a
        asl a
        asl a
        asl a
        sta.b hm_row                     ; slot row * 32, in words
        lda.b \1+HM_L
        and #31
        tay
        ora.b hm_row
        clc
        adc.b \1+HM_VM
        sta.b hm_tvram
        tya
        eor #31
        inc a
        asl a
        xba
        ora.b hm_tmp
        sta.b hm_tbl
        phy
        VQ_PATCH 4, VQ_S_SIZE, 0
        ply
        lda #1
        sta.b hm_strips
        tya
        beq _hml_end\@
        asl a
        xba
        ora.b hm_tmp
        sta.b hm_tmp
        lda.b hm_tbl
        xba
        and #$00FF
        clc
        adc.b hm_tsrc
        sta.b hm_tsrc
        lda.b hm_tmp
        sta.b hm_tbl
        lda.b hm_row
        clc
        adc.b \1+HM_VM
        sta.b hm_tvram
        VQ_PATCH 4, VQ_S_SIZE, 0
_hml_end\@:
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

        HM_LAYER hm_ly1, 8, 10
        HM_LAYER hm_ly2, 12, 14
        HM_LAYER hm_ly3, 12, 14          ; BG3 lies on the ground: BG2's camera

        HM_SCROLL 0, 8, 0
        HM_SCROLL 1, 10, 1
        HM_SCROLL 2, 12, 0
        HM_SCROLL 3, 14, 1
        lda.b hm_ly3+HM_ON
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
        lda.b hm_bx_dirty                ; the box's text, 512 bytes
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
        lda #:hx_box_map                 ; 512: its low byte is 0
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
        lda #$0017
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
        stz.b hm_bb
        lda.b hm_bx_y
        eor #$FFFF                       ; -y - 1
        and #$03FF
        sep #$20
.accu 8
        sta.b hm_bb+2
        xba
        sta.b hm_bb+3
        rep #$20
.accu 16
        HB_TABLE 3, 4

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
;  void hx_box_show(u16 y, u16 lines)
;
;  The box's top line, and how many of its 64 show: 0 hides it. Any frame, any
;  line, so sliding and opening are just calling this.
;    after php: 5,s y   7,s lines
; ---------------------------------------------------------------
hx_box_show:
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

; ---------------------------------------------------------------
;  void hx_box_print(u16 x, u16 row, const char *s)
;
;  Into the box's map: row 0-5 inside its border, x 0-29.
;    after php, phd: 7,s x   9,s row   11,s s low   13,s s bank
; ---------------------------------------------------------------
hx_box_print:
        php
        phd
        rep #$30
        lda #hx_map_dp
        tcd
        lda 11,s
        sta.b hm_cp
        lda 13,s
        sta.b hm_cp+2
        lda 9,s
        inc a
        asl a
        asl a
        asl a
        asl a
        asl a
        clc
        adc 7,s
        inc a                            ; past the border
        asl a
        tax
        ldy #0
-       lda [hm_cp],y
        and #$00FF
        beq +
        clc
        adc #416-32                      ; the font's first character
        ora #$2C00                       ; palette 3, in front
        sta.l hx_box_map,x
        inx
        inx
        iny
        bra -
+       lda #1
        sta.b hm_bx_dirty
        pld
        plp
        rtl

; ---- the frame, edge to edge: nothing beside it on BG3's lines would have water.
; Rows 0 and 7 are border, 1-6 text, columns 0 and 31 border ----
; void hx_box_clear(void)
hx_box_clear:
        php
        rep #$30
        ldx #0
-       lda #576                         ; what isn't box: BG3's empty tile
        sta.l hx_box_map,x
        inx
        inx
        cpx #512
        bne -
        ldy #6
        ldx #32*2+1*2
--      phy
        ldy #30
-       lda #$2C00+416                   ; the font's space: solid fill
        sta.l hx_box_map,x
        inx
        inx
        dey
        bne -
        inx
        inx
        inx
        inx
        ply
        dey
        bne --
        ; corner char 622, top 623, side 638; flips make the rest
        lda #$2C00+622
        sta.l hx_box_map
        ora #$4000
        sta.l hx_box_map+31*2
        ora #$8000
        sta.l hx_box_map+7*64+31*2
        and #$BFFF
        sta.l hx_box_map+7*64
        ldx #30*2-2
-       lda #$2C00+623
        sta.l hx_box_map+1*2,x
        ora #$8000
        sta.l hx_box_map+7*64+1*2,x
        dex
        dex
        bpl -
        ldx #5*64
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
;  void hx_box_font(void)    forced blank: the font, opaque, and the border
;
;  Each 1-bit row becomes fill, text and a shadow down and right of it.
; ---------------------------------------------------------------
hx_box_font:
        php
        phd
        sep #$20
.accu 8
        rep #$10
        lda #$80
        sta.l $002115
        rep #$20
.accu 16
        lda #$0D00
        sta.l $002116
        lda #hx_map_dp
        tcd
        sep #$20
.accu 8
        ldx #0
hx_box_row:
        lda.l hx_text_font,x
        sta.b hm_tmp                     ; the text
        lda #0
        pha
        rep #$20
.accu 16
        txa
        and #$0007
        sep #$20
.accu 8
        beq +
        lda.l hx_text_font-1,x           ; the row above
        sta 1,s
+       pla
        sta.b hm_tmp2
        lsr a
        ora.b hm_tmp2
        sta.b hm_tmp2
        lda.b hm_tmp
        lsr a
        ora.b hm_tmp2
        sta.b hm_tmp2                    ; shadow: right, down, and both
        lda.b hm_tmp
        eor #$FF
        and.b hm_tmp2
        sta.b hm_tmp2                    ; not over the text
        ora.b hm_tmp
        eor #$FF                         ; fill
        ora.b hm_tmp                     ; plane 0: fill and text
        sta.l $002118
        lda.b hm_tmp2
        ora.b hm_tmp                     ; plane 1: shadow and text
        sta.l $002119
        inx
        cpx #760
        bne hx_box_row

        ; the border, in the last tile of BG3's first row
        rep #$20
.accu 16
        lda #$1370                       ; character 622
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
        pld
        plp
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
        ldy #66
        lda [hm_tp],y
        sta.b hm_cstr

        ; the layers: the third byte is the bank, the low word where in it
        ; and a layer is there if the offset isn't 0: any part of it, as one can be in bank 0
        ldy #40
        lda [hm_tp],y
        sta.b hm_ly1+HM_RL
        ldy #44
        lda [hm_tp],y
        sta.b hm_ly2+HM_RL
        ldy #56
        lda [hm_tp],y
        sta.b hm_ly1+HM_CL
        ldy #60
        lda [hm_tp],y
        sta.b hm_ly2+HM_CL
        ldy #80
        lda [hm_tp],y
        sta.b hm_ly3+HM_RL
        ldy #84
        lda [hm_tp],y
        sta.b hm_ly3+HM_CL
        ldy #40+2
        lda [hm_tp],y
        sta.b hm_tmp
        clc
        adc.b hm_fbank
        sta.b hm_ly1+HM_RB
        lda.b hm_tmp
        ora.b hm_ly1+HM_RL
        sta.b hm_ly1+HM_ON
        ldy #44+2
        lda [hm_tp],y
        sta.b hm_tmp
        clc
        adc.b hm_fbank
        sta.b hm_ly2+HM_RB
        lda.b hm_tmp
        ora.b hm_ly2+HM_RL
        sta.b hm_ly2+HM_ON
        ldy #56+2
        lda [hm_tp],y
        clc
        adc.b hm_fbank
        sta.b hm_ly1+HM_CB
        ldy #60+2
        lda [hm_tp],y
        clc
        adc.b hm_fbank
        sta.b hm_ly2+HM_CB
        ldy #80+2                        ; BG3, by rows and columns
        lda [hm_tp],y
        sta.b hm_tmp
        clc
        adc.b hm_fbank
        sta.b hm_ly3+HM_RB
        lda.b hm_tmp
        ora.b hm_ly3+HM_RL
        sta.b hm_ly3+HM_ON
        ldy #84+2
        lda [hm_tp],y
        clc
        adc.b hm_fbank
        sta.b hm_ly3+HM_CB
        stz.b hm_ly3+HM_VM               ; its tilemap is at $0000
        stz.b hm_aofs
        ldy #88
        lda [hm_tp],y
        beq +
        lda #64
        sta.b hm_aofs
+       lda #HM_VMAP1
        sta.b hm_ly1+HM_VM
        lda #HM_VMAP2
        sta.b hm_ly2+HM_VM

        ; the collision map and tables: on banks, so the third byte is all of it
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
        ldy #76+2
        lda [hm_tp],y
        clc
        adc.b hm_fbank
        sta.l hx_map_dp+256+hb_cbank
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

        ; the tile records' attributes
        ldy #20
        lda [hm_tp],y
        sta.b hm_attr
        lda.b hm_fbank
        sta.b hm_attr+2
        ldy #0
        sep #$20
.accu 8
        tyx
-       lda [hm_attr],y
        sta.l hx_map_attrs,x
        iny
        iny
        iny
        iny
        inx
        cpx #320
        bne -
        rep #$20
.accu 16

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
;  void hx_map_seed(u16 layer, u16 l, u16 t)
;
;  Sets a layer's window and fills its tilemap: forced blank.
;    after php, phd: 7,s layer   9,s l   11,s t
; ---------------------------------------------------------------
hx_map_seed:
        php
        phd
        rep #$30
        lda #hx_map_dp
        tcd
        lda 7,s                          ; X: the layer, by 12, from hm_ly1
        asl a
        asl a
        sta.b hm_tmp
        asl a
        clc
        adc.b hm_tmp
        tax
        lda 9,s
        sta.b hm_ly1+HM_L,x
        lda 11,s
        sta.b hm_ly1+HM_T,x
        lda.b hm_ly1+HM_ON,x
        bne +
        pld
        plp
        rtl
+       sep #$20
.accu 8
        lda #$80
        sta.l $002115
        lda #$01
        sta.l $004310
        lda #$18
        sta.l $004311
        rep #$20
.accu 16
        stz.b hm_tmp                     ; rows done
hx_map_seed_row:
        ; world row t + n, into slot (t + n) & 31
        lda.b hm_ly1+HM_T,x
        clc
        adc.b hm_tmp
        sta.b hm_row
        sta.l $003C30
        lda.b hm_rstr
        sta.l $003C32
        lda.b hm_ly1+HM_L,x
        asl a
        clc
        adc.l $003C34
        adc.b hm_ly1+HM_RL,x
        sta.b hm_tsrc
        lda.b hm_ly1+HM_RB,x
        clc
        adc.l $003C36
        sta.b hm_tbl                     ; bank
        lda.b hm_row
        and #31
        asl a
        asl a
        asl a
        asl a
        asl a
        sta.b hm_row                     ; slot row, in words
        lda.b hm_ly1+HM_L,x
        and #31
        sta.b hm_col                     ; slots before the wrap's start
        ora.b hm_row
        clc
        adc.b hm_ly1+HM_VM,x
        sta.l $002116
        lda.b hm_tsrc
        sta.l $004312
        lda.b hm_col
        eor #31
        inc a
        asl a
        sta.l $004315
        sep #$20
.accu 8
        lda.b hm_tbl
        sta.l $004314
        lda #$02
        sta.l $00420B
        rep #$20
.accu 16
        lda.b hm_col
        beq hx_map_seed_next
        lda.b hm_row                     ; the wrapped part: the source runs on
        clc
        adc.b hm_ly1+HM_VM,x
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
hx_map_seed_next:
        inc.b hm_tmp
        lda.b hm_tmp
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
+       and #$FFF0                       ; a row is 1,024: y * 1024 + x * 2
        asl a
        asl a
        asl a
        asl a
        asl a
        asl a
        sta.b hb_cp
        lda.b hb_qx
        lsr a
        lsr a
        lsr a
        and #$01FE
        ora.b hb_cp
        sta.b hb_cp
        lda.b hb_qy
        xba
        lsr a
        lsr a
        and #$003F
        clc
        adc.b hb_cbank
        sta.b hb_cp+2
        lda [hb_cp]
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
;  u16  hx_map_shape_at(u16 x, u16 y)        a cell's collision type
;  void hx_map_shape(u16 x, u16 y, u16 t)    gives a cell that type
; ---------------------------------------------------------------
.MACRO HM_COLLIDE_ADDR
        lda \2,s                         ; a row is 1,024 bytes
        lsr a
        lsr a
        lsr a
        lsr a
        lsr a
        lsr a
        clc
        adc.b hb_cbank
        sta.b hb_cp+2
        lda \2,s
        xba
        asl a
        asl a
        and #$FC00
        sta.b hb_cp
        lda \1,s
        asl a
        ora.b hb_cp
        sta.b hb_cp
.ENDM

hx_map_shape_at:
        php
        phd
        rep #$30
        lda #hx_map_dp+256
        tcd
        HM_COLLIDE_ADDR 7, 9
        lda [hb_cp]
        pld
        sta.b tcc__r0
        plp
        rtl

;    after php, phd: 7,s x   9,s y   11,s t
hx_map_shape:
        php
        phd
        rep #$30
        lda #hx_map_dp+256
        tcd
        HM_COLLIDE_ADDR 7, 9
        lda 11,s
        sta [hb_cp]
        pld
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

; ---- hb_cp = the cell at x, y of the layer at X, by rows ----
; \1 and \2: x and y on the stack
.MACRO HM_CELL_ADDR
        lda \2,s
        sta.l $003C30
        lda.b hm_rstr
        sta.l $003C32
        lda \1,s
        asl a
        clc
        adc.l $003C34
        adc.b hm_ly1+HM_RL,x
        sta.b hm_cp
        lda.b hm_ly1+HM_RB,x
        clc
        adc.l $003C36
        sta.b hm_cp+2
.ENDM

; ---------------------------------------------------------------
;  u16 hx_map_cell(u16 layer, u16 x, u16 y)    the cell, or 0 past the edge
;    after php, phd: 7,s layer   9,s x   11,s y
; ---------------------------------------------------------------
hx_map_cell:
        php
        phd
        rep #$30
        lda #hx_map_dp
        tcd
        lda 7,s
        beq +
        lda #12
+       tax
        lda.b hm_ly1+HM_ON,x
        beq hx_map_cell_none
        lda 9,s
        cmp.b hm_w
        bcs hx_map_cell_none
        lda 11,s
        cmp.b hm_h
        bcs hx_map_cell_none
        HM_CELL_ADDR 9, 11
        lda [hm_cp]
        bra hx_map_cell_out
hx_map_cell_none:
        lda #0
hx_map_cell_out:
        pld
        sta.b tcc__r0
        plp
        rtl

; ---- the attribute of the cell in A, or'd into hm_tmp ----
.MACRO HM_ATTR_OR
        pha
        ldy #\1
        and #$03E0
        lsr a
        lsr a
        sta.b hm_tmp2                    ; the tile's row
        pla
        and #$000E
        lsr a
        ora.b hm_tmp2
        cpy #0
        beq +
        clc
        adc.b hm_aofs
+       tax
        sep #$20
.accu 8
        lda.l hx_map_attrs,x
        ora.b hm_tmp
        sta.b hm_tmp
        rep #$20
.accu 16
.ENDM

; ---------------------------------------------------------------
;  u16 hx_map_attr(u16 x, u16 y)    both layers' attributes, or'd; 0 past
;                                   the edge
;    after php, phd: 7,s x   9,s y
; ---------------------------------------------------------------
hx_map_attr:
        php
        phd
        rep #$30
        lda #hx_map_dp
        tcd
        stz.b hm_tmp
        lda 7,s
        cmp.b hm_w
        bcs +
        lda 9,s
        cmp.b hm_h
        bcc hx_map_attr_in
+       brl hx_map_attr_out
hx_map_attr_in:
        ldx #0
        lda.b hm_ly1+HM_ON
        beq +
        HM_CELL_ADDR 7, 9
        lda [hm_cp]
        beq +
        HM_ATTR_OR 1
+       ldx #12
        lda.b hm_ly2+HM_ON
        beq hx_map_attr_out
        HM_CELL_ADDR 7, 9
        lda [hm_cp]
        beq hx_map_attr_out
        HM_ATTR_OR 0
hx_map_attr_out:
        lda.b hm_tmp
        and #$00FF
        pld
        sta.b tcc__r0
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_map_set(u16 layer, u16 x, u16 y, u16 cell)
;
;  Changes a cell, and shows it if it's in the window. Between hx_map_frame
;  and hx_map_end.
;    after php, phb, phd: 8,s layer   10,s x   12,s y   14,s cell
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
        lda 8,s
        beq +
        lda #12
+       tax
        lda.b hm_ly1+HM_ON,x
        beq +
        lda 10,s
        cmp.b hm_w
        bcs +
        lda 12,s
        cmp.b hm_h
        bcc hx_map_set_in
+       brl hx_map_set_out
hx_map_set_in:

        ; by rows
        HM_CELL_ADDR 10, 12
        lda 14,s
        sta [hm_cp]
        lda.b hm_cp
        sta.b hm_tsrc                    ; the shown copy's source: this cell
        lda.b hm_cp+2
        ora #$0200                       ; 2 bytes
        sta.b hm_tbl
        ; by columns
        lda 10,s
        sta.l $003C30
        lda.b hm_cstr
        sta.l $003C32
        lda 12,s
        asl a
        clc
        adc.l $003C34
        adc.b hm_ly1+HM_CL,x
        sta.b hm_cp
        lda.b hm_ly1+HM_CB,x
        clc
        adc.l $003C36
        sta.b hm_cp+2
        lda 14,s
        sta [hm_cp]

        ; in the window?
        lda 10,s
        sec
        sbc.b hm_ly1+HM_L,x
        cmp #32
        bcs +
        lda 12,s
        sec
        sbc.b hm_ly1+HM_T,x
        cmp #32
        bcc hx_map_set_show
+       brl hx_map_set_out
hx_map_set_show:
        lda 12,s
        and #31
        asl a
        asl a
        asl a
        asl a
        asl a
        sta.b hm_tmp
        lda 10,s
        and #31
        ora.b hm_tmp
        clc
        adc.b hm_ly1+HM_VM,x
        sta.b hm_tvram
        lda.l hx_vq_o+4                  ; a full chain just doesn't show it yet
        cmp #VQ_S_BASE
        beq hx_map_set_out
        VQ_PATCH 4, VQ_S_SIZE, 0
hx_map_set_out:
        pld
        plb
        plp
        rtl

.ENDS
