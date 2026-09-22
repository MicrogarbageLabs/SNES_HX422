; ============================================================
;  engine.asm — the copy engine, scratch and staging (T5).
;
;  The engine moves bytes between PSRAM, the 2 KB scratch and the 8 KB
;  staging window, and fills any of them. Its registers are at $3C10.
;
;  The engine takes the PSRAM bus whenever it has work, as the SD DMA
;  does, so a job runs with the 65816 parked off PSRAM: hx_copy and
;  hx_fill do that themselves through a stub in WRAM. Since T6 it yields
;  the bus to the ARM's SD DMA and retries whatever that interrupts, so a
;  copy and a card read can run at the same time -- set the registers with
;  hx_engine_setup, ask for it with hx_release_copy, and the release stub
;  starts the copy once the 65816 is parked.
;
;  Cycle stealing (running the engine while the 65816 executes from PSRAM)
;  was tried at core rev 0.7-0.9 and kills the CPU on this cart; see
;  docs/bringup.md.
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
hx_eng_stub    dsb 64                    ; start-and-wait, copied here at init
hx_eng_stuck   dsb 1                     ; 1 = a job never reported finished
.ENDS

.BASE $C0
.SECTION "hx_engine_rt" SEMIFREE ORG ORG_0

; ---------------------------------------------------------------
;  The stub: command in A (8 bit), X/Y 16 bit. It runs from WRAM, so the
;  65816 is provably off PSRAM from before the engine starts until after
;  it has finished. The watchdog stops a core that never clears busy from
;  hanging a game; hx_eng_stuck says it fired.
; ---------------------------------------------------------------
.accu 8
.index 16
hx_eng_stub_src:
        sta.l HX_E_CMD                   ; start it, from WRAM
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
        rtl
hx_eng_done:
        lda #0
        sta.l hx_eng_stuck
        rtl
hx_eng_stub_end:

; Starts the command in A and waits, with the 65816 parked in WRAM.
hx_engine_run:
        jsl hx_eng_stub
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
        rep #$10
.index 16
        lda #0
        sta.l hx_eng_stuck
        ldx #0
-       lda.l hx_eng_stub_src,x
        sta.l hx_eng_stub,x
        inx
        cpx #(hx_eng_stub_end - hx_eng_stub_src)
        bne -
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_engine_setup(u16 dst_space, u32 dst, u16 src_space, u32 src,
;                       u16 len)
;
;  Fills the engine's registers without starting anything, for a job the
;  release stub will start once the 65816 is parked (hx_release_copy).
;    after php: 5 dst_space  7 dst low  9 dst high  11 src_space
;              13 src low   15 src high  17 len
; ---------------------------------------------------------------
hx_engine_setup:
        php
        rep #$30
.accu 16
.index 16
        lda 13,s
        sta.l HX_E_SRC
        lda 15,s
        sep #$20
.accu 8
        sta.l HX_E_SRC+2
        rep #$20
.accu 16
        lda 7,s
        sta.l HX_E_DST
        lda 9,s
        sep #$20
.accu 8
        sta.l HX_E_DST+2
        rep #$20
.accu 16
        lda 17,s
        sta.l HX_E_LEN
        lda 5,s
        asl a
        asl a
        ora 11,s
        sep #$20
.accu 8
        sta.l HX_E_SPACES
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
        lda #1                           ; copy, parked until it is done
        jsr hx_engine_run
        plp
        rtl

; ---------------------------------------------------------------
;  void hx_fill(u16 dst_space, u32 dst, u16 value, u16 len)
;    after php: 5 dst_space  7 dst low  9 dst high  11 value  13 len
; ---------------------------------------------------------------
hx_fill:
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
        lda #2                           ; fill, parked until it is done
        jsr hx_engine_run
        plp
        rtl

.ENDS
