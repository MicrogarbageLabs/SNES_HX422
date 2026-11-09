/* ============================================================
 *  hx_fmv2.c -- the two-layer FMV player's setup: read the .hxv header
 *  (version 3), set the PPU and the stream port up for the clip, cue the
 *  soundtrack, and hand over to the frame loop in hxrt/fmv2.asm.
 *
 *  The header (tools/hx422_fmv2l_pack.c) lists every run: where it sits in
 *  the record, its target, and its VRAM address for each parity. Those go
 *  straight into the loop's tables, so nothing about the VRAM plan is
 *  repeated here. What the loop does fix (its lines, the 4,096-byte siphon
 *  passes) is checked against the header.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx_audio.h"
#include "hx_audio_hw.h"
#include "hx_internal.h"
#include "hx_fmv2.h"

/* hxrt/fmv2.asm: the loop's tables */
extern u16 hx_fv2_rn[6], hx_fv2_rt[24], hx_fv2_rv[24], hx_fv2_rl[24];
extern u16 hx_fv2_sv[4], hx_fv2_flip[2];
extern u16 hx_fv2_boxn, hx_fv2_box;

u16 hx_fmv2_nobox;                       /* 1 = don't draw the subtitle box (hx_fmv_set_box) */

extern hx_wav hx_mus;                    /* hx_stream.c */

#define HD        44u                    /* the header: RIFF 12 + "fmt " 24 + chunk 8 */
#define HD_LOAD   2560UL                 /* header + static block (ends at 2,124; version 3 at 2,028) */
#define SIPHON    4096u                  /* the loop's siphon pass (fmv2.asm) */
#define SIPHON5   680u                   /* channel 5's part of it (170 lines), the gradient's under +222 */

#define REG(a)    (*(volatile u8 *)(a))
#define REGW(a)   (*(volatile u16 *)(a))

static u16 rd16(const u8 *b) { return (u16)b[0] | ((u16)b[1] << 8); }
static u32 rd32(const u8 *b) { return (u32)rd16(b) | ((u32)rd16(b + 2) << 16); }

static u16 payload;                      /* the record's bytes before its padding */

/* one general DMA on channel 7 (A to B): setup only, before the loop */
/* The clears read one zero byte. It lives in bank-0 low RAM (fmv2.asm):
 * PVSnesLib's 816-tcc builds (u32)& by sign-extending the low address
 * instead of taking the bank, so a byte in $7E:2000+ came out as $00:2xxx,
 * open bus, and the "clear" filled VRAM with noise (the striped blank
 * subtitle tile on the cart). Our fork takes the bank; the byte stays put
 * so either compiler works. */
extern u16 hx_fv2_zero;
static void dma7(u8 mode, u8 breg, u32 src, u16 len) {
    REG(0x004370) = mode;
    REG(0x004371) = breg;
    REGW(0x004372) = (u16)src;
    REG(0x004374) = (u8)(src >> 16);
    REGW(0x004375) = len;
    REG(0x00420B) = 0x80;
}

u16 hx_fmv2_runs(const u8 *hd) {
    u16 k, n, ph, last, b, p, i, len, at, sv, boxn;
    const u8 *e;

    for (i = 0; i < 6; i++) hx_fv2_rn[i] = 0;
    sv = 0;
    /* the subtitle box: bytes after V2's runs that the loop reads itself
     * (the port hands them out in record order like any other) */
    boxn = hd[218];
    hx_fv2_moon = hd[219] ? 1 : 0;       /* a 3D clip's moon (tools/r3d_hxv.c): 6 bytes, not a box */
    hx_fv2_fam = hd[221] == 1 ? 1 : 0;   /* a 3D clip in colour families: 4 more (COLDATA, the brightness) */
    if (hd[221] > 1) return HX_ST_FORMAT;
    /* the sky's gradient (r3d_ref -skybg2, +222): HDMA channel 5 writes CGRAM 0 every line from a WRAM
     * table each record carries (a run, target 2, into the buffer of its parity: 768 B each), so the
     * siphon is 3,416 B a pass; the backdrop out of the subtract. The standalone loop only */
    hx_fv2_grad = hd[222] == 1 ? 1 : 0;
    if (hd[222] > 1 || (hx_fv2_grad && !hx_fv2_fam)) return HX_ST_FORMAT;
    if (hd[223] > 1 || (hd[223] && !hd[219])) return HX_ST_FORMAT;   /* the sky's bands on BG2 ride the moon's path */
    if (hx_fv2_moon || hx_fv2_fam) {
        if (boxn != (hx_fv2_moon ? 6 : 0) + (hx_fv2_fam ? 4 : 0)) return HX_ST_FORMAT;
    } else if (boxn != 0 && boxn != 4) return HX_ST_FORMAT;
    hx_fv2_math = hx_fv2_grad ? 0x8142 : hx_fv2_fam ? 0xA142 : 0x2102;   /* CGWSEL | CGADSUB << 8 (fmv2.asm F2_MATH) */
    hx_fv2_boxn = boxn;
    n = rd16(hd + 72);
    if (n == 0 || n > 13) return HX_ST_FORMAT;
    at = 0;
    last = 0;
    for (k = 0; k < n; k++) {
        e = hd + 74 + k * 12;
        len = rd16(e + 2);
        ph = e[4];
        if (ph > 3 && last <= 3) at += boxn;   /* the box, between V2 and what follows */
        /* contiguous and in the order they're used: the port reads on */
        if (rd16(e) != at || ph < last || ph > 5 || e[5] > 2 || len == 0) return HX_ST_FORMAT;
        if (e[5] == 2 && (!hx_fv2_grad || ph == 0 || ph == 2 || rd16(e + 6) + len > 768u
                          || rd16(e + 8) < 768u || rd16(e + 8) + len > 1536u)) return HX_ST_FORMAT;   /* the gradient's buffers */
        at += len;
        last = ph;
        if (ph == 0 || ph == 2) {        /* S0, S1: one run, the loop's pass */
            if (e[5] || len != (hx_fv2_grad ? SIPHON - SIPHON5 : SIPHON)) return HX_ST_FORMAT;
            for (p = 0; p < 2; p++) hx_fv2_sv[ph + p] = rd16(e + 6 + p * 2);
            sv |= ph ? 2 : 1;
        } else if (ph == 4) {            /* S2 carries nothing */
            return HX_ST_FORMAT;
        } else {                         /* V1, V2, V0 */
            b = ph >> 1;                 /* 1 -> 0, 3 -> 1, 5 -> 2 */
            for (p = 0; p < 2; p++) {
                i = hx_fv2_rn[b * 2 + p];
                if (i >= 4) return HX_ST_FORMAT;
                hx_fv2_rt[(b * 2 + p) * 4 + i] = e[5];
                hx_fv2_rv[(b * 2 + p) * 4 + i] = rd16(e + 6 + p * 2);
                hx_fv2_rl[(b * 2 + p) * 4 + i] = len;
                hx_fv2_rn[b * 2 + p] = i + 1;
            }
        }
    }
    if (sv != 3 || !hx_fv2_rn[4] || (boxn && !hx_fv2_rn[2]) || at > (u16)HX_FMV2_REC) return HX_ST_FORMAT;
    payload = at;
    for (p = 0; p < 2; p++) hx_fv2_flip[p] = (u16)hd[240 + p] | ((u16)hd[242 + p] << 8);
    return HX_OK;
}

/* Each BG scroll register takes two writes, low then high. A macro on a
 * constant address: through a helper taking the address as a u16, 816-tcc
 * built the pointer's bank from the value, and the scrolls never reached the
 * PPU (the picture sat 16 lines high and 8 px left on the cart). */
#define SCROLL(a, v) do { REG(a) = (u8)(v); REG(a) = (u8)((v) >> 8); } while (0)

void hx_fmv2_ppu(const u8 *hd) {
    u32 zsrc;
    u16 v;
    hx_fv2_zero = 0;
    zsrc = (u32)&hx_fv2_zero;            /* $00:03CF, from either compiler */

    REG(0x002100) = 0x80;
    REG(0x00420C) = 0;                   /* no HDMA */
    REG(0x002105) = 0x01;                /* mode 1, BG3 at the back */
    REG(0x002106) = 0;
    REG(0x002107) = hd[244];             /* BG1 and BG2 share the map */
    REG(0x002108) = hd[244];
    REG(0x002109) = hd[245];
    REG(0x00210B) = hd[240];             /* the even frame's bases */
    REG(0x00210C) = hd[242];
    v = rd16(hd + 248);
    SCROLL(0x00210D, v);                   /* BG1 */
    SCROLL(0x002111, v);                   /* BG3 */
    v = rd16(hd + 250);
    SCROLL(0x00210E, v);
    SCROLL(0x002112, v);
    v = rd16(hd + 252);
    SCROLL(0x00210F, v);                 /* BG2: the subtitle band */
    v = rd16(hd + 254);
    SCROLL(0x002110, v);
    REG(0x00212C) = 0x01;                /* main: BG1 (the loop adds BG2) */
    REG(0x00212D) = 0x04;                /* sub: BG3, added to BG1 */
    /* The windows (fmv2.asm has the band's side of it):
     * - the side columns: window 1 is x 8-247, and BG1 (main) and BG3 (sub)
     *   are masked outside it, leaving the backdrop (CGRAM 0, black) plus
     *   COLDATA (black). That was colour window 1's clip to black, but the
     *   colour window is the subtitle box's now;
     * - the box: window 2, x from the stream (empty without one), the
     *   colour window, where the box's lines halve BG1;
     * - BG2's mask is window 1 OR NOT window 2, the whole line, since the
     *   box lies inside window 1: TMW masks BG2 on every line but the
     *   band's, which TM once did */
    REG(0x002123) = 0xE3;                /* BG1: window 1, inverted; BG2: window 1, window 2 inverted */
    REG(0x002124) = 0x03;                /* BG3: window 1, inverted */
    REG(0x002125) = 0x80;                /* the colour window: window 2 */
    REG(0x002126) = 8; REG(0x002127) = 247;
    REG(0x002128) = 0xFF; REG(0x002129) = 0;   /* window 2 empty */
    REG(0x00212A) = 0; REG(0x00212B) = 0;      /* OR */
    REG(0x00212E) = 0x03;                /* masks on: BG1 and BG2 on main */
    REG(0x00212F) = 0x04;                /* BG3 on sub */
    REG(0x002130) = 0x02;                /* math everywhere; add the sub screen */
    /* add, on BG1 and the backdrop: the encoder pairs its black (colour 0,
     * transparent, so the backdrop) with a gray as freely as any other
     * colour (hx422_fmv2l_encode.c, and the preview, model BG1 + backdrop).
     * BG1 alone left those pixels pure black: sparse dots in the dark areas */
    REG(0x002131) = 0x21;
    REG(0x002132) = 0xE0;                /* fixed colour black (the sub backdrop) */
    REG(0x002133) = 0;
    if (hx_fv2_fam) {
        /* the colour families (r3d_ref -fam): BG3 subtracted from BG1 and the backdrop (a gray now, the
         * families' first colour), so the side columns go black by the colour window: window 1, the
         * main screen black outside it. COLDATA and the brightness come with each record (fmv2.asm) */
        REG(0x002125) = 0x20;            /* the colour window: window 1 */
        REG(0x002130) = 0x42;            /* black outside it; the sub screen */
        REG(0x002131) = 0xA1;            /* subtract, on BG1 and the backdrop */
        if (hx_fv2_grad) REG(0x002131) = 0x81;   /* the gradient: the backdrop is the sky's colour, as is */
    }
    if (hx_fv2_moon) {
        /* the moon: BG2's own map at word $7800 (the 3D layout leaves $F000-
         * $F7FF free), masked outside window 1 OR outside window 2 (the
         * moon's columns, set with the flip), so it needs no band */
        REG(0x002108) = 0x78;
        REG(0x002123) = 0xF3;            /* BG1: window 1, inverted; BG2: windows 1 and 2, both inverted */
    }

    REG(0x002115) = 0x80;                /* all 64 KB of VRAM: zero */
    REGW(0x002116) = 0;
    dma7(0x09, 0x18, zsrc, 0);
    REG(0x002121) = 0;                   /* CGRAM: black */
    dma7(0x08, 0x22, zsrc, 512);
}

/* After a clip: the window masks off, so a game's next screen isn't cut at
 * the sides by layers it never masked (the colour math stays the clip's) */
void hx_fmv2_unmask(void) {
    REG(0x00212E) = 0; REG(0x00212F) = 0;
    REG(0x002123) = 0; REG(0x002124) = 0; REG(0x002125) = 0;
}

#define FS(o)     REG(0x003C40 + (o))

void hx_fmv2_port(u32 ring, u16 nring, u16 stride, u16 len) {
    u32 end;
    u16 i;
    end = (u32)nring * stride;
    end += ring;
    FS(0) = (u8)ring; FS(1) = (u8)(ring >> 8); FS(2) = (u8)(ring >> 16);
    FS(3) = (u8)end;  FS(4) = (u8)(end >> 8);  FS(5) = (u8)(end >> 16);
    FS(6) = (u8)stride; FS(7) = (u8)(stride >> 8);
    FS(8) = (u8)len;    FS(9) = (u8)(len >> 8);
    FS(13) = 0;                          /* GRANT 0: nothing starts until the loop says */
    FS(10) = (u8)ring; FS(11) = (u8)(ring >> 8);
    FS(12) = (u8)(ring >> 16);           /* the seek */
    for (i = 0; i < 1000; i++) if (!(FS(14) & 0x02)) break;
    FS(14) = 1;                          /* clear the underrun count and the low-water mark */
}

u16 hx_fmv2_nsub, hx_fmv2_naudio;
char hx_fmv2_subtag[8][5], hx_fmv2_audtag[8][5];
static u16 maps;                         /* the static block, from the file's start */

/* Read the header and static block into PSRAM and check them: the format
 * the loop plays, and the tracks (version 4) into hx_fmv2_nsub/naudio and
 * the tags. HX_OK or why not. */
static u16 header(const char *path) {
    u16 v, k, j, tbl;
    u8 *hd0, *hd;
    hd0 = (u8 *)0x400000UL;              /* = HX_FMV2_HDR; assigned here, not in a static */
    hd = hd0 + HD;
    hx_fmv2_nsub = 0; hx_fmv2_naudio = 0;
    if (!hx_sig_ok || hx_core_rev < 36) return HX_ST_CORE;
    hx_music_stop();                     /* waits for anything still running */
    hx_cmd_wait();
    if (hx_load(path, HX_FMV2_HDR, HD_LOAD)) return hx_cmd_status;

    v = rd16(hd + 4);
    if (hd0[36] != 'h' || hd0[37] != 'x' || hd0[38] != 'f' || hd0[39] != 'v'
        || hd[0] != 'H' || hd[1] != 'X' || hd[2] != 'F' || hd[3] != 'V'
        || (v != 3 && v != 4) || rd16(hd + 8) != 240 || rd16(hd + 10) != 192
        || rd16(hd + 12) != 20 || rd16(hd + 14) != 2
        || rd32(hd + 20) != HX_FMV2_REC
        || hd[246] != 16 || hd[247] != 24) return HX_ST_FORMAT;   /* the loop's lines */
    maps = (u16)rd32(hd + 28);
    tbl = (v == 4) ? 1824 : 1728;        /* version 4 adds the track table */
    if (maps + tbl > (u16)HD_LOAD) return HX_ST_FORMAT;
    if (hd[219] && maps + 2240u > (u16)HD_LOAD) return HX_ST_FORMAT;   /* the moon's block */
    for (k = 0; k < 8; k++)
        for (j = 0; j < 5; j++) { hx_fmv2_subtag[k][j] = 0; hx_fmv2_audtag[k][j] = 0; }
    if (v == 3) { hx_fmv2_nsub = 1; hx_fmv2_naudio = 1; return HX_OK; }
    hx_fmv2_nsub = hd[224];
    hx_fmv2_naudio = hd[225];
    if (hx_fmv2_nsub < 1 || hx_fmv2_nsub > 8 || hx_fmv2_naudio < 1 || hx_fmv2_naudio > 8) return HX_ST_FORMAT;
    for (k = 0; k < 8; k++)
        for (j = 0; j < 4; j++) {
            hx_fmv2_subtag[k][j] = (char)hd0[maps + 1728 + k * 4 + j];
            hx_fmv2_audtag[k][j] = (char)hd0[maps + 1760 + k * 4 + j];
        }
    return HX_OK;
}

u16 hx_fmv2_info(const char *path) { return header(path); }

/* Everything up to handing the clip to the ARM: the header, the loop's
 * tables, the PPU and the port, the soundtrack cued, and the command
 * block's clip fields. Either way: the loop (hx_fmv2_play) or under a game
 * (hx_fmv_start). */
u16 hx_fv2_recs_want;                    /* the ring's records, 0: HX_FMV2_RECS (hx_fmv_start_core sets it) */

u16 hx_fmv2_prep(const char *path, u16 sub, u16 audio) {
    u16 st, recs;
    u32 frames, recoff, msrc, track;
    u8 *hd0, *hd;

    hx_fv2_shown = 0; hx_fv2_skipped = 0; hx_fv2_stalls = 0;
    hx_fv2_waits = 0; hx_fv2_quit = 0; hx_fv2_late = 0; hx_fv2_sipmiss = 0;
    hd0 = (u8 *)0x400000UL;
    hd = hd0 + HD;
    st = header(path);
    if (st) return st;
    frames = rd32(hd + 16);
    if (!frames || frames > 65000UL) return HX_ST_FORMAT;
    recoff = rd32(hd + 24);
    if (recoff & 511) return HX_ST_FORMAT;
    st = hx_fmv2_runs(hd);
    if (st) return st;

    /* the tracks: past the last plays the last */
    if (sub != HX_FMV2_SUBS_OFF && sub >= hx_fmv2_nsub) sub = hx_fmv2_nsub - 1;
    if (audio >= hx_fmv2_naudio) audio = hx_fmv2_naudio - 1;
    track = 0;                           /* 0 = the WAV's own data chunk */
    if (audio) track = rd32(hd0 + maps + 1792 + audio * 4);
    hx_fv2_tmon = (sub == HX_FMV2_SUBS_OFF) ? 0x01 : 0x03;   /* off: BG2 never on */
    hx_fv2_box = hx_fmv2_nobox ? 0 : 1;
    /* the loop changes both on the fly (L/R, Up/Down): it needs the counts
     * and every soundtrack's file offset */
    hx_fv2_sub = sub; hx_fv2_nsub = hx_fmv2_nsub;
    hx_fv2_aud = audio; hx_fv2_naud = hx_fmv2_naudio;
    for (st = 0; st < 8; st++) hx_fv2_aoff[st] = 0;
    if (hx_fmv2_naudio > 1)
        for (st = 0; st < hx_fmv2_naudio; st++) hx_fv2_aoff[st] = rd32(hd0 + maps + 1792 + st * 4);

    hx_fv2_frames = (u16)frames;
    hx_fv2_spf = (u16)rd32(hd + 36);
    hx_fmv2_ppu(hd);                     /* uses the header: before the ring overwrites it */
    msrc = HX_FMV2_HDR;                  /* 816-tcc drops the bank of HDR + maps in one expression */
    msrc += maps;
    REGW(0x002116) = 0x7C00;             /* BG3's map: position p -> tile p */
    dma7(0x01, 0x18, msrc, 1536);
    REGW(0x002116) = 0x7B00;             /* BG2's subtitle rows */
    dma7(0x01, 0x18, msrc + 1536UL, 192);
    if (hx_fv2_moon) {
        /* BG2's map: every entry $7F7F (tile 895 from $8000: $EFE0, zero:
         * transparent), then the moon's 16 entries (rows 0-3, cols 0-3) and
         * its 12 tiles at $ED00, from the static block after its track table */
        u32 zsrc;
        u16 r;
        hx_fv2_zero = 0x7F7F;
        zsrc = (u32)&hx_fv2_zero;
        REGW(0x002116) = 0x7800;
        dma7(0x09, 0x18, zsrc, 2048);    /* fixed source: $7F to both bytes */
        hx_fv2_zero = 0;
        if (hd[223] == 1) {
            /* the sky's bands (r3d_ref -skytiles, +223): 15 solid tiles at $ED00 (872-886) in
             * colours 1-15, and map row R every column band clamp(R - 7, 1, 15), palette 1 (CGRAM
             * 17-31, with each frame's CGRAM). The moon's 6 bytes scroll it (VOFS) */
            u16 c, k, e;
            REG(0x002115) = 0x80;
            REGW(0x002116) = 0x7680;
            for (c = 1; c <= 15; c++) {
                e = (u16)((c & 1 ? 0x00FF : 0) | (c & 2 ? 0xFF00 : 0));
                for (k = 0; k < 8; k++) REGW(0x002118) = e;
                e = (u16)((c & 4 ? 0x00FF : 0) | (c & 8 ? 0xFF00 : 0));
                for (k = 0; k < 8; k++) REGW(0x002118) = e;
            }
            REGW(0x002116) = 0x7800;
            for (r = 0; r < 32; r++) {
                c = r < 8 ? 1 : r > 22 ? 15 : r - 7;
                e = (u16)((871 + c) | (1u << 10));
                for (k = 0; k < 32; k++) REGW(0x002118) = e;
            }
        } else {
            for (r = 0; r < 4; r++) {
                REGW(0x002116) = 0x7800 + r * 32;
                dma7(0x01, 0x18, msrc + 1824UL + r * 8, 8);
            }
            REGW(0x002116) = 0x7680;
            dma7(0x01, 0x18, msrc + 1856UL, 384);
        }
        hx_fv2_tmon = 0x03;              /* BG1 + BG2 on main: the masks do the rest */
    }

    /* the ring goes over the voice ring and the SFX bank: everything but the
     * music stops, and the bank's sounds are gone */
    hx_line_stop();
    hx_keyoff(0xFFFC);
    hx_data_reset();                     /* and the copies still queued into it */

    /* the soundtrack: the same file's data chunk (or a language's), through
     * the music lane */
    st = hx_music_load_at(path, HX_NO_LOOP, track);
    if (st) return st;
    if (hx_mus.rate != rd32(hd + 32) || hx_mus.channels != 2) return HX_ST_FORMAT;
    st = hx_music_cue();
    if (st) return st;
    st = hx_cmd_wait();                  /* the open, with its ring filled */
    if (st) { hx_music_stop(); return st; }

    /* the ring: 9 records for a file; fewer when the 3D core renders into it (hx_fmv_start_core:
       it leaves the second bus above the ring for the core's own data) */
    recs = hx_fv2_recs_want ? hx_fv2_recs_want : HX_FMV2_RECS;
    hx_fmv2_port(HX_FMV2_RING, recs, (u16)HX_FMV2_REC, payload);
    hx_fv2_ring = HX_FMV2_RING;
    hx_fv2_nring = recs;
    hx_fv2_stride = (u16)HX_FMV2_REC;
    hx_fv2_prefill = recs;               /* a full ring before frame 0 */
    if (hx_fv2_prefill > hx_fv2_frames) hx_fv2_prefill = hx_fv2_frames;
    hx_fv2_keys = hx_music_keys();
    hx_fv2_test = 0;

    hx_cmd_path(path);
    hx_cmd_put32(4, recoff);
    hx_cmd_put24(8, HX_FMV2_RING);
    hx_cmd_put24(11, HX_FMV2_REC);
    HX_BLK(19) = (u8)recs;
    HX_BLK(20) = (u8)sub;                /* the ARM swaps in this subtitle track */
    HX_BLK(21) = 0;                      /* the soundtrack switch count */
    hx_cmd_put32(24, frames);
    return HX_OK;
}

u16 hx_fmv2_play(const char *path, u16 sub, u16 audio) {
    u16 st, st2;
    hx_wait_vblank();                    /* blanked first: the header's release paints the backdrop (hx_fmv.c) */
    REG(0x002100) = 0x80;
    st = hx_fmv2_prep(path, sub, audio);
    if (st) return st;
    st = hx_fv2_run();
    hx_fmv2_unmask();
    hx_fmv2_nobox = hx_fv2_box ? 0 : 1;  /* where SELECT left it */

    for (st2 = 0; st2 < 3; st2++) hx_wait_vblank();      /* the last frame's sound */
    hx_music_stop();
    hx_cmd_wait();
    return st;
}
