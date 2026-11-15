/* ============================================================
 *  r3d.c -- the 3D core (docs/3d-core.md, "The 65816 interface") in the
 *  PC emulator: the reference model itself (fpga/hx422_3d/ref/r3d_ref.c
 *  and its world engine w3d.c, included below) behind the spec's windows.
 *
 *  The world is r3d-world.bat's: 2,048 cells round (-DGN=2048), clouds, the
 *  volcano, true curvature, the flat wrapping map, the sun and the stars
 *  at that file's rates. It's baked the first time a 3D core is loaded
 *  (op 20 with a core file named *_3d*), a few seconds; the cart's world
 *  data in SRAM has no file format yet, so the emulator makes its own.
 *
 *  The 65816's side, as the spec lays it out:
 *    $3400-$3BFF  the live mesh sprite table, 64 x 32 B
 *    $3C20-$3C2F  the register page: $3C20 W FRAME DONE / CLEAR, R TAKEN
 *                 / LATE / RESULTS READY; $3C21 features; $3C22-23 time
 *                 of day; $3C24 camera mode; $3C25 followed slot;
 *                 $3C26-2E free camera x, z, y, or follow back, up;
 *                 $3C2F bit 0 an experiment: the ground's light flat (r3d_ref -flatground)
 *    $3CF0-$3CF9  the spec's $3C30-$3C39 (yaw, pitch, the pad word, the
 *                 pad's slot, the star rate, the moon), MOVED: $3C30-$3C3B
 *                 is the multiplier, which the 3D core keeps (the spec's
 *                 "The core"). A provisional choice, for John to settle.
 *    $32:6000-65FF  presets, lights, fog zones, shapes, animations, the
 *                 slots' animation state; $32:6800-69FF the results, as at
 *                 the last snapshot
 *
 *  Time. The core steps the world at 60 Hz (every 780 mixer passes),
 *  reading the tables and writing back what it moves (x, z, y, yaw, the
 *  forward speed, an animation's RESTART bit cleared). A snapshot is taken
 *  when the picture needs its next frame (the live clip's records, below):
 *  the follow camera, the curvature by the followed sprite's height (the
 *  live viewer's rule: k/4 on the ground to k flying) and the camera's
 *  least height (16 cells, the sprite budget's) are the core's; then the
 *  frame renders on a worker thread while the steps go on.
 *
 *  The picture. Until the SNES side has its own 3D delivery loop, the
 *  frames go through the 192hq FMV player running under the game
 *  (hx_fmv_start): a clip made with `r3d_hxv -live` is a header and
 *  silence; the ARM opens it as any background clip, and while a 3D core
 *  is loaded its records come from here (arm.c, hx_fmv_step), rendered as
 *  they're needed, at most a few ahead of the picture. That player has no
 *  sprite layer, so mesh sprites draw in BG1 (anim state byte 3 = 0; 4-7
 *  would be the OBJ palettes, not shown).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#define R3D_EMU 1
#ifndef GN
#define GN 2048
#endif
#define main r3d_ref_main
#include "../fpga/hx422_3d/ref/r3d_ref.c"
#undef main

#include <windows.h>
#include <stdatomic.h>
#include "hx_emu.h"
#include "r3d_pattern.h"
#include "r3d_back.h"

/* the delivery (step 2, hx_3d_if.v / hx_3d_gen.v): $3CFA bit 0 on, bit 1 the test pattern;
   $3CFB-$3CFD the ring's base, $3CFE its slots. While on, the core fills the ring and is the
   other end of the player's mailbox: the count the player writes at $2BC0-$2BC1 (taken at the
   high byte), and $2BCC-$2BCF answered here (core.c). The picture: the pattern, or the
   renderer's frames, rendered as they're needed (at most LIVE_AHEAD past what's used once the
   first ring is full) */
#define LIVE_AHEAD 3
static int d_on, d_pat, d_scene, d_nomask;   /* d_scene: the renderer draws the scene at d_scene_hi x 2 KB (R3T1, step 3a; R3V1, 3b); d_nomask its band bytes ignored */
static uint32_t d_base, d_nring, d_scene_hi;
static uint16_t d_used, d_written;
static uint8_t d_used_lo;

#define STEP_PASSES 780                  /* 46,875 / 60.1 */
#define CAM_MIN     16.0                 /* cells: the camera's least height over the ground */
#define LV_CRUISE   110                  /* the live viewer's cruising height, for the curvature's blend */

static int world_ready;
static uint8_t page[16];                 /* $3C20-$3C2F (page[0] the status, read side) */
static uint8_t page2[16];                /* $3CF0-$3CFF */
static uint8_t w32[0x800];               /* $32:6000-67FF, the game's */
static uint8_t res[0x200];               /* $32:6800-69FF, as at the last snapshot */
static int done_pend, st_taken, st_late, st_ready;
static uint64_t next_step;
static int kfly, kwalk;

/* the renderer's worker */
static HANDLE rw_h, rw_ev;
static atomic_int rw_state;              /* 0 idle, 1 rendering, 2 done */
static atomic_int rw_run;
static struct { camera c; int parity, prev; uint32_t n; } job;
static uint8_t rw_out[38400];
static double rw_ms;

/* ---- the frame: the model's record and palette into the player's record ----
   The colour families (r3d_ref -fam, John 2026-11-09: the PC test as the model looks now): 4 bytes between V2
   and V0, COLDATA's three writes and the brightness, from the frame's CGRAM (words 126, 127), as r3d_hxv packs
   them; r3dlive.hxv's header says so (+221) */
static void pack_record(const uint8_t *rec, const uint8_t *cg, uint8_t *out) {
    static const struct { uint32_t src, len; } run[6] = {
        { 16384, 4096 }, { 0, 8192 }, { 20480, 4096 }, { 8192, 8192 },   /* S0 V1 S1 V2 */
        { 24576, 6656 }, { 31232, 3328 },                                /* V0: BG1, BG3 shared */
    };
    uint32_t at = 0;
    int k;
    memset(out, 0, 38400);
    for (k = 0; k < 6; k++) {
        if (k == 4 && opt_fam) {         /* the families' bytes, after V2's runs */
            uint32_t v = cg[252] | (uint32_t)cg[253] << 8;
            out[at++] = (uint8_t)(0x20 | (v & 31)); out[at++] = (uint8_t)(0x40 | ((v >> 5) & 31));
            out[at++] = (uint8_t)(0x80 | ((v >> 10) & 31)); out[at++] = (uint8_t)(cg[254] & 15);
        }
        memcpy(out + at, rec + run[k].src, run[k].len); at += run[k].len;
    }
    memcpy(out + at, cg, 256);           /* V0: CGRAM */
}

static DWORD WINAPI render_worker(LPVOID arg) {
    static uint8_t rec[REC_BYTES];
    uint8_t cg[256];
    LARGE_INTEGER q0, q1, qf;
    (void)arg;
    while (atomic_load(&rw_run)) {
        WaitForSingleObject(rw_ev, 50);
        if (atomic_load(&rw_state) != 1) continue;
        QueryPerformanceFrequency(&qf);
        QueryPerformanceCounter(&q0);
        {   /* the live viewer's lv_render: one pass, the band renderer's picture */
            stats st;
            int i;
            memset(&st, 0, sizeof st);
            band_rows_set(0);
            vset_clear();
            ntri = 0;
            for (i = 0; i < RTX * RTY; i++) nbin[i] = 0;
            gather(&job.c, &st);
            raster(&st);
            silhouette();
            sky_fill();
            weather_apply(&job.c);                           /* snow storms and sandstorms, in the map's weather regions */
            palette_now();                                   /* (the colour families, the sky: computed, or the block) */
            encode();
            record(job.parity, rec, job.prev);
            if (getenv("HX422_R3DSHOT") && job.n % 20 == 0) {   /* (a test: every 20th frame's picture and its camera, to that folder) */
                static uint8_t rgb[SW * SH * 3];
                char p[600];
                FILE *lf;
                preview(job.parity, rgb);
                snprintf(p, sizeof p, "%s/e%05u.png", getenv("HX422_R3DSHOT"), (unsigned)job.n);
                write_png(p, rgb, SW, SH, 3);
                snprintf(p, sizeof p, "%s/cam.txt", getenv("HX422_R3DSHOT"));
                if ((lf = fopen(p, "a"))) {
                    fprintf(lf, "e%05u: camera (%.1f, %.1f) %.1f cells up, yaw %d pitch %d; k %d; rings on (%.1f, %.1f); %ld triangles, %ld drawn%c", (unsigned)job.n, job.c.x / 256.0, job.c.z / 256.0,
                            job.c.y / 256.0, job.c.yaw, job.c.pitch, opt_curv, ring_x / 256.0, ring_z / 256.0, st.gen, st.drawn, 10);
                    fclose(lf);
                }
            }
        }
        make_cgram(cg);
        pack_record(rec, cg, rw_out);
        QueryPerformanceCounter(&q1);
        rw_ms = (q1.QuadPart - q0.QuadPart) * 1000.0 / qf.QuadPart;
        atomic_store(&rw_state, 2);
    }
    return 0;
}

/* ---- the tables, between the spec's bytes and the world engine ---- */
static void tables_in(void) {
    int s, i;
    for (s = 0; s < 64; s++) ws_unpack(E.table + 32 * s, &wlive[s]);
    for (i = 0; i < 16; i++) {
        const uint8_t *b = w32 + 16 * i;
        wpre[i] = (wpreset){ b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8] };
    }
    for (i = 0; i < 8; i++) {
        const uint8_t *b = w32 + 0x100 + 16 * i;
        wlt[i] = (wlight){ get24(b), get24(b + 3), get16w(b + 6), b[8], b[9], b[10], b[11] };
    }
    for (i = 0; i < 8; i++) {
        const uint8_t *b = w32 + 0x180 + 16 * i;
        wfz[i] = (wfog){ get24(b), get24(b + 3), b[6], b[7], get16w(b + 8), b[10] };
    }
    for (i = 0; i < 64; i++) {
        const uint8_t *b = w32 + 0x200 + 8 * i;
        wsh[i] = (wshape){ b[0], b[1], b[2], b[3], b[4], (int8_t)b[5], (int8_t)b[6] };
    }
    for (i = 0; i < 16; i++) {
        const uint8_t *b = w32 + 0x400 + 16 * i;
        wan[i] = (wanim){ b[0], b[1], b[2], b[3], (int8_t)b[4], (int8_t)b[5], b[6], b[7], b[8], b[9] };
    }
    for (s = 0; s < 64; s++) {
        const uint8_t *b = w32 + 0x500 + 4 * s;
        wst[s] = (wastate){ b[0], b[1], b[2], b[3] };
    }
    wreg.cam_mode = page[4];
    wreg.follow = page[5];
    if (wreg.cam_mode == 1 || wreg.cam_mode == 2) {   /* follow, orbit */
        wreg.back = get16w(page + 6);
        wreg.up = get16w(page + 8);
    } else {
        wreg.cx = get24(page + 6); wreg.cz = get24(page + 9); wreg.cy = get24(page + 12);
    }
    wreg.yaw = (uint16_t)get16w(page2 + 0);
    wreg.pitch = (uint16_t)get16w(page2 + 2);
    wreg.pad = (uint16_t)get16w(page2 + 4);
    wreg.padslot = page2[6];
}

static void tables_out(void) {           /* what the core moves, back into the game's bytes */
    int s;
    for (s = 0; s < 64; s++) {
        uint8_t *b = E.table + 32 * s;
        const wsprite *w = &wlive[s];
        put24(b + 0, w->x); put24(b + 3, w->z); put24(b + 6, w->y);
        put16w(b + 9, w->yaw); put16w(b + 26, w->fwd);
        w32[0x500 + 4 * s + 1] = wst[s].ctrl;          /* RESTART, cleared */
    }
}

static void results_snapshot(void) {
    int s, k;
    memset(res, 0, sizeof res);
    for (s = 0; s < 64; s++) {
        res[4 * s] = wres[s].status; res[4 * s + 1] = wres[s].zone;
        res[4 * s + 2] = (uint8_t)wres[s].ground; res[4 * s + 3] = (uint8_t)(wres[s].ground >> 8);
    }
    res[0x100] = (uint8_t)nwcontact;
    for (k = 0; k < nwcontact && k < 64; k++) { res[0x101 + 2 * k] = wcontact[k][0]; res[0x102 + 2 * k] = wcontact[k][1]; }
    for (s = 0; s < 64; s++) res[0x181 + s] = wfrm[s];
}

/* the feature switches, the clock, the sky: applied at a snapshot, with the renderer idle */
static void settings_apply(void) {
    uint8_t f = page[1];
    uint16_t tod = (uint16_t)get16w(page + 2);
    opt_sun = f & 1;
    opt_shadow = (f >> 1) & 1;
    opt_clouds = (f >> 2) & 1;
    opt_mist = (f >> 3) & 1;
    opt_sshadow = (f >> 4) & 1;
    opt_dither = (f >> 5) & 1;
    opt_haze = (f & 0x40) ? 13 : 0;
    opt_morph = (f >> 7) & 1;
    opt_flatground = page[15] & 1;       /* $3C2F bit 0, an experiment (not in the spec): the ground's light flat */
    sun_tod = tod >> 6;
    sun_frac = tod & 63;
    opt_skyk = page2[7] / 256.0;
}

static void snapshot(camera *c) {
    const wpose *q;
    i64 g1, g2, fy, floor_y;
    double alt, t;
    int f = wreg.follow & 63;
    settings_apply();
    w_snapshot(c);
    results_snapshot();
    /* the curvature by the followed sprite's height (the live viewer's blend) */
    q = &wp[f];
    alt = q->h8 / 256.0 - (double)(ground8(q->x, q->z) >> 8);
    {
        double clear = wpre[wlive[f].preset & 15].clear;
        t = (alt - clear) / (LV_CRUISE - clear);
        t = t < 0 ? 0 : t > 1 ? 1 : t;
    }
    opt_curv = (int)lrint(kwalk + (kfly - kwalk) * t);
    /* the terrain's rings on what the camera follows (not the camera, 14-22 cells behind it) */
    ring_on = wreg.cam_mode == 1 || wreg.cam_mode == 2;
    ring_x = q->x; ring_z = q->z;
    /* the camera's least height over the ground under it and under what it follows */
    if (wreg.cam_mode == 1 || wreg.cam_mode == 2) {
        g1 = ground8(q->x, q->z); g2 = ground8(c->x, c->z); fy = q->h8 * HS / 256;
        floor_y = (g1 > g2 ? g1 : g2) * HS / 256 + (i64)lrint(CAM_MIN * 256);
        if (c->y < floor_y) {
            double a0 = atan2((double)(c->y - fy), (double)wreg.back), a1 = atan2((double)(floor_y - fy), (double)wreg.back);
            c->y = floor_y;
            c->pitch = (c->pitch + (int)lrint((a1 - a0) * 512 / M_PI)) & 1023;
        }
    }
    w_cam_roof(c);                                       /* a tunnel: the camera down behind what it follows (w3d.c) */
    wind_x = (i64)(E.passes / 2344) * opt_wind; wind_z = wind_x / 2;
    anim_t = (int)(E.passes / 2344);                    /* (the rivers and the lava run) */
}

/* ---- the live clip's records (arm.c): 1 when record n is in out ---- */
int r3d_live_record(uint32_t n, uint8_t *out) {
    int s = atomic_load(&rw_state);
    if (!world_ready) return 0;
    if (s == 2 && job.n == n) {
        memcpy(out, rw_out, 38400);
        atomic_store(&rw_state, 0);
        return 1;
    }
    if (s == 1) return 0;                /* rendering */
    /* the snapshot for frame n: TAKEN if the game said FRAME DONE since the last, else LATE */
    if (done_pend) { st_taken = 1; st_late = 0; done_pend = 0; }
    else st_late = 1;
    tables_in();
    snapshot(&job.c);
    st_ready = 1;
    job.parity = (int)(n & 1);
    job.prev = n ? (int)((n - 1) & 1) : -1;
    job.n = n;
    atomic_store(&rw_state, 1);
    SetEvent(rw_ev);
    return 0;
}

/* ---- the 65816's side ---- */
int r3d_read(uint32_t addr, uint8_t *d) {
    uint32_t off = addr & 0xFFFF, bank = (addr >> 16) & 0x3F;
    if (!(addr & 0x400000) && off >= 0x3400 && off < 0x3C00) { *d = E.table[off - 0x3400]; return 1; }
    if (!(addr & 0x400000) && off >= 0x3C20 && off < 0x3C30) {
        if (off == 0x3C20) *d = (uint8_t)(0x80 | st_taken | st_late << 1 | st_ready << 2);   /* bit 7: a 3D core (hx_3d_if.v) */
        else *d = page[off - 0x3C20];
        return 1;
    }
    if (!(addr & 0x400000) && off >= 0x3CF0 && off < 0x3D00) { *d = page2[off - 0x3CF0]; return 1; }
    if (bank == 0x32 && off >= 0x6000 && off < 0x6800) { *d = w32[off - 0x6000]; return 1; }
    if (bank == 0x32 && off >= 0x6800 && off < 0x6A00) { *d = res[off - 0x6800]; return 1; }
    if (bank == 0x32 && off >= 0x6A00 && off < 0x8000) { *d = 0; return 1; }
    return 0;
}

int r3d_write(uint32_t addr, uint8_t d) {
    uint32_t off = addr & 0xFFFF, bank = (addr >> 16) & 0x3F;
    if (!(addr & 0x400000) && off >= 0x3400 && off < 0x3C00) { E.table[off - 0x3400] = d; return 1; }
    if (!(addr & 0x400000) && off >= 0x3C20 && off < 0x3C30) {
        if (off == 0x3C20) {
            if (d & 1) { done_pend = 1; st_taken = 0; }
            if (d & 2) {                 /* CLEAR: every slot off, the results cleared */
                int s;
                for (s = 0; s < 64; s++) E.table[32 * s + 17] = 0;
                memset(res, 0, sizeof res);
                st_ready = 0;
            }
        } else page[off - 0x3C20] = d;
        return 1;
    }
    if (!(addr & 0x400000) && off >= 0x3CF0 && off < 0x3D00) {
        page2[off - 0x3CF0] = d;
        switch (off) {
        case 0x3CFA:
            if ((d & 1) && !d_on) d_written = 0;         /* a start: the count from 0 */
            d_on = d & 1; d_pat = (d >> 1) & 1; d_scene = (d >> 2) & 1; d_nomask = (d >> 3) & 1;
            if (!d_on && atomic_load(&rw_state) == 2) atomic_store(&rw_state, 0);
            break;
        case 0x3CFB: d_base = (d_base & 0x7FF00) | d; break;
        case 0x3CFC: d_base = (d_base & 0x700FF) | ((uint32_t)d << 8); break;
        case 0x3CFD: d_base = (d_base & 0x0FFFF) | ((uint32_t)(d & 7) << 16); break;
        case 0x3CFE: d_nring = d; break;
        case 0x3CFF: d_scene_hi = d; break;
        }
        return 1;
    }
    if (bank == 0x32 && off >= 0x6000 && off < 0x6800) { w32[off - 0x6000] = d; return 1; }
    return 1;
}

/* the player's mailbox, while the core delivers (core.c routes $2BC0-$2BCF here) */
int r3d_mbox_read(uint32_t off, uint8_t *v) {
    if (!d_on || off < 0x2BCC || off > 0x2BCF) return 0;
    *v = off == 0x2BCC ? (uint8_t)d_written : off == 0x2BCD ? (uint8_t)(d_written >> 8) : off == 0x2BCF ? 1 : 0;
    return 1;
}

void r3d_mbox_write(uint32_t off, uint8_t v) {
    if (off == 0x2BC0) d_used_lo = v;
    if (off == 0x2BC1) d_used = (uint16_t)(d_used_lo | v << 8);
}

/* the ring: frames while there's room (the pattern at once; a rendered frame when it's in) */
static void deliver(void) {
    uint8_t *sr = mx_sram();
    if (!d_on || !d_nring) return;
    while ((uint16_t)(d_written - d_used) < d_nring) {
        uint32_t at = d_base + (d_written % d_nring) * R3P_SLOT;
        if (d_pat) {
            for (uint32_t b = 0; b < R3P_REC; b++) sr[(at + b) & 0x7FFFF] = r3p_byte(b, d_written);
        } else if (d_scene) {                            /* the scene, as hx_3d_rast.v: the frame's parity */
            static uint8_t rb[R3B_REC];
            uint32_t sa = (d_scene_hi << 11) & 0x7FFFF;
            if (r3b_render_x(sr + sa, 0x80000 - sa, rb, d_written & 1, d_nomask)) {
                hx_log("r3d: no scene at %05X", sa);
                d_on = 0;
                return;
            }
            if (sr[sa + 2] == 'F') {                     /* the colour families (R3F2): the record with their 4 bytes */
                static uint8_t fb[R3B_FREC];
                r3b_pack_fam(rb, fb);
                for (uint32_t b = 0; b < R3B_FREC; b++) sr[(at + b) & 0x7FFFF] = fb[b];
                if (getenv("HX422_R3DSHOT") && d_written < 2) {   /* (a test: the first two records as delivered, to that folder) */
                    char p[600];
                    FILE *o;
                    snprintf(p, sizeof p, "%s/scene%u.frec", getenv("HX422_R3DSHOT"), (unsigned)d_written);
                    if ((o = fopen(p, "wb"))) { fwrite(fb, 1, R3B_FREC, o); fclose(o); }
                }
            } else
                for (uint32_t b = 0; b < R3B_REC; b++) sr[(at + b) & 0x7FFFF] = rb[b];
        } else {
            static uint8_t rb[38400];
            if (d_written >= d_nring && (uint16_t)(d_written - d_used) >= LIVE_AHEAD) return;
            if (!world_ready || !r3d_live_record(d_written, rb)) return;
            for (uint32_t b = 0; b < R3P_SLOT; b++) sr[(at + b) & 0x7FFFF] = rb[b];
        }
        d_written++;
    }
}

/* ---- the core configured ---- */
static void world_bake(void) {
    /* the terrain editor's edits (tools/r3d_edit.c): tools/r3d_edits.txt in the repo this was built from */
    static char edits[600];
    char *s1, *s2;
    snprintf(edits, sizeof edits, "%s", __FILE__);
    s1 = strrchr(edits, 92); s2 = strrchr(edits, '/');
    if (s2 > s1) s1 = s2;
    if (s1) { *s1 = 0; s2 = strrchr(edits, 92); s1 = strrchr(edits, '/'); if (s2 > s1) s1 = s2; }
    if (s1) strcpy(s1 + 1, "tools/r3d_edits.txt"); else snprintf(edits, sizeof edits, "tools/r3d_edits.txt");
    /* the look as the model has it now (John, 2026-11-09): the colour families, no sun lighting on the land,
       the dithered sky true to the old colours, its horizon on the globe's and bent with it, the mountains'
       stone and snow, no dusk blend. r3dlive.hxv must be a families clip (r3d_hxv -live on a -fam flight) */
    char *argv[] = { "r3d", "-clouds", "-volcano", "-worldc", "2048", "-curvc", "-flatmap", "60",
                     "-sunk", "0.25", "-skyk", "0.03125",
                     "-fam", "-fixedlight", "-skydith", "-skyhorizon", "-skycurve", "-splitmtn", "-nodusk",
                     "-graymtn", "-tall", "-grassbake", "-mbsoft", "4", "-mbfam", "-despeckle", "8", "-matedit", edits,
                     "-treestamp", "32", "-trunkcol", "-clusters", "-cloudstamp", "-cloudr", "280", "-cloudfade", "100",
                     "-tin", "-tinlowmerge", "-fallvol", "-lavadither", "-lavafringe", "-tinfar", "512", "-piner", "480", "-pineedge", "600", "-pinedense", "80", "-skylat", "1", "emu", NULL };   /* (gray ranges, peaks 1.67x, the grass's light baked, soft borders, one pair a coast: John, 2026-11-09/10) */
    DWORD t0 = GetTickCount();
    if (getenv("HX422_R3DGRID")) { argv[38] = "emu"; argv[39] = NULL; }   /* (a test: the world as before the mesh, to compare) */
    {   /* a test of the weather: HX422_WEATHER="-matedit FILE -weather 1 16 -skygrey" is inserted before the output folder (a test) */
        static char *wargv[96];
        static char wbuf[256];
        const char *wx = getenv("HX422_WEATHER");
        int nargs = getenv("HX422_R3DGRID") ? 39 : 54, nw = 0, i;
        for (i = 0; i < nargs - 1; i++) wargv[nw++] = argv[i];
        if (wx && strlen(wx) < sizeof wbuf) {
            char *tok;
            strcpy(wbuf, wx);
            for (tok = strtok(wbuf, " "); tok && nw < 90; tok = strtok(NULL, " ")) wargv[nw++] = tok;
        }
        wargv[nw++] = argv[nargs - 1];
        wargv[nw] = NULL;
        r3d_ref_main(nw, wargv);
    }   /* (the triangle mesh: the cliffs, the falls, the roofs: 2026-11-11; and the far pines and puffs as stamps, the trunks as columns, the pines from clusters: 2026-11-11) */
    opt_bands = 0; opt_adaptive = 0; opt_sprites = 1;   /* as the live viewer renders */
    kfly = opt_curv; kwalk = kfly / 4;
    w_reset();
    w_choose_pass();
    pass_build();
    world_ready = 1;
    hx_log("3D core: the world baked (%d x %d cells, curvature k %d flying, %d on foot) in %lu ms; %d edited cells (%s)",
           GN, GN, kfly, kwalk, (unsigned long)(GetTickCount() - t0), matedit_n, edits);
}

void r3d_power(void) {
    if (atomic_load(&rw_state) == 1) while (atomic_load(&rw_state) == 1) Sleep(1);
    atomic_store(&rw_state, 0);
    memset(page, 0, sizeof page); memset(page2, 0, sizeof page2);
    memset(w32, 0, sizeof w32); memset(res, 0, sizeof res);
    d_on = d_pat = d_scene = d_nomask = 0; d_base = d_nring = d_scene_hi = 0; d_used = d_written = 0; d_used_lo = 0;
    page[1] = 0xFE;                      /* the features: all on but the sun's mood, as the world viewer */
    page2[7] = 8;                        /* the stars at 1/32 (r3d-world.bat's -skyk) */
    done_pend = st_taken = st_late = st_ready = 0;
    next_step = E.passes + STEP_PASSES;
    if (E.core != CORE_3D) return;
    if (!world_ready) world_bake();
    w_reset();
    memset(wpre, 0, sizeof wpre); memset(wsh, 0, sizeof wsh); memset(wan, 0, sizeof wan);
    if (!rw_h) {
        rw_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
        atomic_store(&rw_run, 1);
        rw_h = CreateThread(NULL, 0, render_worker, NULL, 0, NULL);
    }
}

/* the 3D command block: $3CD1 the argument, $3CD2 the op (provisional: see the register map above). Ops: 1 the weather
 * (arg: kind in bits 0-2, 0 clear, 1 snow, 2 sand, 3 marble dust; intensity in bits 3-7, 0-16); 2 a terrain patch (arg: id
 * in bits 0-6, on in bit 7); 4 the sky's base colour ($3CD3-$3CD4: BGR555); 5 the sun and 6 the moon ($3CD3-$3CD4 azimuth,
 * $3CD5-$3CD6 elevation, 1024ths, up positive); 7 the star globe's angle ($3CD3-$3CD4, 1024ths); 12 the sun's screen position (x, y = $3CD3-$3CD6, signed; arg bit 0 hidden) and 13 the moon's (arg bits 0-2 the phase, bit 3 hidden), both from the 65816's projection (snes/sky_clock/sky.c); 9 push a byte of a 3D line
 * list (arg) into the buffer begun; 10 begin the list in buffer arg & 1; 11 commit it: drawn every frame until the next commit.
 * A line is 7 bytes: start x, z (cells from the camera's cell, signed), start height (cells above the ground there), the end
 * (the same three), and colour (material in bits 0-3, light in bits 4-5). The 65816 keeps the time of day and sends these;
 * the renderer has no zones, storms or clock of its own for them. Ops 1, 2, 4-7, 12, 13 wait until the render is idle; 9 and 10 do
 * not (the buffer is not drawn); 11 waits. Any other op does nothing. */
void r3d_cmd_write(uint32_t a, uint8_t d) {     /* the 3D command block: $3CD1 the argument, $3CD2 the op; $3CD3-$3CD6 a strike's cell (x, z) */
    static uint8_t arg, xl, xh, zl, zh;
    if (a == 0xD1) { arg = d; return; }
    if (a == 0xD3) { xl = d; return; }
    if (a == 0xD4) { xh = d; return; }
    if (a == 0xD5) { zl = d; return; }
    if (a == 0xD6) { zh = d; return; }
    if (a != 0xD2) return;
    if (d == 10) { line_begin(arg & 1); return; }   /* op 10: begin a line list in buffer 0 or 1 (no wait: the buffer is not drawn) */
    if (d == 9) { line_push(arg); return; }         /* op 9: a byte of that list (no wait) */
    if (d == 11) {                                  /* op 11: commit the list: drawn from the next frame, until the next commit */
        while (atomic_load(&rw_state) == 1) Sleep(1);
        line_commit();
        if (getenv("HX422CMDLOG")) fprintf(stderr, "cmd: lines committed: %u bytes\n", (unsigned)lpush_n);
        return;
    }
    if (getenv("HX422CMDLOG")) fprintf(stderr, "cmd: op %u arg %u x %d z %d\n", (unsigned)d, (unsigned)arg,
        (int)(int16_t)((uint16_t)xl | ((uint16_t)xh << 8)), (int)(int16_t)((uint16_t)zl | ((uint16_t)zh << 8)));
    while (atomic_load(&rw_state) == 1) Sleep(1);
    if (d == 1) weather_set(arg & 7, arg >> 3);   /* the weather: arg = kind (bits 0-2) | intensity << 3 */
    else if (d == 2) patch_set(arg & 127, arg >> 7);   /* a terrain patch: arg = id | on << 7 */
    else if (d == 4) sky_colour_set((int)xl | ((int)xh << 8));   /* the sky's colour, BGR555 */
    else if (d == 5) sun_set((int)xl | ((int)xh << 8), (int)(int16_t)((uint16_t)zl | ((uint16_t)zh << 8)));   /* the sun: az, el */
    else if (d == 6) moon_set((int)xl | ((int)xh << 8), (int)(int16_t)((uint16_t)zl | ((uint16_t)zh << 8)));   /* the moon: az, el */
    else if (d == 7) star_set((int)xl | ((int)xh << 8));   /* the star globe's angle */
    else if (d == 12) sun_scr_set((int)(int16_t)((uint16_t)xl | ((uint16_t)xh << 8)), (int)(int16_t)((uint16_t)zl | ((uint16_t)zh << 8)), arg & 1);   /* the sun's screen position (sky.c): arg bit 0 hidden */
    else if (d == 13) moon_scr_set((int)(int16_t)((uint16_t)xl | ((uint16_t)xh << 8)), (int)(int16_t)((uint16_t)zl | ((uint16_t)zh << 8)), arg & 7, (arg >> 3) & 1);   /* the moon's: arg bits 0-2 the phase, bit 3 hidden */
}

/* the render thread stops before the DLL is unloaded: bsnes calls hx422emu_shutdown, then frees the DLL. Left running,
   the thread went on in the unloaded code and crashed (an access violation in render_worker, at its wait) */
void r3d_shutdown(void) {
    if (!rw_h) return;
    atomic_store(&rw_run, 0);
    SetEvent(rw_ev);
    WaitForSingleObject(rw_h, INFINITE);
    CloseHandle(rw_h); rw_h = NULL;
    CloseHandle(rw_ev); rw_ev = NULL;
    atomic_store(&rw_state, 0);
}

void r3d_tick(void) {
    if (!(E.passes & 15)) deliver();
    if (!world_ready || E.passes < next_step) return;
    next_step += STEP_PASSES;
    tables_in();
    w_step();
    tables_out();
}

/* a walkable start by the volcano's flow, facing it (the live viewer's V key): for tests and
   to give the demo ROM its constants */
int emu_find_start(int32_t *x, int32_t *z, int *yaw) {
    double A = vo_ang * M_PI / 180, d = VO_FLOW + 10;
    int32_t tx = (int32_t)((vo_x + d * cos(A) + 0.5) * 256), tz = (int32_t)((vo_z + d * sin(A) + 0.5) * 256);
    int rr, sx, sz;
    if (!world_ready) return 0;
    for (rr = 0; rr < 16; rr++)
        for (sz = -rr; sz <= rr; sz++)
            for (sx = -rr; sx <= rr; sx++)
                if (pflag[PIDX((tx >> 8) + sx, (tz >> 8) + sz)] & PF_WALK) {
                    *x = tx + sx * 256; *z = tz + sz * 256;
                    *yaw = (int)lrint(atan2(sin(A), -cos(A)) * 512 / M_PI) & 1023;
                    return 1;
                }
    return 0;
}

void r3d_status(char *buf, int n) {
    if (E.core != CORE_3D) { snprintf(buf, n, "-"); return; }
    snprintf(buf, n, "3D: render %.1f ms, k %d, taken %d late %d", rw_ms, opt_curv, st_taken, st_late);
}
