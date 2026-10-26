; ============================================================
;  vblank.asm -- the game's own vblank work: yours to change.
;
;  The runtime's handler runs first, from FPGA block RAM so it keeps
;  going through bus releases: the text layer's upload if one is staged,
;  then OAM, the pads and the mice, and the frame count (or the lag
;  count); then it calls game_vblank, which main.c registers with
;  hx_nmi_set. This is
;  the place for what has to land in vblank: scroll registers, brightness,
;  a palette or tile DMA the game queued.
;
;  The pattern: the game writes SHADOWS (the vb_* variables below) any
;  time during its frame, and this copies them to the PPU. Add shadows as
;  you need them; declare each one in C as extern (main.c does).
;
;  The contract:
;    on entry   A/X/Y 16 bit, D = the handler's own page (use tcc__r* as
;               scratch freely), DB = $7E. Return with rtl; the handler
;               restores everything.
;    when       every vblank, lag frames included, EXCEPT during a bus
;               release (an SD load, hx_frame_begin's copies: the code here
;               is in PSRAM, which the release has lent out). A shadow
;               written then lands at the next vblank after the release.
;    time       vblank is ~2.3 ms on NTSC, and DMA to VRAM/CGRAM/OAM must
;               finish inside it: about 6 KB in all (measured on the cart),
;               less what the runtime moved first (OAM, 544 B; the text
;               layer's 2 KB on the frames it changed).
;    channels   DMA 0 and 7 are the runtime's; 1-6 are free unless the game
;               runs HDMA on them (the mode 7 floor, the FMV players).
;    don't      use the FPGA multiplier ($3C30, HX_MUL*) or the steering
;               page ($3CE8) here if main's code uses them: this interrupts
;               it mid-call. Don't call C library code that might be busy.
;    FMV        hx_fmv_play / hx_fmv_start turn this off for the clip and
;               back on at its end, when the screen holds the clip's
;               leftovers. So: vb_inidisp = $80 before the clip, set the
;               screen up after it, then vb_inidisp = $0F.
;
;  Public domain (CC0). No warranty.
; ============================================================

.include "memmap.asm"

; ---- the shadows: the game writes these, game_vblank applies them ----
.RAMSECTION ".game_vblank_vars" BANK $7E SLOT 2
vb_inidisp      dsb 1           ; $2100: brightness 0-15 ($0F full), bit 7 forced blank
vb_bg1_hofs     dsw 1           ; $210D: BG1 horizontal scroll (the text layer here)
vb_bg1_vofs     dsw 1           ; $210E: BG1 vertical scroll
.ENDS

.BASE $C0
.SECTION "game_vblank" SEMIFREE ORG ORG_0

.accu 16
.index 16
game_vblank:
        sep #$20
.accu 8
        lda.l vb_inidisp
        sta.l $002100

        lda.l vb_bg1_hofs               ; scroll registers: low byte, then high
        sta.l $00210D
        lda.l vb_bg1_hofs+1
        sta.l $00210D
        lda.l vb_bg1_vofs
        sta.l $00210E
        lda.l vb_bg1_vofs+1
        sta.l $00210E

        ; ---- more here: e.g. a palette queued by the game ----
        ;   rep #$20
        ;   lda #$2202 : sta.l $004310  ; A -> B, one register twice: $2122
        ;   ...source, length, CGADD, then lda #$02 : sta.l $00420B (channel 1)

        rep #$20
.accu 16
        rtl

.ENDS
