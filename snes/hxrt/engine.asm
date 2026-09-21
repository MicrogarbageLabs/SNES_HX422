; ============================================================
;  engine.asm — the copy engine, scratch and staging (T5).
;
;  The engine moves bytes between PSRAM, the 2 KB scratch and the 8 KB
;  staging window, and fills any of them. Its registers are at $3C10.
;
;  Since core rev 0.7 (T6) the engine takes only PSRAM cycles the SNES is
;  not using, so it runs alongside a 65816 executing from PSRAM: no WRAM
;  stub, no release, call it whenever. It yields the bus to the ARM's SD
;  DMA, which still seizes everything, and retries what that interrupts.
;
;  hx_copy and hx_fill block until the job is done; hx_copy_start and
;  hx_fill_start return at once and hx_engine_busy says when it has
;  finished, so a frame can start a copy and get on with something else.
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

.DEFINE HX_E_SRC      $003C10            ; +0..2 source byte address
.DEFINE HX_E_DST      $003C13            ; +0..2 destination
.DEFINE HX_E_LEN      $003C16            ; +0..1 length in bytes
.DEFINE HX_E_SPACES   $003C18            ; bits 1:0 source, 3:2 destination
.DEFINE HX_E_FILL     $003C19
.DEFINE HX_E_CMD      $003C1A            ; 1 = copy, 2 = fill
.DEFINE HX_E_STATUS   $003C1B            ; bit 0 = busy

.BASE $00
.RAMSECTION ".hx_engine_vars" BANK 0 SLOT 1
hx_eng_stuck   dsb 1                     ; 1 = a job never reported finished
hx_eng_nowait  dsb 1                     ; 1 = the caller wants it started, not waited on
.ENDS

.BASE $C0
.SECTION "hx_engine_rt" SEMIFREE ORG ORG_0

; ---------------------------------------------------------------
;  Starts the command in A (8 bit) and waits for it. X/Y 16 bit.
;  The watchdog is only there so a core that never clears busy cannot
;  hang a game; hx_eng_stuck says it fired.
; ---------------------------------------------------------------
hx_engine_run:
        sta.l HX_E_CMD
        ldy #8
hx_eng_outer:
        ldx #0
hx_eng_inner:
        lda.l HX_E_STATUS
        and #$01
        beq hx_eng_done
        dex
        bne hx_eng_inner
        dey
        bne hx_eng_outer
        lda #1
        sta.l hx_eng_stuck
        rts
hx_eng_done:
        lda #0
        sta.l hx_eng_stuck
        rts

; ---------------------------------------------------------------
;  u16 hx_engine_busy(void)   1 while a job is still running
; ---------------------------------------------------------------
hx_engine_busy:
        php
        sep #$20
.accu 8
        lda.l HX_E_STATUS
        and #$01
        rep #$30
.accu 16
.index 16
        and #$00FF
        sta.b tcc__r0
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_engine_init(void)   — called by hx_init
; ---------------------------------------------------------------
hx_engine_init:
        php
        sep #$20
.accu 8
        lda #0
        sta.l hx_eng_stuck
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_copy(u16 dst_space, u32 dst, u16 src_space, u32 src, u16 len)
;    after php: 5 dst_space  7 dst low  9 dst high  11 src_space
;              13 src low   15 src high  17 len
;  Spaces: 0 PSRAM, 1 scratch, 2 staging. PSRAM addresses and lengths
;  are rounded down to even; scratch and staging are byte addressed.
; ---------------------------------------------------------------
hx_copy:
        php
        sep #$20
.accu 8
        lda #0
        sta.l hx_eng_nowait
        plp
        bra hx_copy_body
hx_copy_start:                           ; same arguments; returns at once
        php
        sep #$20
.accu 8
        lda #1
        sta.l hx_eng_nowait
        plp
hx_copy_body:
        php
        rep #$30
.accu 16
.index 16
        lda 13,s                         ; source
        sta.l HX_E_SRC
        lda 15,s
        sep #$20
.accu 8
        sta.l HX_E_SRC+2
        rep #$20
.accu 16
        lda 7,s                          ; destination
        sta.l HX_E_DST
        lda 9,s
        sep #$20
.accu 8
        sta.l HX_E_DST+2
        rep #$20
.accu 16
        lda 17,s                         ; length
        sta.l HX_E_LEN
        lda 5,s                          ; spaces: destination in bits 3:2
        asl a
        asl a
        ora 11,s
        sep #$20
.accu 8
        sta.l HX_E_SPACES
        lda.l hx_eng_nowait
        beq +
        lda #1                           ; start it and come straight back
        sta.l HX_E_CMD
        plp
        rtl
+       lda #1                           ; copy, and wait for it
        jsr hx_engine_run
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_fill(u16 dst_space, u32 dst, u16 value, u16 len)
;    after php: 5 dst_space  7 dst low  9 dst high  11 value  13 len
; ---------------------------------------------------------------
hx_fill:
        php
        sep #$20
.accu 8
        lda #0
        sta.l hx_eng_nowait
        plp
        bra hx_fill_body
hx_fill_start:                           ; same arguments; returns at once
        php
        sep #$20
.accu 8
        lda #1
        sta.l hx_eng_nowait
        plp
hx_fill_body:
        php
        rep #$30
.accu 16
.index 16
        lda 7,s
        sta.l HX_E_DST
        lda 9,s
        sep #$20
.accu 8
        sta.l HX_E_DST+2
        rep #$20
.accu 16
        lda 13,s
        sta.l HX_E_LEN
        lda 5,s
        asl a
        asl a                            ; a fill reads nothing, so the
        sep #$20                         ; source space is left at PSRAM
.accu 8
        sta.l HX_E_SPACES
        lda 11,s
        sta.l HX_E_FILL
        lda.l hx_eng_nowait
        beq +
        lda #2                           ; start it and come straight back
        sta.l HX_E_CMD
        plp
        rtl
+       lda #2                           ; fill, and wait for it
        jsr hx_engine_run
        plp
        rtl

.ENDS
