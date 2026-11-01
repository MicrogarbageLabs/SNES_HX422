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
.DEFINE HM_VBLOCK  $5A00                 ; tile 232, the animated block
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
hm_col      dw                           ; this layer's new column, + 1
hm_row      dw                           ; and row
hm_strips   dw                           ; nonzero: strips in this frame's list
hm_tsrc     dw                           ; the DMA being written: source
hm_tbl      dw                           ;   bank | length << 8
hm_tvram    dw                           ;   VRAM
hm_tmp      dw
hm_left     dw                           ; vblanks until the block changes; 0 = no block
hm_tmp2     dw
hm_tp       dsb 4                        ; the next timeline entry; the spare byte
hm_tstart   dsb 4                        ;   takes a word's write. The timeline
hm_cp       dsb 4                        ; a cell's address
hm_tend     dw                           ; bytes of timeline
hm_tdone    dw                           ; bytes of it read
hm_blen     dw                           ; bytes in a block frame
hm_chr_on   dw                           ; bit n: character n has a new frame
hm_chr_src  dsb 12
hm_chr_bk   dsb 12
hm_attr     dsb 4                        ; tile records, in the file
hm_tb       dsb 4                        ; a deflection table: page, then y << 4 | x
hm_tsel     dw                           ; the bank of the table this axis uses
hm_th       dw                           ; the horizontal table's bank
hm_tv       dw                           ; and the vertical's
hm_cbank    dw                           ; the collision map's
hm_pxw      dw                           ; the map's size in pixels
hm_pxh      dw
hm_qx       dw                           ; a pixel to look at
hm_qy       dw
hm_cell     dw
hm_hit      dw                           ; solid pixels found
hm_sum      dw                           ; what the table says to add, summed
hm_n        dw                           ; a body, * 2
hm_nx       dw                           ; where it's trying to go
hm_ny       dw
hm_bx       dsb 16                       ; bodies, in 13.3
hm_by       dsb 16
hm_lx       dsb 16                       ; each body's slide under way, by axis: 0 = none
hm_ly       dsb 16
.ENDE

.DEFINE HM_ON  0
.DEFINE HM_L   2
.DEFINE HM_T   4
.DEFINE HM_VM  6
.DEFINE HM_RB  8
.DEFINE HM_CB  10

.BASE $00
.RAMSECTION ".hx_map_vars" BANK 0 SLOT 1 ALIGN 256
hx_map_dp         dsb 256
hx_map_attrs      dsb 256                ; by tile: animated tiles from 232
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

; ---------------------------------------------------------------
;  u16 hx_map_frame(u16 x1, u16 y1, u16 x2, u16 y2)
;
;  Builds this frame's list: strips, the block if it changes, the scroll.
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

        HM_SCROLL 0, 8, 0
        HM_SCROLL 1, 10, 1
        HM_SCROLL 2, 12, 0
        HM_SCROLL 3, 14, 1

        ; ---- the animated block ----
        lda.b hm_left
        beq hx_map_noblock
        dec a
        sta.b hm_left
        bne hx_map_noblock
        ; A text upload takes vblank too: it and strips and the block is too
        ; much, and strips can't wait. One vblank late doesn't show.
        lda.b hm_strips
        beq hx_map_block
        lda.l hx_stage_ready
        and #$00FF
        beq hx_map_block
        lda #1
        sta.b hm_left
        bra hx_map_noblock
hx_map_block:
        lda [hm_tp]
        sta.b hm_tsrc
        ldy #2
        lda [hm_tp],y
        clc
        adc.b hm_fbank
        sta.b hm_tbl                     ; a frame is whole KB: length's low byte is 0
        ldy #4
        lda [hm_tp],y
        sta.b hm_left
        lda.l hx_vq_o
        sec
        sbc #VQ_L_SIZE
        sta.l hx_vq_o
        tax
        lda.b hm_tsrc
        sta.w hx_vq_code+1,x
        lda.b hm_tbl
        sta.w hx_vq_code+6,x
        lda.b hm_blen
        xba
        and #$00FF
        sta.w hx_vq_code+11,x
        lda #HM_VBLOCK
        sta.w hx_vq_code+16,x
        ; the next entry, wrapping
        lda.b hm_tdone
        clc
        adc #6
        cmp.b hm_tend
        bcc +
        lda.b hm_tstart
        sta.b hm_tp
        lda.b hm_tstart+2
        sta.b hm_tp+2
        lda #0
        sta.b hm_tdone
        bra hx_map_noblock
+       sta.b hm_tdone
        lda.b hm_tp
        clc
        adc #6
        sta.b hm_tp
        bcc hx_map_noblock
        inc.b hm_tp+2
hx_map_noblock:

        pld
        plb
        lda #0
        sta.b tcc__r0
        plp
        rtl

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
        sta.l hx_map_dp+hm_chr_src,x
        lda 9,s
        and #$00FF
        sta.l hx_map_dp+hm_chr_bk,x
        lda.l hx_map_dp+hm_chr_on
        ora.l hx_map_bits,x
        sta.l hx_map_dp+hm_chr_on
        plp
        rtl

; ---- character \1: three rows, in three small slots, at once ----
.MACRO HM_CHAR
        lda.b hm_chr_on
        and #(1 << \1)
        beq _hmc_no\@
        lda.l hx_vq_o+4
        sec
        sbc #3*VQ_S_SIZE
        sta.l hx_vq_o+4
        tax
        lda.b hm_chr_src+2*\1
        sta.w hx_vq_code+1,x
        clc
        adc #64
        sta.w hx_vq_code+VQ_S_SIZE+1,x
        adc #64
        sta.w hx_vq_code+2*VQ_S_SIZE+1,x
        lda.b hm_chr_bk+2*\1
        ora #$4000                       ; 64 bytes
        sta.w hx_vq_code+6,x
        sta.w hx_vq_code+VQ_S_SIZE+6,x
        sta.w hx_vq_code+2*VQ_S_SIZE+6,x
        lda #(HM_VOBJ + \1 * $20)
        sta.w hx_vq_code+11,x
        lda #(HM_VOBJ + \1 * $20 + $100)
        sta.w hx_vq_code+VQ_S_SIZE+11,x
        lda #(HM_VOBJ + \1 * $20 + $200)
        sta.w hx_vq_code+2*VQ_S_SIZE+11,x
_hmc_no\@:
.ENDM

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
        lda.b hm_chr_on
        beq +
        lda.l hx_stage_ready
        and #$00FF
        beq hx_map_chars
+       brl hx_map_nochars
hx_map_chars:
        HM_CHAR 0
        HM_CHAR 1
        HM_CHAR 2
        HM_CHAR 3
        HM_CHAR 4
        HM_CHAR 5
        stz.b hm_chr_on
hx_map_nochars:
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
        sep #$20
.accu 8
        lda #$03                         ; the list and the scroll
        sta.l hx_vq_go
        rep #$20
.accu 16
        pld
        plb
        plp
        rtl

; ---- everything below is for a load, or for the odd call: not hurried ----

; ---------------------------------------------------------------
;  u16 hx_map_setup(u16 bank)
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
        stz.b hm_tp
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
        ldy #36
        lda [hm_tp],y
        sta.b hm_blen

        ; the layers: offsets are on banks, so the third byte is all of it
        ldy #40+2
        lda [hm_tp],y
        sta.b hm_tmp
        clc
        adc.b hm_fbank
        sta.b hm_ly1+HM_RB
        lda.b hm_tmp
        sta.b hm_ly1+HM_ON
        ldy #44+2
        lda [hm_tp],y
        sta.b hm_tmp
        clc
        adc.b hm_fbank
        sta.b hm_ly2+HM_RB
        lda.b hm_tmp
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
        lda #HM_VMAP1
        sta.b hm_ly1+HM_VM
        lda #HM_VMAP2
        sta.b hm_ly2+HM_VM

        ; the collision map and tables: on banks, so the third byte is all of it
        stz.b hm_tb
        ldy #68+2
        lda [hm_tp],y
        clc
        adc.b hm_fbank
        sta.b hm_th
        ldy #72+2
        lda [hm_tp],y
        clc
        adc.b hm_fbank
        sta.b hm_tv
        ldy #76+2
        lda [hm_tp],y
        clc
        adc.b hm_fbank
        sta.b hm_cbank
        lda.b hm_w
        asl a
        asl a
        asl a
        asl a
        sta.b hm_pxw
        lda.b hm_h
        asl a
        asl a
        asl a
        asl a
        sta.b hm_pxh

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
        cpx #256
        bne -
        rep #$20
.accu 16

        ; the timeline: the first entry is already in VRAM
        stz.b hm_left
        stz.b hm_tdone
        stz.b hm_chr_on
        ldy #14
        lda [hm_tp],y
        beq hx_map_setup_ok              ; no animation
        sta.b hm_tmp
        asl a
        clc
        adc.b hm_tmp
        asl a                            ; entries * 6
        sta.b hm_tend
        ldy #52
        lda [hm_tp],y
        sta.b hm_tstart
        ldy #54
        lda [hm_tp],y
        clc
        adc.b hm_fbank
        sta.b hm_tstart+2
        lda.b hm_tstart
        sta.b hm_tp
        lda.b hm_tstart+2
        sta.b hm_tp+2
        ldy #4
        lda [hm_tp],y
        sta.b hm_left                    ; how long the first shows
        lda.b hm_tend
        cmp #12
        bcc hx_map_setup_ok              ; one entry: nothing ever changes, but
        lda #6                           ; the DMA of it does no harm
        sta.b hm_tdone
        lda.b hm_tp
        clc
        adc #6
        sta.b hm_tp
        bcc hx_map_setup_ok
        inc.b hm_tp+2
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
        lda 7,s
        beq +
        lda #12
+       tax                              ; X: the layer, from hm_ly1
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
        .dw 1, 2, 4, 8, 16, 32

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

; Is pixel hm_qx, hm_qy solid? hm_hit counts it, and hm_sum adds up the table
; at hm_tb's deflection. Past the map's edge is solid: a position below 0
; wraps far past it.
hm_probe:
        lda.b hm_qx
        cmp.b hm_pxw
        bcs hm_probe_off
        lda.b hm_qy
        cmp.b hm_pxh
        bcc +
hm_probe_off:
        inc.b hm_hit
        rts
+       and #$FFF0                       ; a row is 1,024: y * 1024 + x * 2
        asl a
        asl a
        asl a
        asl a
        asl a
        asl a
        sta.b hm_cp
        lda.b hm_qx
        lsr a
        lsr a
        lsr a
        and #$01FE
        ora.b hm_cp
        sta.b hm_cp
        lda.b hm_qy
        xba
        lsr a
        lsr a
        and #$003F
        clc
        adc.b hm_cbank
        sta.b hm_cp+2
        lda [hm_cp]
        bne +
        rts                              ; nothing solid in the cell
+       sta.b hm_tmp                     ; a type's low byte is its page, the high its bank
        and #$FF00
        xba
        clc
        adc.b hm_tsel
        sta.b hm_tb+2
        lda.b hm_tmp
        xba
        and #$FF00
        sta.b hm_tb
        lda.b hm_qy
        and #15
        asl a
        asl a
        asl a
        asl a
        ora.b hm_tb
        sta.b hm_tb
        lda.b hm_qx
        and #15
        ora.b hm_tb
        sta.b hm_tb
        lda [hm_tb]
        and #$00FF
        bne +
        rts                              ; free
+       inc.b hm_hit
        cmp #$0080
        beq +
        eor #$0080                       ; the byte's sign, into the word
        sec
        sbc #$0080
        clc
        adc.b hm_sum
        sta.b hm_sum
+       rts

; hm_hit = is the point at hm_nx, hm_ny solid. Z: it's free
hm_free:
        stz.b hm_hit
        lda.b hm_nx
        HM_WHOLE
        sta.b hm_qx
        lda.b hm_ny
        HM_WHOLE
        sta.b hm_qy
        jsr hm_probe
        lda.b hm_hit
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
        ldx.b hm_n
        lda.b hm_sum
        bne +
        stz.b \6,x                       ; a flat wall ends a slide
        brl \5
+       ldy.b \6,x
        beq _hms_new\@
        eor.b \6,x
        bpl _hms_new\@
        lda.b hm_sum                     ; against the slide under way: turn it round
        eor #$FFFF
        inc a
        sta.b hm_sum
_hms_new\@:
        lda.b hm_sum
        sta.b \6,x
        lda \7,s
        beq +
        eor.b hm_sum
        bpl +
        brl \5
+       lda.b hm_sum
        clc
        adc.b \2,x
        sta.b \1
        jsr hm_free
        beq _hms_ok\@
        ldx.b hm_n
        lda.b \4,x                       ; along the surface alone
        sta.b \3
        jsr hm_free
        beq _hms_ok\@
        brl \5
_hms_ok\@:
        ldx.b hm_n
        lda.b hm_nx
        sta.b hm_bx,x
        lda.b hm_ny
        sta.b hm_by,x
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
        lda #hx_map_dp
        tcd
        lda 7,s
        asl a
        sta.b hm_n
        tax

        ; ---- x: the vertical table says where it slides ----
        lda 9,s
        bne +
        brl hm_move_y
+       clc
        adc.b hm_bx,x
        sta.b hm_nx
        lda 9,s                          ; carry still says if it wrapped
        bmi +
        bcc ++
        brl hm_move_y
+       bcs ++
        brl hm_move_y
++      lda.b hm_by,x
        sta.b hm_ny
        stz.b hm_sum
        lda.b hm_tv
        sta.b hm_tsel
        jsr hm_free
        bne hm_x_blocked
        ldx.b hm_n
        lda.b hm_nx
        sta.b hm_bx,x
        stz.b hm_ly,x                    ; free: no slide under way
        brl hm_move_y
hm_x_blocked:
        HM_SLIDE hm_ny, hm_by, hm_nx, hm_bx, hm_move_y, hm_ly, 11

        ; ---- y, from wherever x got to: the horizontal table ----
hm_move_y:
        ldx.b hm_n
        lda 11,s
        bne +
        brl hm_move_out
+       clc
        adc.b hm_by,x
        sta.b hm_ny
        lda 11,s
        bmi +
        bcc ++
        brl hm_move_out
+       bcs ++
        brl hm_move_out
++      lda.b hm_bx,x
        sta.b hm_nx
        stz.b hm_sum
        lda.b hm_th
        sta.b hm_tsel
        jsr hm_free
        bne hm_y_blocked
        ldx.b hm_n
        lda.b hm_ny
        sta.b hm_by,x
        stz.b hm_lx,x
        brl hm_move_out
hm_y_blocked:
        HM_SLIDE hm_nx, hm_bx, hm_ny, hm_by, hm_move_out, hm_lx, 9
hm_move_out:
        pld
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
        adc.b hm_cbank
        sta.b hm_cp+2
        lda \2,s
        xba
        asl a
        asl a
        and #$FC00
        sta.b hm_cp
        lda \1,s
        asl a
        ora.b hm_cp
        sta.b hm_cp
.ENDM

hx_map_shape_at:
        php
        phd
        rep #$30
        lda #hx_map_dp
        tcd
        HM_COLLIDE_ADDR 7, 9
        lda [hm_cp]
        pld
        sta.b tcc__r0
        plp
        rtl

;    after php, phd: 7,s x   9,s y   11,s t
hx_map_shape:
        php
        phd
        rep #$30
        lda #hx_map_dp
        tcd
        HM_COLLIDE_ADDR 7, 9
        lda 11,s
        sta [hm_cp]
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
        sta.l hx_map_dp+hm_bx,x
        lda 9,s
.REPT HM_FRAC
        asl a
.ENDR
        sta.l hx_map_dp+hm_by,x
        plp
        rtl

hx_map_x:
        php
        rep #$30
        lda 5,s
        asl a
        tax
        lda.l hx_map_dp+hm_bx,x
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
        lda.l hx_map_dp+hm_by,x
        HM_WHOLE
        sta.b tcc__r0
        plp
        rtl

;    after php: 5,s n   7,s slot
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
        lda.l hx_map_dp+hm_bx,x
        HM_WHOLE
        phx
        tyx
        sta.l $003400,x
        sta.l $003410,x
        plx
        lda.l hx_map_dp+hm_by,x
        HM_WHOLE
        tyx
        sta.l $003402,x
        sta.l $003412,x
        plp
        rtl

; ---- hm_cp = the cell at x, y of the layer at X, by rows ----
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
        and #$03E0
        lsr a
        lsr a
        sta.b hm_tmp2                    ; the tile's row
        pla
        and #$000E
        lsr a
        ora.b hm_tmp2
        tay
        sep #$20
.accu 8
        tyx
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
        HM_ATTR_OR
+       ldx #12
        lda.b hm_ly2+HM_ON
        beq hx_map_attr_out
        HM_CELL_ADDR 7, 9
        lda [hm_cp]
        beq hx_map_attr_out
        HM_ATTR_OR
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
