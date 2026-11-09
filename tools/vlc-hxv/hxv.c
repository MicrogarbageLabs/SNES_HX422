/* ============================================================
 *  hxv.c -- a VLC 3.0 plugin that plays HX-422 .hxv clips on the PC:
 *  the 200 mode (hx422_fmvpack.c, header version 5), 192hq film
 *  (hx422_fmv2l_pack.c, version 3/4) and the 3D engine's clips
 *  (r3d_hxv.c, version 4), with every soundtrack and every subtitle
 *  track selectable from VLC's menus.
 *
 *  Nothing about a layout is assumed: the header's run table (192hq) or
 *  part table (200) is replayed into a model of VRAM and CGRAM exactly as
 *  the cart's DMA would, and each frame is drawn from that VRAM through a
 *  small Mode 1 PPU model:
 *
 *    BG1  4bpp, map entry tile | pal << 10 | prio | flips; 0 -> backdrop
 *    BG3  2bpp (192hq), added to BG1 + backdrop, clamped at 31 per channel
 *         (CGWSEL $02 / CGADSUB $21); 0 -> COLDATA black
 *    BG2  4bpp subtitles (192hq), outside colour math, on the band's lines;
 *         sent as a VLC subtitle track (RGBA), one ES per track
 *    box  header +218 = 4: x0, x1, t, b after each track's bitmap; on
 *         lines t+1..b no gray anywhere and BG1 + backdrop halved inside
 *         x0..x1 (drawn as 50% black in the subtitle), BG2 only on them
 *    moon header +219 = 1 (a 3D clip, r3d_hxv.c): BG2 with its own map at
 *         word $7800 (entries $7F7F but the moon's 16, its tiles at $7680, from
 *         the static block after the track table), masked outside window 1
 *         (x 8-247) or window 2; WH2, WH3, BG2HOFS, BG2VOFS are the 6 bytes
 *         before V0's runs in each record, as the cart writes them at the flip.
 *         Shown where BG1 is 0, outside colour math.
 *    families header +221 = 1 (a 3D clip from r3d_ref -fam): BG3 SUBTRACTED from
 *         BG1 + backdrop, clamped at 0 (CGADSUB $A1); BG3's 0 -> COLDATA, and
 *         COLDATA and the master brightness are the 4 bytes before V0's runs
 *         (after the moon's), as the cart writes them at the flip.
 *    sky header +223 = 1 (r3d_ref -skytiles, with +219): BG2 is the sky, 15 solid tiles at 
 *         and a map whose row R is band clamp(R - 7, 1, 15), palette 1, made here as the cart
 *         makes them; scrolled by the moon's 6 bytes (VOFS), the bands' colours in CGRAM 17-31.
 *    gradient header +222 = 1 (r3d_ref -skybg2): BG1's 0 shows the backdrop, CGRAM 0, which
 *         HDMA channel 5 rewrites every line from a WRAM table (runs with target 2: 192 rows of
 *         0, 0, the colour, into the buffer of the frame's parity), outside the colour math.
 *    5 -> 8 bit by replication (hx422_fmv2l_play.c)
 *
 *  A file is also a RIFF WAVE, so this module outbids VLC's wav demuxer
 *  (priority 142) when it finds an "hxfv" chunk.
 *
 *  Options: --hxv-sub N (subtitle track selected at start, -1 none),
 *  --hxv-box / --no-hxv-box, --hxv-square (square pixels, not 8:7).
 *
 *  Build: tools/vlc-hxv/build.ps1. Public domain (CC0). No warranty.
 * ============================================================ */

#ifdef _WIN32                             /* VLC's headers want poll(): config.h's job in-tree */
# ifndef _WIN32_WINNT
#  define _WIN32_WINNT 0x0601
# endif
# include <winsock2.h>
static inline int poll(struct pollfd *fds, unsigned n, int ms) { return WSAPoll(fds, n, ms); }
#endif
#include <stdlib.h>
#include <string.h>
#include <vlc_common.h>
#include <vlc_plugin.h>
#include <vlc_demux.h>
#include <vlc_codec.h>
#include <vlc_subpicture.h>
#include <vlc_fs.h>

#define HXSB VLC_FOURCC('h', 'x', 's', 'b')   /* our subtitle blocks: x, y, w, h, SAR num, den (u16) + RGBA */
#define HDRB 12

static int  Open(vlc_object_t *);
static void Close(vlc_object_t *);
static int  DecOpen(vlc_object_t *);
static void DecClose(vlc_object_t *);

vlc_module_begin()
    set_shortname("HX-422 FMV")
    set_description("HX-422 .hxv FMV (200 mode, 192hq, 3D clips)")
    set_category(CAT_INPUT)
    set_subcategory(SUBCAT_INPUT_DEMUX)
    set_capability("demux", 160)
    set_callbacks(Open, Close)
    add_shortcut("hxv")
    add_integer("hxv-sub", 0, "Subtitle track at start",
                "The subtitle track selected when a clip opens (0 = the first, -1 = none).", false)
    add_bool("hxv-box", true, "Subtitle box",
             "Draw the half-brightness box behind subtitles, as the cart does with the box on.", false)
    add_string("hxv-dump", NULL, "Dump frames (test)",
               "Write every frame as raw RGB24 240xH, with the selected subtitle composited, to this file.", true)
    add_bool("hxv-square", false, "Square pixels",
             "Show the picture with square pixels instead of the SNES's 8:7.", false)
    add_submodule()
        set_description("HX-422 subtitle bitmaps")
        set_capability("spu decoder", 50)
        set_callbacks(DecOpen, DecClose)
vlc_module_end()

/* ---------------------------------------------------------------- */

#define W        240
#define HMAX     224
#define MAXTRK   8
#define MAXRUNS  12

static unsigned rd16(const uint8_t *p) { return p[0] | (unsigned)p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return rd16(p) | (uint32_t)rd16(p + 2) << 16; }
static int e8(int v5) { return (v5 << 3) | (v5 >> 2); }

typedef struct { unsigned off, len, phase, target, vm[2]; } run_t;

struct demux_sys_t {
    int      ver;                         /* 5 = 200 mode, 3/4 = 192hq */
    unsigned h, fps;
    uint32_t nframes, rec_bytes, frec, rec_off, st_off;
    uint32_t rate, spf, alen;
    uint8_t  hd[256];

    /* 192hq */
    run_t    run[MAXRUNS];
    unsigned nrun;
    unsigned sub_off[2], sub_len[2], boxb, slot, nsub;
    bool     moon;                        /* a 3D clip's BG2 moon (header +219) */
    bool     fam;                         /* a 3D clip in colour families (header +221): BG3 subtracted, COLDATA, brightness */
    bool     grad;                        /* the sky's gradient (header +222): CGRAM 0 by line, from gbuf */
    uint8_t  gbuf[1536];                  /* the cart's two tables in WRAM (parity 0, 1) */
    uint32_t trk_off;                     /* track 1's bitmap in a file record */
    char     subtag[MAXTRK][5];

    /* audio */
    unsigned naud;
    uint32_t aoff[MAXTRK];
    char     audtag[MAXTRK][5];

    /* state */
    uint8_t  *rec;                        /* one file record */
    uint16_t vram[32768], cgram[256];
    uint16_t (*subvram)[32768];           /* per subtitle track: VRAM with its bitmap */
    uint32_t frame;                       /* next frame to send */
    bool     resend_sub;
    bool     box_on;
    unsigned sar[2];

    es_out_id_t *es_video, *es_aud[MAXTRK], *es_sub[MAXTRK];
    FILE     *dump;                       /* --hxv-dump: frames as RGB24, subtitle composited */
    uint8_t  *spu_last[MAXTRK];           /* the last subtitle block sent per track */
    size_t   spu_last_len[MAXTRK];
};

/* ---- VRAM / CGRAM replay ---- */

static void put_words(uint16_t *vram, unsigned vm, const uint8_t *s, unsigned len) {
    for (unsigned i = 0; i < len / 2; i++) vram[(vm + i) & 0x7FFF] = (uint16_t)rd16(s + 2 * i);
}

static void put_cgram(uint16_t *cg, unsigned at, const uint8_t *s, unsigned len) {
    for (unsigned i = 0; i < len / 2; i++) cg[(at + i) & 0xFF] = (uint16_t)rd16(s + 2 * i);
}

/* the bytes of subtitle track k that land at record offset [off, off+len), or NULL if that
 * range isn't part of the bitmap */
static const uint8_t *sub_bytes(demux_sys_t *p, unsigned k, unsigned off, unsigned len) {
    for (int h = 0; h < 2; h++) {
        if (!p->sub_len[h] || off < p->sub_off[h] || off + len > p->sub_off[h] + p->sub_len[h]) continue;
        unsigned rel = off - p->sub_off[h];
        if (k == 0) return p->rec + off;
        return p->rec + p->trk_off + (k - 1) * p->slot + (h ? p->sub_len[0] : 0) + rel;
    }
    return NULL;
}

static void apply_192(demux_sys_t *p, uint32_t n) {
    int par = (int)(n & 1);
    for (unsigned k = 0; k < p->nrun; k++) {
        const run_t *r = &p->run[k];
        const uint8_t *src = p->rec + r->off;
        if (r->target == 1) { put_cgram(p->cgram, r->vm[par], src, r->len); continue; }
        if (r->target == 2) {             /* the gradient's buffer in WRAM */
            if (r->vm[par] + r->len <= sizeof p->gbuf) memcpy(p->gbuf + r->vm[par], src, r->len);
            continue;
        }
        put_words(p->vram, r->vm[par], src, r->len);
        if (!p->subvram) continue;
        for (unsigned t = 0; t < p->nsub; t++) {
            const uint8_t *s = sub_bytes(p, t, r->off, r->len);
            put_words(p->subvram[t], r->vm[par], s ? s : src, r->len);
        }
    }
}

static void apply_200(demux_sys_t *p, uint32_t n) {
    const uint8_t *hd = p->hd, *pe = hd + 80 + (n & 1) * 16;
    unsigned map = rd16(pe + 6);
    for (int v = 0; v < 3; v++) {
        const uint8_t *e = hd + 48 + v * 8;
        unsigned off = rd16(e), tb = rd16(e + 2), m0 = rd16(e + 4), mb = rd16(e + 6);
        put_words(p->vram, rd16(pe + v * 2), p->rec + off, tb);
        for (unsigned i = 0; i < mb; i++) {      /* $2119 only, VMAIN $80: the high bytes */
            uint16_t *w = &p->vram[(map + m0 + i) & 0x7FFF];
            *w = (uint16_t)((*w & 0xFF) | p->rec[off + tb + i] << 8);
        }
    }
    put_cgram(p->cgram, 0, p->rec + rd16(hd + 72), 256);
}

static int read_record(demux_t *d, uint32_t n) {
    demux_sys_t *p = d->p_sys;
    if (vlc_stream_Seek(d->s, (uint64_t)p->rec_off + (uint64_t)n * p->frec)) return -1;
    return vlc_stream_Read(d->s, p->rec, p->frec) == (ssize_t)p->frec ? 0 : -1;
}

static int advance(demux_t *d, uint32_t n) {
    demux_sys_t *p = d->p_sys;
    if (read_record(d, n)) return -1;
    if (p->ver == 5) apply_200(p, n); else apply_192(p, n);
    return 0;
}

/* ---- the PPU ---- */

/* colour index (0 = transparent) of layer pixel (x, y); bpp 2 or 4 */
static int bg_pixel(const uint16_t *vram, unsigned base, unsigned map, int bpp, int x, int y, unsigned *pal) {
    x &= 255; y &= 255;
    uint16_t e = vram[(map + (y >> 3) * 32 + (x >> 3)) & 0x7FFF];
    int tx = x & 7, ty = y & 7;
    if (e & 0x4000) tx = 7 - tx;
    if (e & 0x8000) ty = 7 - ty;
    unsigned t = e & 0x3FF, words = bpp * 4, a = base + t * words + ty;
    uint16_t w0 = vram[a & 0x7FFF];
    int bit = 7 - tx;
    int c = (w0 >> bit & 1) | (w0 >> (8 + bit) & 1) << 1;
    if (bpp == 4) {
        uint16_t w1 = vram[(a + 8) & 0x7FFF];
        c |= (w1 >> bit & 1) << 2 | (w1 >> (8 + bit) & 1) << 3;
    }
    *pal = (e >> 10) & 7;
    return c;
}

static unsigned sx(unsigned v) { return (0x400 - (v & 0x3FF)) & 0x3FF; }   /* -scroll: the picture's screen origin */

/* the box of track k this frame, as picture rows/columns; false if none */
static bool box_of(demux_sys_t *p, int k, int *x0, int *x1, int *y0, int *y1) {
    if (k < 0 || p->boxb != 4 || p->fam || !p->box_on) return false;   /* (a families clip's 4 bytes aren't a box) */
    const uint8_t *b = k == 0 ? p->rec + p->sub_off[1] + p->sub_len[1] - 4
                              : p->rec + p->trk_off + (k - 1) * p->slot + p->slot - 4;
    if (!b[2] || b[3] <= b[2]) return false;
    int ox = (int)sx(rd16(p->hd + 248)), oy = (int)sx(rd16(p->hd + 250));
    *x0 = b[0] - ox; *x1 = b[1] - ox; *y0 = b[2] + 1 - oy; *y1 = b[3] - oy;
    return true;
}

static void cg8(const uint16_t *cg, int i, int *r, int *g, int *b) {
    unsigned c = cg[i & 0xFF];
    *r = c & 31; *g = (c >> 5) & 31; *b = (c >> 10) & 31;
}

static void render_video(demux_sys_t *p, uint8_t *out, int sel_sub) {
    const uint8_t *hd = p->hd;
    unsigned b1, m1, b3 = 0, m3 = 0;
    bool gray = false;
    if (p->ver == 5) {
        const uint8_t *pe = hd + 80 + (p->frame & 1) * 16;
        b1 = (unsigned)(pe[9] & 15) << 12; m1 = (unsigned)(pe[8] >> 2) << 10;
    } else {
        int par = (int)(p->frame & 1);
        b1 = (unsigned)(hd[240 + par] & 15) << 12; m1 = (unsigned)(hd[244] >> 2) << 10;
        b3 = (unsigned)(hd[242 + par] & 15) << 12; m3 = (unsigned)(hd[245] >> 2) << 10;
        gray = rd16(hd + 14) == 2;
    }
    int bx0 = 0, bx1 = -1, by0 = 0, by1 = -1;
    box_of(p, sel_sub, &bx0, &bx1, &by0, &by1);
    /* the moon: this record's 6 bytes, just before V0's runs */
    int wh2 = 255, wh3 = 0, mh = 0, mv = 0, ox = 0, oy = 0;
    unsigned b2 = 0;
    /* the colour families: this record's 4 bytes, just before V0's (after the moon's): COLDATA, brightness */
    int fr = 0, fgc = 0, fbc = 0, bright = 15;
    if (p->fam) {
        const uint8_t *f4 = p->rec + rd16(hd + 48 + 5 * 4) - 4;
        fr = f4[0] & 31; fgc = f4[1] & 31; fbc = f4[2] & 31; bright = f4[3] & 15;
    }
    if (p->moon) {
        const uint8_t *m6 = p->rec + rd16(hd + 48 + 5 * 4) - p->boxb;   /* the moon's first */
        wh2 = m6[0]; wh3 = m6[1]; mh = (int)rd16(m6 + 2); mv = (int)rd16(m6 + 4);
        ox = (int)sx(rd16(hd + 248)); oy = (int)sx(rd16(hd + 250));
        b2 = (unsigned)(hd[240 + (p->frame & 1)] >> 4) << 12;
    }
    for (unsigned y = 0; y < p->h; y++) {
        bool boxline = (int)y >= by0 && (int)y <= by1;
        for (unsigned x = 0; x < W; x++) {
            unsigned pal;
            int r, g, b, c = bg_pixel(p->vram, b1, m1, 4, (int)x, (int)y, &pal), m = 0;
            if (!c && p->moon) {             /* BG2 under BG1's 0: inside windows 1 and 2 */
                int scx = (int)x + ox, L = (int)y + oy;
                if (scx >= 8 && scx <= 247 && scx >= wh2 && scx <= wh3)
                    m = bg_pixel(p->vram, b2, 0x7800, 4, scx + mh, L + mv, &pal);
            }
            if (m) { cg8(p->cgram, (int)(pal * 16 + m), &r, &g, &b); goto px; }
            if (!c && p->grad) {             /* the backdrop: this line's colour, out of the colour math */
                const uint8_t *gr = p->gbuf + (p->frame & 1) * 768 + y * 4;
                unsigned v = gr[2] | (unsigned)gr[3] << 8;
                r = v & 31; g = (v >> 5) & 31; b = (v >> 10) & 31;
                goto px;
            }
            cg8(p->cgram, c ? (int)(pal * 16 + c) : 0, &r, &g, &b);
            if (p->fam) {                    /* BG1 (or the backdrop) less BG3, or less COLDATA where BG3 is 0 */
                int l = bg_pixel(p->vram, b3, m3, 2, (int)x, (int)y, &pal), r2 = fr, g2 = fgc, bb2 = fbc;
                if (l) cg8(p->cgram, (int)(pal * 4 + l), &r2, &g2, &bb2);
                r -= r2; g -= g2; b -= bb2;
                if (r < 0) r = 0;
                if (g < 0) g = 0;
                if (b < 0) b = 0;
                goto px;
            }
            if (gray && !boxline) {
                int l = bg_pixel(p->vram, b3, m3, 2, (int)x, (int)y, &pal);
                if (l) {
                    int r2, g2, b2;
                    cg8(p->cgram, (int)(pal * 4 + l), &r2, &g2, &b2);
                    r += r2; g += g2; b += b2;
                    if (r > 31) r = 31;
                    if (g > 31) g = 31;
                    if (b > 31) b = 31;
                }
            }
        px:;
            if (bright != 15) { r = r * (bright + 1) / 16; g = g * (bright + 1) / 16; b = b * (bright + 1) / 16; }   /* INIDISP */
            uint8_t *o = out + (y * W + x) * 4;
            o[0] = (uint8_t)e8(r); o[1] = (uint8_t)e8(g); o[2] = (uint8_t)e8(b); o[3] = 255;
        }
    }
}

/* subtitle track k as one RGBA block: the box (50% black) and BG2's text, over the band */
static block_t *render_sub(demux_sys_t *p, unsigned k) {
    const uint8_t *hd = p->hd;
    unsigned b2 = (unsigned)(hd[240 + (p->frame & 1)] >> 4) << 12, m2 = (unsigned)(hd[244] >> 2) << 10;
    int dx = (int)((rd16(hd + 252) - rd16(hd + 248)) & 0x3FF), dy = (int)((rd16(hd + 254) - rd16(hd + 250)) & 0x3FF);
    int band = hd[247] ? hd[247] : 24;
    /* layer y = picture y + dy, and the band is BG2's map rows h/8 on: it starts at picture row h - dy */
    int band0 = (int)p->h - dy;
    int bx0 = 0, bx1 = -1, by0 = 0, by1 = -1;
    bool box = box_of(p, (int)k, &bx0, &bx1, &by0, &by1);

    int y0 = band0, y1 = band0 + band - 1;
    if (box) { if (by0 < y0) y0 = by0; if (by1 > y1) y1 = by1; }
    if (y0 < 0) y0 = 0;
    if (y1 >= (int)p->h) y1 = (int)p->h - 1;
    unsigned hgt = y1 >= y0 ? (unsigned)(y1 - y0 + 1) : 0;
    block_t *blk = block_Alloc(HDRB + (size_t)W * hgt * 4);
    if (!blk) return NULL;
    uint8_t *q = blk->p_buffer;
    memset(q, 0, blk->i_buffer);
    bool any = false;
    for (unsigned y = 0; y < hgt; y++) {
        int py = y0 + (int)y;
        bool inband = py >= band0 && py < band0 + band && (!box || (py >= by0 && py <= by1));
        for (int x = 0; x < W; x++) {
            uint8_t *o = q + HDRB + ((size_t)y * W + (unsigned)x) * 4;
            if (box && py >= by0 && py <= by1 && x >= bx0 && x <= bx1) { o[3] = 128; any = true; }
            if (!inband) continue;
            unsigned pal;
            int c = bg_pixel(p->subvram[k], b2, m2, 4, x + dx, py + dy, &pal);
            if (!c) continue;
            int r, g, b;
            cg8(p->cgram, (int)(pal * 16 + c), &r, &g, &b);
            o[0] = (uint8_t)e8(r); o[1] = (uint8_t)e8(g); o[2] = (uint8_t)e8(b); o[3] = 255;
            any = true;
        }
    }
    if (!any) hgt = 0;
    q[0] = 0; q[1] = 0;
    q[2] = (uint8_t)y0; q[3] = (uint8_t)(y0 >> 8);
    q[4] = W & 0xFF; q[5] = W >> 8;
    q[6] = (uint8_t)hgt; q[7] = (uint8_t)(hgt >> 8);
    q[8] = 1; q[10] = 1;                  /* VLC scales a region by its SAR over the video's: 1:1 lines up */
    if (!hgt) blk->i_buffer = HDRB;
    return blk;
}

/* ---- demux ---- */

static mtime_t frame_pts(demux_sys_t *p, uint32_t n) {
    return VLC_TS_0 + (mtime_t)n * CLOCK_FREQ / p->fps;
}

static int Demux(demux_t *d) {
    demux_sys_t *p = d->p_sys;
    uint32_t n = p->frame;
    if (n >= p->nframes) return VLC_DEMUXER_EOF;
    if (advance(d, n)) return VLC_DEMUXER_EOF;

    mtime_t pts = frame_pts(p, n), len = frame_pts(p, n + 1) - pts;
    es_out_SetPCR(d->out, pts);

    /* which subtitle track is on (it decides the box's lines in the picture) */
    int sel = -1;
    for (unsigned k = 0; k < p->nsub && sel < 0; k++) {
        bool on = false;
        if (p->es_sub[k] && es_out_Control(d->out, ES_OUT_GET_ES_STATE, p->es_sub[k], &on) == VLC_SUCCESS && on)
            sel = (int)k;
    }

    for (unsigned k = 0; k < p->naud; k++) {
        uint32_t ab = p->spf * 4, at = n * ab;
        if (!p->es_aud[k] || at >= p->alen) continue;
        if (at + ab > p->alen) ab = p->alen - at;
        block_t *b = block_Alloc(ab);
        if (!b) continue;
        if (vlc_stream_Seek(d->s, (uint64_t)p->aoff[k] + at) || vlc_stream_Read(d->s, b->p_buffer, ab) != (ssize_t)ab) {
            block_Release(b);
            continue;
        }
        b->i_pts = b->i_dts = VLC_TS_0 + (mtime_t)n * p->spf * CLOCK_FREQ / p->rate;
        b->i_length = (mtime_t)(ab / 4) * CLOCK_FREQ / p->rate;
        b->i_nb_samples = ab / 4;
        es_out_Send(d->out, p->es_aud[k], b);
    }

    block_t *v = block_Alloc((size_t)W * p->h * 4);
    if (v) {
        render_video(p, v->p_buffer, sel);
        v->i_pts = v->i_dts = pts;
        v->i_length = len;
        es_out_Send(d->out, p->es_video, v);
    }

    for (unsigned k = 0; k < p->nsub; k++) {
        if (!p->es_sub[k]) continue;
        block_t *s = render_sub(p, k);
        if (!s) continue;
        if (!p->resend_sub && p->spu_last[k] && p->spu_last_len[k] == s->i_buffer
            && !memcmp(p->spu_last[k], s->p_buffer, s->i_buffer)) {
            block_Release(s);
            continue;
        }
        free(p->spu_last[k]);
        p->spu_last[k] = malloc(s->i_buffer);
        if (p->spu_last[k]) memcpy(p->spu_last[k], s->p_buffer, s->i_buffer);
        p->spu_last_len[k] = s->i_buffer;
        s->i_pts = s->i_dts = pts;
        s->i_length = 0;
        es_out_Send(d->out, p->es_sub[k], s);
    }
    if (p->dump) {
        uint8_t *rgba = malloc((size_t)W * p->h * 4), *rgb = malloc((size_t)W * p->h * 3);
        if (rgba && rgb) {
            render_video(p, rgba, sel);
            block_t *s = sel >= 0 ? render_sub(p, (unsigned)sel) : NULL;
            if (s && s->i_buffer > HDRB) {
                const uint8_t *q = s->p_buffer;
                unsigned y0 = rd16(q + 2), hh = rd16(q + 6);
                for (unsigned y = 0; y < hh; y++)
                    for (unsigned x = 0; x < W; x++) {
                        const uint8_t *sp = q + HDRB + ((size_t)y * W + x) * 4;
                        uint8_t *o = rgba + ((size_t)(y0 + y) * W + x) * 4;
                        if (sp[3] == 255) memcpy(o, sp, 3);
                        else if (sp[3]) for (int c = 0; c < 3; c++) o[c] = (uint8_t)e8((o[c] >> 3) >> 1);   /* the box: half */
                    }
            }
            if (s) block_Release(s);
            for (size_t i = 0; i < (size_t)W * p->h; i++) memcpy(rgb + i * 3, rgba + i * 4, 3);
            fwrite(rgb, 1, (size_t)W * p->h * 3, p->dump);
        }
        free(rgba); free(rgb);
    }
    p->resend_sub = false;
    p->frame = n + 1;
    return VLC_DEMUXER_SUCCESS;
}

/* jump to frame n: replay the two before it, so both parities' VRAM is whole */
static int seek_frame(demux_t *d, uint32_t n) {
    demux_sys_t *p = d->p_sys;
    if (n >= p->nframes) n = p->nframes ? p->nframes - 1 : 0;
    for (uint32_t f = n >= 2 ? n - 2 : 0; f < n; f++)
        if (advance(d, f)) return VLC_EGENERIC;
    p->frame = n;
    p->resend_sub = true;
    return VLC_SUCCESS;
}

static int Control(demux_t *d, int q, va_list args) {
    demux_sys_t *p = d->p_sys;
    switch (q) {
    case DEMUX_CAN_SEEK:
        *va_arg(args, bool *) = true;
        return VLC_SUCCESS;
    case DEMUX_GET_POSITION:
        *va_arg(args, double *) = p->nframes ? (double)p->frame / p->nframes : 0.0;
        return VLC_SUCCESS;
    case DEMUX_SET_POSITION:
        return seek_frame(d, (uint32_t)(va_arg(args, double) * p->nframes));
    case DEMUX_GET_TIME:
        *va_arg(args, int64_t *) = (int64_t)p->frame * CLOCK_FREQ / p->fps;
        return VLC_SUCCESS;
    case DEMUX_SET_TIME:
        return seek_frame(d, (uint32_t)(va_arg(args, int64_t) * p->fps / CLOCK_FREQ));
    case DEMUX_GET_LENGTH:
        *va_arg(args, int64_t *) = (int64_t)p->nframes * CLOCK_FREQ / p->fps;
        return VLC_SUCCESS;
    case DEMUX_GET_FPS:
        *va_arg(args, double *) = p->fps;
        return VLC_SUCCESS;
    case DEMUX_CAN_PAUSE:
    case DEMUX_SET_PAUSE_STATE:
    case DEMUX_CAN_CONTROL_PACE:
    case DEMUX_GET_PTS_DELAY:
        return vlc_stream_vaControl(d->s, q, args);
    default:
        return VLC_EGENERIC;
    }
}

static void tag(char out[5], const uint8_t *s) {
    memcpy(out, s, 4);
    out[4] = 0;
}

static int Open(vlc_object_t *obj) {
    demux_t *d = (demux_t *)obj;
    const uint8_t *pk;
    ssize_t np = vlc_stream_Peek(d->s, &pk, 8192);
    if (np < 44 + 128 || memcmp(pk, "RIFF", 4) || memcmp(pk + 8, "WAVE", 4)) return VLC_EGENERIC;

    /* find "hxfv" among the chunks */
    size_t o = 12, hx = 0;
    while (o + 8 <= (size_t)np) {
        uint32_t cl = rd32(pk + o + 4);
        if (!memcmp(pk + o, "hxfv", 4)) { hx = o + 8; break; }
        o += 8 + cl + (cl & 1);
    }
    if (!hx || hx + 128 > (size_t)np || memcmp(pk + hx, "HXFV", 4)) return VLC_EGENERIC;
    int ver = (int)rd16(pk + hx + 4);
    unsigned hlen = rd16(pk + hx + 6);
    if (!((ver == 5 && hlen == 128) || ((ver == 3 || ver == 4) && hlen == 256)) || hx + hlen > (size_t)np) {
        msg_Warn(d, "hxv: header version %d (%u B) isn't one this plugin plays (3, 4, 5)", ver, hlen);
        return VLC_EGENERIC;
    }

    demux_sys_t *p = calloc(1, sizeof *p);
    if (!p) return VLC_ENOMEM;
    d->p_sys = p;
    memcpy(p->hd, pk + hx, hlen);
    const uint8_t *hd = p->hd;
    p->ver = ver;
    p->h = rd16(hd + 10);
    p->fps = rd16(hd + 12);
    p->nframes = rd32(hd + 16);
    p->rec_bytes = rd32(hd + 20);
    p->rec_off = rd32(hd + 24);
    p->st_off = rd32(hd + 28);
    p->rate = rd32(hd + 32);
    p->spf = rd32(hd + 36);
    p->alen = rd32(hd + 44);
    p->box_on = var_InheritBool(d, "hxv-box");
    if (rd16(hd + 8) != W || !p->h || p->h > HMAX || (p->h & 7) || !p->fps || !p->rate || !p->spf || !p->rec_bytes) {
        msg_Err(d, "hxv: %ux%u @ %u fps, audio %u Hz: not a picture this plugin knows", rd16(hd + 8), p->h, p->fps, p->rate);
        goto fail;
    }
    p->frec = p->rec_bytes;

    /* the static block, the tracks */
    uint8_t *st = NULL;
    size_t stlen = ver == 5 ? 4096 + 64 : (ver == 4 ? (hd[219] ? 1824 + 32 + 384 : 1824) : 1728);
    uint32_t st_at = p->st_off;
    st = malloc(stlen);
    if (!st || vlc_stream_Seek(d->s, st_at) || vlc_stream_Read(d->s, st, stlen) != (ssize_t)stlen) {
        free(st);
        msg_Err(d, "hxv: truncated static block");
        goto fail;
    }
    p->aoff[0] = rd32(hd + 40);
    p->naud = 1;
    if (ver == 5) {
        for (int pp = 0; pp < 2; pp++) {
            unsigned map = rd16(hd + 80 + pp * 16 + 6);
            put_words(p->vram, map, st + pp * 2048, 2048);
        }
        if (hd[116]) {
            uint32_t tb = rd32(hd + 118);
            p->naud = hd[116] > MAXTRK ? MAXTRK : hd[116];
            if (tb >= p->st_off && tb + 64 <= p->st_off + stlen) {
                const uint8_t *t = st + (tb - p->st_off);
                for (unsigned k = 0; k < p->naud; k++) { tag(p->audtag[k], t + k * 4); p->aoff[k] = rd32(t + 32 + k * 4); }
            }
        }
    } else {
        /* the static block: BG3 map rows 0-23 to BG3SC, BG2's rows 24-26 after BG1/BG2's map rows 0-23
         * (the player's fixed places, hx_fmv2.c) */
        unsigned m3 = (unsigned)(hd[245] >> 2) << 10, m1 = (unsigned)(hd[244] >> 2) << 10;
        unsigned th = p->h / 8;
        put_words(p->vram, m3, st, th * 32 * 2);
        if (m1 != m3) put_words(p->vram, m1 + th * 32, st + th * 64, 3 * 32 * 2);
        p->nrun = rd16(hd + 72);
        if (p->nrun > MAXRUNS) { free(st); msg_Err(d, "hxv: %u runs", p->nrun); goto fail; }
        for (unsigned k = 0; k < p->nrun; k++) {
            const uint8_t *e = hd + 74 + k * 12;
            p->run[k] = (run_t){ rd16(e), rd16(e + 2), e[4], e[5], { rd16(e + 6), rd16(e + 8) } };
            if (p->run[k].off + p->run[k].len > p->rec_bytes) { free(st); msg_Err(d, "hxv: a run past its record"); goto fail; }
        }
        p->nsub = 0;
        if (ver == 4) {
            p->boxb = hd[218];
            p->sub_off[0] = rd16(hd + 232); p->sub_len[0] = rd16(hd + 234);
            p->sub_off[1] = rd16(hd + 236); p->sub_len[1] = rd16(hd + 238);
            p->slot = p->sub_len[0] + p->sub_len[1];
            p->trk_off = rd32(hd + 228);
            if (rd16(hd + 226)) p->frec = rd16(hd + 226) * 512u;
            if (p->slot > p->boxb && hd[224]) p->nsub = hd[224] > MAXTRK ? MAXTRK : hd[224];
            if (p->nsub > 1 && p->trk_off + (p->nsub - 1) * p->slot > p->frec) { free(st); msg_Err(d, "hxv: tracks past the record"); goto fail; }
            p->naud = hd[225] ? (hd[225] > MAXTRK ? MAXTRK : hd[225]) : 1;
            p->fam = hd[221] == 1;        /* the colour families: 4 bytes after the moon's (r3d_hxv.c) */
            p->grad = hd[222] == 1 && p->fam && p->h == 192;   /* the sky's gradient */
            if (p->fam && !hd[219] && p->boxb != 4) { free(st); msg_Err(d, "hxv: a families clip without its 4 bytes"); goto fail; }
            if (hd[219]) {                /* the moon: BG2's map filled blank, its entries and tiles (hx_fmv2.c) */
                if (p->boxb != (p->fam ? 10u : 6u)) { free(st); msg_Err(d, "hxv: a moon clip without its 6 bytes"); goto fail; }
                p->moon = true;
                for (unsigned k = 0; k < 1024; k++) p->vram[0x7800 + k] = 0x7F7F;
                if (hd[223] == 1) {       /* the sky's 15 bands (r3d_ref -skytiles): made as the cart makes them */
                    for (unsigned c = 1; c <= 15; c++)
                        for (unsigned r = 0; r < 8; r++) {
                            p->vram[0x7680 + (c - 1) * 16 + r] = (uint16_t)((c & 1 ? 0x00FF : 0) | (c & 2 ? 0xFF00 : 0));
                            p->vram[0x7680 + (c - 1) * 16 + 8 + r] = (uint16_t)((c & 4 ? 0x00FF : 0) | (c & 8 ? 0xFF00 : 0));
                        }
                    for (unsigned r = 0; r < 32; r++)
                        for (unsigned c = 0; c < 32; c++)
                            p->vram[0x7800 + r * 32 + c] = (uint16_t)((871 + (r < 8 ? 1 : r > 22 ? 15 : r - 7)) | 1u << 10);
                } else {
                    for (unsigned r = 0; r < 4; r++) put_words(p->vram, 0x7800 + r * 32, st + 1824 + r * 8, 8);
                    put_words(p->vram, 0x7680, st + 1856, 384);
                }
            }
            for (unsigned k = 0; k < MAXTRK; k++) {
                tag(p->subtag[k], st + 1728 + k * 4);
                tag(p->audtag[k], st + 1760 + k * 4);
                if (k < p->naud) p->aoff[k] = rd32(st + 1792 + k * 4);
            }
        }
    }
    free(st);
    if (p->frec < p->rec_bytes) { msg_Err(d, "hxv: file record smaller than the ring record"); goto fail; }
    p->rec = malloc(p->frec);
    if (!p->rec) goto fail;
    if (p->nsub) {
        p->subvram = malloc(sizeof(*p->subvram) * p->nsub);
        if (!p->subvram) goto fail;
        for (unsigned k = 0; k < p->nsub; k++) memcpy(p->subvram[k], p->vram, sizeof p->vram);
    }

    /* the streams */
    es_format_t f;
    es_format_Init(&f, VIDEO_ES, VLC_CODEC_RGBA);
    p->sar[0] = var_InheritBool(d, "hxv-square") ? 1 : 8;
    p->sar[1] = var_InheritBool(d, "hxv-square") ? 1 : 7;
    video_format_Setup(&f.video, VLC_CODEC_RGBA, W, p->h, W, p->h, p->sar[0], p->sar[1]);
    f.video.i_frame_rate = p->fps;
    f.video.i_frame_rate_base = 1;
    f.psz_description = strdup(ver == 5 ? "HX-422 200 mode" : (rd16(hd + 14) == 2 ? "HX-422 192hq" : "HX-422"));
    p->es_video = es_out_Add(d->out, &f);
    es_format_Clean(&f);

    for (unsigned k = 0; k < p->naud; k++) {
        es_format_Init(&f, AUDIO_ES, VLC_CODEC_S16L);
        f.audio.i_rate = p->rate;
        f.audio.i_channels = 2;
        f.audio.i_physical_channels = AOUT_CHANS_STEREO;
        f.audio.i_bitspersample = 16;
        f.audio.i_blockalign = 4;
        f.i_bitrate = p->rate * 32;
        f.i_id = (int)(100 + k);
        if (p->audtag[k][0]) f.psz_language = strdup(p->audtag[k]);
        char desc[32];
        snprintf(desc, sizeof desc, "Soundtrack %u", k);
        f.psz_description = strdup(desc);
        p->es_aud[k] = es_out_Add(d->out, &f);
        es_format_Clean(&f);
    }

    int64_t want = var_InheritInteger(d, "hxv-sub");
    for (unsigned k = 0; k < p->nsub; k++) {
        es_format_Init(&f, SPU_ES, HXSB);
        f.i_id = (int)(200 + k);
        f.subs.spu.i_original_frame_width = W;
        f.subs.spu.i_original_frame_height = (int)p->h;
        if (p->subtag[k][0]) f.psz_language = strdup(p->subtag[k]);
        char desc[32];
        snprintf(desc, sizeof desc, "Subtitles %u", k);
        f.psz_description = strdup(desc);
        p->es_sub[k] = es_out_Add(d->out, &f);
        es_format_Clean(&f);
        if ((int64_t)k == want && p->es_sub[k]) es_out_Control(d->out, ES_OUT_SET_ES_DEFAULT, p->es_sub[k]);
    }

    msg_Dbg(d, "hxv: version %d, 240x%u @ %u fps, %u frames, %u soundtrack(s), %u subtitle track(s)%s",
            ver, p->h, p->fps, p->nframes, p->naud, p->nsub, p->boxb ? ", box" : "");
    char *dp = var_InheritString(d, "hxv-dump");
    if (dp && *dp) p->dump = vlc_fopen(dp, "wb");
    free(dp);
    p->resend_sub = true;
    d->pf_demux = Demux;
    d->pf_control = Control;
    return VLC_SUCCESS;

fail:
    Close(obj);
    return VLC_EGENERIC;
}

static void Close(vlc_object_t *obj) {
    demux_t *d = (demux_t *)obj;
    demux_sys_t *p = d->p_sys;
    if (!p) return;
    if (p->dump) fclose(p->dump);
    for (unsigned k = 0; k < MAXTRK; k++) free(p->spu_last[k]);
    free(p->subvram);
    free(p->rec);
    free(p);
    d->p_sys = NULL;
}

/* ---- the subtitle decoder: an HXSB block is one RGBA region, shown until the next ---- */

struct decoder_sys_t { int w, h; };
typedef struct decoder_sys_t dec_sys_t;

static int Decode(decoder_t *dec, block_t *b) {
    dec_sys_t *ds = dec->p_sys;
    if (!b) return VLCDEC_SUCCESS;
    if (b->i_flags & BLOCK_FLAG_CORRUPTED || b->i_buffer < HDRB) { block_Release(b); return VLCDEC_SUCCESS; }
    const uint8_t *q = b->p_buffer;
    int x = (int)rd16(q), y = (int)rd16(q + 2), w = (int)rd16(q + 4), h = (int)rd16(q + 6);
    unsigned sn = rd16(q + 8), sd = rd16(q + 10);
    if (b->i_buffer < HDRB + (size_t)w * h * 4) h = 0;

    subpicture_t *spu = decoder_NewSubpicture(dec, NULL);
    if (!spu) { block_Release(b); return VLCDEC_SUCCESS; }
    spu->i_start = b->i_pts;
    spu->i_stop = 0;
    spu->b_ephemer = true;
    spu->b_absolute = true;
    spu->b_subtitle = true;
    spu->i_original_picture_width = ds->w;
    spu->i_original_picture_height = ds->h;
    if (w > 0 && h > 0) {
        video_format_t fmt;
        video_format_Init(&fmt, VLC_CODEC_RGBA);
        fmt.i_width = fmt.i_visible_width = (unsigned)w;
        fmt.i_height = fmt.i_visible_height = (unsigned)h;
        fmt.i_sar_num = sn ? sn : 1;           /* 1:1 from the demuxer: VLC already scales a region by its SAR over the video's */
        fmt.i_sar_den = sd ? sd : 1;
        subpicture_region_t *r = subpicture_region_New(&fmt);
        if (r) {
            picture_t *pic = r->p_picture;
            for (int yy = 0; yy < h; yy++)
                memcpy(pic->p[0].p_pixels + (size_t)yy * pic->p[0].i_pitch, q + HDRB + (size_t)yy * w * 4, (size_t)w * 4);
            r->i_x = x;
            r->i_y = y;
            r->i_align = SUBPICTURE_ALIGN_LEFT | SUBPICTURE_ALIGN_TOP;
            spu->p_region = r;
        }
    }
    block_Release(b);
    decoder_QueueSub(dec, spu);
    return VLCDEC_SUCCESS;
}

static int DecOpen(vlc_object_t *obj) {
    decoder_t *dec = (decoder_t *)obj;
    if (dec->fmt_in.i_codec != HXSB) return VLC_EGENERIC;
    dec_sys_t *ds = malloc(sizeof *ds);
    if (!ds) return VLC_ENOMEM;
    ds->w = dec->fmt_in.subs.spu.i_original_frame_width ? dec->fmt_in.subs.spu.i_original_frame_width : W;
    ds->h = dec->fmt_in.subs.spu.i_original_frame_height ? dec->fmt_in.subs.spu.i_original_frame_height : 192;
    dec->p_sys = (void *)ds;
    dec->fmt_out.i_codec = VLC_CODEC_RGBA;
    dec->pf_decode = Decode;
    return VLC_SUCCESS;
}

static void DecClose(vlc_object_t *obj) {
    decoder_t *dec = (decoder_t *)obj;
    free(dec->p_sys);
}
