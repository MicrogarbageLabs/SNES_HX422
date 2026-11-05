/* ============================================================
 *  gen_vectors.c -- scenes and golden outputs for the hx_actor co-sim
 *
 *  Each case is a second-bus image plus a run of frames; every frame is
 *  the registers, the 2 KB actor table, and the golden OAM image and
 *  results from actor_ref.c (state carried frame to frame, as on the
 *  cart). Scenes follow ref/actor_test.c: sorting, the camera and the row
 *  wrap, fair rotation, flicker groups and pins, walkers, random chaos,
 *  random collision scenes (some wrapping the end of the bus), a pile that
 *  overflows the contact list, the sort modes with locked actors, and the
 *  doc's three cost scenes.
 *
 *  The bus image is written sparse (only bytes a scene put there); the
 *  bench fills everything else with random bytes, which the engine must
 *  never let into a result.
 *
 *  Writes vec/caseNN_info.hex, vec/caseNN_mem.hex, vec/caseNN_fMMM.hex,
 *  vec/ncases.txt and vec/groups.txt (each case's number and group, so
 *  run-cosim.sh can run one group at a time); with the argument "cost", the
 *  doc's cost scenes go to vcost/ instead.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "actor_ref.h"

static uint8_t  mem2[HX_AE_MEM2_SIZE];
static uint8_t  used[HX_AE_MEM2_SIZE];
static uint8_t  table[HX_AE_TABLE_BYTES];
static uint32_t alloc_at;

static uint32_t seed = 4242u;
static uint32_t rnd(void) { seed = seed * 1103515245u + 12345u; return seed >> 8; }
static int rr(int lo, int hi) { return lo + (int)(rnd() % (uint32_t)(hi - lo + 1)); }

/* ---- scene building (as actor_test.c) ------------------------------------- */

enum { SH_BOX, SH_SOLID, SH_DISC, SH_RING, SH_NOISE };

static void w2(uint32_t a, uint8_t v) {
    a &= HX_AE_MEM2_SIZE - 1u;
    mem2[a] = v;
    used[a] = 1;
}

static void scene_reset(uint32_t at) {
    memset(mem2, 0, sizeof mem2);
    memset(used, 0, sizeof used);
    memset(table, 0, sizeof table);
    for (unsigned i = 0; i < HX_AE_TABLE_BYTES; ++i)
        if ((i & 15u) == 15u) table[i] = (uint8_t)rnd();
    alloc_at = at;
}

static int shape_px(int shape, unsigned w, unsigned h, unsigned x, unsigned y) {
    const int cx = (int)w - 1, cy = (int)h - 1;
    const int dx = 2 * (int)x - cx, dy = 2 * (int)y - cy;
    const int r  = (int)(w < h ? w : h);
    switch (shape) {
    case SH_SOLID: return 1;
    case SH_DISC:  return dx * dx + dy * dy <= r * r;
    case SH_RING:  return dx * dx + dy * dy <= r * r && dx * dx + dy * dy > (r * r) / 3;
    case SH_NOISE: return rnd() % 3u == 0;
    default:       return 1;
    }
}

static uint32_t frame(unsigned w, unsigned h, int shape, int mox, int moy, int sox, int soy) {
    const uint32_t a = alloc_at & (HX_AE_MEM2_SIZE - 1u);
    const unsigned stride = shape == SH_BOX ? 0u : (w + 7u) / 8u;
    w2(a, (uint8_t)w);
    w2(a + 1, (uint8_t)h);
    w2(a + 2, (uint8_t)(stride | (rnd() & 0xF0u)));
    w2(a + 3, (uint8_t)mox);
    w2(a + 4, (uint8_t)moy);
    w2(a + 5, (uint8_t)sox);
    w2(a + 6, (uint8_t)soy);
    w2(a + 7, (uint8_t)rnd());
    for (unsigned y = 0; y < h; ++y)
        for (unsigned k = 0; k < stride; ++k) {
            uint8_t v = 0;
            for (unsigned b = 0; b < 8; ++b) {
                const unsigned x = 8 * k + b;
                const int on = x < w ? shape_px(shape, w, h, x, y) : (int)(rnd() & 1u);
                if (on) v |= (uint8_t)(0x80u >> b);
            }
            w2(a + 8 + y * stride + k, v);
        }
    alloc_at = a + 8 + h * stride + (uint32_t)rr(0, 5);
    return a;
}

static void slot(unsigned i, int x, int y, uint32_t fp, uint8_t flags, uint8_t layer,
                 uint8_t cmask, int z, int large, unsigned fgroup) {
    uint8_t *e = table + 16u * i;
    e[0] = (uint8_t)x;  e[1] = (uint8_t)((unsigned)x >> 8);
    e[2] = (uint8_t)y;  e[3] = (uint8_t)((unsigned)y >> 8);
    e[4] = (uint8_t)fp; e[5] = (uint8_t)(fp >> 8); e[6] = (uint8_t)((fp >> 16) | (rnd() & 0xF8u));
    e[7] = flags;
    e[8] = (uint8_t)(layer | (rnd() & 0xF8u));
    e[9] = cmask;
    e[10] = (uint8_t)z; e[11] = (uint8_t)((unsigned)z >> 8);
    e[12] = (uint8_t)i;
    e[13] = (uint8_t)rnd();
    e[14] = (uint8_t)((large ? 1u : 0u) | (fgroup << 1) | (rnd() & 0x80u));
}

/* ---- output ------------------------------------------------------------------ */

static const char *dir = "vec";
static int      lean;                                   /* "lean": collision off, depth sort, in vlean/ */
static int      ncase;
static int      nframe;
static HxAeState st;
static uint16_t clear_drops;
static unsigned max_contacts;
static const char *group = "cost";                    /* set in main, per scene */
static const char *case_group[100];

static void case_begin(uint16_t drops) {
    hx_ae_reset(&st);
    st.drops = drops;
    clear_drops = drops;
    nframe = 0;
    max_contacts = 0;
}

static void run_frame(const HxAeRegs *rg_in) {
    static uint8_t oam[HX_AE_OAM_BYTES], res[HX_AE_RES_BYTES];
    char fn[64];
    HxAeRegs lr = *rg_in;
    const HxAeRegs *rg = rg_in;
    if (lean) {                                          /* what a lean core does with any options */
        lr.opts = (uint8_t)((lr.opts | HX_AE_OPT_NO_COLLIDE) & ~HX_AE_OPT_MODE);
        rg = &lr;
    }
    hx_ae_run(table, mem2, rg, &st, oam, res, NULL);
    const unsigned nc = res[2] | (res[3] << 8);
    if (nc > max_contacts) max_contacts = nc;
    snprintf(fn, sizeof fn, "%s/case%02d_f%03d.hex", dir, ncase, nframe);
    FILE *f = fopen(fn, "w");
    if (!f) { perror(fn); exit(1); }
    const uint8_t regs[8] = { (uint8_t)rg->cam_x, (uint8_t)((uint16_t)rg->cam_x >> 8),
                              (uint8_t)rg->cam_y, (uint8_t)((uint16_t)rg->cam_y >> 8),
                              rg->obsel, rg_in->opts, 0, 0 };   /* lean: the engine sees the game's options */
    for (unsigned k = 0; k < 8; ++k) fprintf(f, "%02x\n", regs[k]);
    for (unsigned k = 0; k < HX_AE_TABLE_BYTES; ++k) fprintf(f, "%02x\n", table[k]);
    for (unsigned k = 0; k < HX_AE_OAM_BYTES; ++k) fprintf(f, "%02x\n", oam[k]);
    for (unsigned k = 0; k < HX_AE_RES_BYTES; ++k) fprintf(f, "%02x\n", res[k]);
    fclose(f);
    ++nframe;
}

static void case_end(const char *name) {
    char fn[64];
    snprintf(fn, sizeof fn, "%s/case%02d_mem.hex", dir, ncase);
    FILE *f = fopen(fn, "w");
    if (!f) { perror(fn); exit(1); }
    unsigned bytes = 0;
    for (uint32_t a = 0; a < HX_AE_MEM2_SIZE; ++a) {
        if (!used[a]) continue;
        if (a == 0 || !used[a - 1]) fprintf(f, "@%05x\n", a);
        fprintf(f, "%02x\n", mem2[a]);
        ++bytes;
    }
    fclose(f);
    snprintf(fn, sizeof fn, "%s/case%02d_info.hex", dir, ncase);
    f = fopen(fn, "w");
    fprintf(f, "%04x\n%04x\n", nframe, clear_drops);
    fclose(f);
    printf("case %2d  %-24s %3d frames, %6u bus bytes, up to %u contacts\n", ncase, name, nframe, bytes,
           max_contacts);
    case_group[ncase] = group;
    ++ncase;
}

/* ---- scenes -------------------------------------------------------------------- */

static void c_sort(void) {
    HxAeRegs rg = { 0, 0, 4u << 5, 0 };
    case_begin(0);
    scene_reset(0x1000);
    const uint32_t big = frame(64, 64, SH_SOLID, -32, -64, -32, -64);
    const uint32_t sml = frame(16, 16, SH_SOLID, -8, -16, -8, -16);
    slot(0, 40, 120, big, 0x81, 0, 0, 0, 1, 0);
    slot(1, 80, 121, sml, 0x81, 0, 0, 0, 0, 0);
    slot(2, 120, 120, sml, 0x81, 0, 0, 0, 0, 0);
    slot(3, 160, 100, sml, 0x81, 0, 0, 40, 0, 0);
    slot(4, 200, 90, sml, 0x81, 0, 0, 0, 0, 0);
    slot(5, 60, 10, sml, 0x83, 0, 0, 0, 0, 0);
    slot(6, 100, 200, sml, 0x80, 0, 0, 0, 0, 0);
    slot(7, 140, 150, sml, 0xC1, 0, 0, 0, 0, 0);
    run_frame(&rg);
    case_end("sort");
}

static void c_camera(void) {
    HxAeRegs rg = { 100, 50, 4u << 5, 0 };
    case_begin(0);
    scene_reset(0x2000);
    const uint32_t big = frame(64, 64, SH_SOLID, -32, -64, -32, -64);
    const uint32_t sml = frame(16, 16, SH_SOLID, -8, -16, -8, -16);
    slot(0, 150, 150, sml, 0x81, 0, 0, 0, 0, 0);
    slot(1, 8, 24, sml, 0x93, 0, 0, 0, 0, 0);
    slot(2, 228, 314, big, 0x81, 0, 0, 0, 1, 0);
    slot(3, 400, 150, sml, 0x81, 0, 0, 0, 0, 0);
    slot(4, 150, 50, sml, 0x81, 0, 0, 0, 0, 0);
    /* the edges of the screen, each side of the line */
    slot(5, 100 - 16 + 1 + 8, 150, sml, 0x91, 0, 0, 0, 0, 0);   /* fixed: sprite x -15 */
    slot(6, -16 + 8, 150, sml, 0x91, 0, 0, 0, 0, 0);            /* sprite x -16: off */
    slot(7, 255 + 8, 150, sml, 0x91, 0, 0, 0, 0, 0);            /* sprite x 255: on */
    slot(8, 120, 223 + 16, sml, 0x91, 0, 0, 0, 0, 0);           /* sprite y 223: on */
    slot(9, 120, 224 + 16, sml, 0x91, 0, 0, 0, 0, 0);           /* sprite y 224: off */
    slot(10, 140, -15 + 16, sml, 0x91, 0, 0, 0, 0, 0);          /* sprite y -15: on, wraps */
    slot(11, 160, 0, sml, 0x91, 0, 0, 0, 0, 0);                 /* sprite y -16: off */
    slot(12, 180, 192 + 64, big, 0x91, 0, 0, 0, 1, 0);          /* y 192, h 64: ends on 255 */
    slot(13, 200, 193 + 64, big, 0x91, 0, 0, 0, 1, 0);          /* y 193: one row wraps */
    run_frame(&rg);
    rg.opts = HX_AE_OPT_ONSCREEN_SLIVERS;
    run_frame(&rg);
    case_end("camera, edges, wrap");
}

static void c_fair(unsigned N, unsigned warm, unsigned F) {
    HxAeRegs rg = { 0, 0, 2u << 5, 0 };
    case_begin(0);
    scene_reset(0x3000);
    const uint32_t big = frame(64, 64, SH_SOLID, -32, -64, -32, -64);
    for (unsigned i = 0; i < N; ++i) slot(i, 32 + (int)i * 24, 40 + 70 * (int)(i % 3), big, 0x81, 0, 0, 0, 1, 0);
    for (unsigned f = 0; f < warm; ++f) run_frame(&rg);
    for (unsigned i = 0; i < N; ++i) slot(i, 32 + (int)i * 24, 150, big, 0x81, 0, 0, 0, 1, 0);
    for (unsigned f = 0; f < F; ++f) run_frame(&rg);
    char name[32];
    snprintf(name, sizeof name, "fairness %u for 4", N);
    case_end(name);
}

static void c_groups(void) {
    HxAeRegs rg = { 0, 0, 2u << 5, 0 };
    case_begin(0);
    scene_reset(0x4000);
    const uint32_t big = frame(64, 64, SH_SOLID, -32, -64, -32, -64);
    slot(0, 40, 150, big, 0x81, 0, 0, 0, 1, 5);
    slot(1, 70, 150, big, 0x81, 0, 0, 0, 1, 5);
    for (unsigned i = 2; i < 7; ++i) slot(i, 40 + 30 * (int)i, 150, big, 0x81, 0, 0, 0, 1, 0);
    slot(9, 30, 100, big, 0x81, 0, 0, 0, 1, 5);          /* a third piece, on other rows */
    for (unsigned f = 0; f < 30; ++f) run_frame(&rg);
    case_end("flicker group");
}

static void c_pins(void) {
    HxAeRegs rg = { 0, 0, 2u << 5, 0 };
    case_begin(0);
    scene_reset(0x5000);
    const uint32_t big = frame(64, 64, SH_SOLID, -32, -64, -32, -64);
    for (unsigned i = 0; i < 6; ++i) slot(i, 30 + 30 * (int)i, 120, big, 0xA1, 0, 0, 0, 1, 0);
    slot(6, 100, 125, big, 0x81, 0, 0, 0, 1, 0);
    slot(7, 140, 125, big, 0x81, 0, 0, 0, 1, 0);
    slot(8, 100, 200, big, 0xA1, 0, 0, 0, 1, 7);         /* pinned group member */
    slot(9, 130, 200, big, 0x81, 0, 0, 0, 1, 7);         /* so its partner is pinned too */
    for (unsigned i = 10; i < 14; ++i) slot(i, 20 * (int)i - 150, 205, big, 0x81, 0, 0, 0, 1, 0);
    for (unsigned f = 0; f < 6; ++f) run_frame(&rg);
    case_end("pinned overload");
}

static int walk_lock;                                  /* lock the HUD and every 7th walker */

static void c_walkers(uint8_t obsel, uint8_t opts, unsigned nact, unsigned F, const char *name) {
    HxAeRegs rg = { 0, 0, obsel, opts };
    int px[128], py[128], vx[128], vy[128];
    uint32_t fr[4];
    case_begin(0);
    scene_reset(0x60000);
    fr[0] = frame(16, 16, SH_DISC, -8, -16, -8, -16);
    fr[1] = frame(32, 32, SH_RING, -16, -32, -16, -32);
    fr[2] = frame(16, 32, SH_NOISE, -8, -32, -8, -32);
    fr[3] = frame(64, 64, SH_BOX, -32, -64, -32, -64);
    for (unsigned i = 0; i < nact; ++i) {
        px[i] = rr(-40, 400); py[i] = rr(-40, 320); vx[i] = rr(-3, 3); vy[i] = rr(-2, 2);
    }
    for (unsigned f = 0; f < F; ++f) {
        rg.cam_x = (int16_t)(f / 3); rg.cam_y = (int16_t)(f / 5);
        for (unsigned i = 0; i < nact; ++i) {
            px[i] += vx[i]; py[i] += vy[i];
            if (px[i] < -60 || px[i] > 460) vx[i] = -vx[i];
            if (py[i] < -60 || py[i] > 360) vy[i] = -vy[i];
            uint8_t flags = (uint8_t)(0x81 | (i % 37 == 0 ? HX_AE_F_PINNED : 0) | (i % 23 == 5 ? HX_AE_F_HIDDEN : 0));
            if (i < 4) flags = 0xB3;
            if (walk_lock && (i < 4 || i % 7 == 2)) flags |= HX_AE_F_LOCKED;
            const int large = (int)((i + f / 10) & 1u);
            slot(i, i < 4 ? 8 + 16 * (int)i : px[i], i < 4 ? 24 : py[i], fr[i & 3], flags,
                 (uint8_t)(i & 7), 0xFF, (i % 11 == 0) ? (int)(f % 32) : 0, large,
                 (i % 19 == 3 || i % 19 == 4) ? 9u : 0u);
        }
        for (unsigned i = nact; i < 128; ++i) table[16 * i + 7] = (uint8_t)(rnd() & 0x7Fu);
        if (f % 13 == 7) table[16 * 10 + 7] = 0;
        if (opts & HX_AE_OPT_DIRECT) rg.opts = (uint8_t)(opts | ((f & 1u) ? 0x08u : 0u));   /* mode 3 too */
        run_frame(&rg);
    }
    case_end(name);
}

/* Every byte random within reason: random OBSEL and options, flags, groups,
   offsets and sizes, a few hundred pixels around the screen. */
static void c_chaos(unsigned F) {
    HxAeRegs rg;
    uint32_t fr[10];
    case_begin((uint16_t)rnd());
    scene_reset(0x7FF00);                                /* frames wrap the end of the bus */
    for (unsigned k = 0; k < 10; ++k)
        fr[k] = frame((unsigned)rr(1, 64), (unsigned)rr(1, 64), rr(0, 4), rr(-70, 70), rr(-70, 70),
                      rr(-80, 80), rr(-80, 80));
    for (unsigned f = 0; f < F; ++f) {
        rg.cam_x = (int16_t)rr(-300, 300);
        rg.cam_y = (int16_t)rr(-300, 300);
        rg.obsel = (uint8_t)rnd();
        rg.opts  = (uint8_t)rnd();
        for (unsigned i = 0; i < 128; ++i) {
            uint8_t flags = (uint8_t)rnd();
            if (rnd() % 4) flags |= 0x80;
            if (rnd() % 3) flags &= (uint8_t)~0x40;
            if (rnd() % 4) flags &= (uint8_t)~0x20;
            slot(i, rg.cam_x + rr(-80, 340), rg.cam_y + rr(-80, 300), fr[rnd() % 10], flags,
                 (uint8_t)rnd(), (uint8_t)(rnd() % 3 ? rnd() : 0), rr(-40, 60), (int)(rnd() & 1),
                 rnd() % 5 ? 0u : (unsigned)rr(1, 4));
        }
        run_frame(&rg);
    }
    case_end("chaos");
}

static void c_clamp(void) {
    HxAeRegs rg = { 0, 0, 0, 0 };                        /* 8x8 / 16x16 */
    /* every stamp 65520 behind: frame 1 leaves 8 out and clamps the rest to
       32768 behind. Unclamped, the counter wraps in frame 2 and those never
       left out look "just left out" in frame 3. */
    case_begin(65520);
    scene_reset(0x9000);
    const uint32_t sml = frame(8, 8, SH_SOLID, -4, -8, -4, -8);
    for (unsigned i = 0; i < 40; ++i) slot(i, 4 + 6 * (int)i, 100, sml, 0x81, 0, 0, 0, 0, 0);
    for (unsigned f = 0; f < 4; ++f) run_frame(&rg);
    case_end("stamp clamp");
}

static void c_collide(unsigned n, int region, uint8_t opts) {
    HxAeRegs rg = { 0, 0, 3u << 5, opts };
    case_begin(0);
    scene_reset((uint32_t)rr(0, 0x7FFFF));
    uint32_t fr[6];
    for (unsigned k = 0; k < 6; ++k) {
        const unsigned w = (unsigned)rr(1, 64), h = (unsigned)rr(1, 64);
        fr[k] = frame(w, h, rr(0, 4), rr(-64, 63), rr(-64, 63), 0, 0);
    }
    for (unsigned i = 0; i < n; ++i) {
        const unsigned c = rnd() % 8u;
        const uint8_t cmask = c == 0 ? 0 : c == 1 ? (uint8_t)rnd() : 0xFF;
        slot(i, rr(-region, region), rr(-region, region), fr[rnd() % 6], (rnd() % 9 ? 0x80 : 0x00) | (uint8_t)(rnd() & 0x7F),
             (uint8_t)(rnd() & 7), cmask, 0, 0, 0);
    }
    run_frame(&rg);
    char name[40];
    snprintf(name, sizeof name, "collide%s n=%u region %d", opts & HX_AE_OPT_COARSE ? " 2x2" : "", n, region);
    case_end(name);
}

static void c_overflow(uint8_t opts) {
    HxAeRegs rg = { 0, 0, 3u << 5, opts };
    case_begin(0);
    scene_reset(0x7000);
    const uint32_t f = frame(32, 32, SH_SOLID, 0, 0, 0, -32);
    for (unsigned i = 0; i < 128; ++i) slot(i, 100 + (int)(i % 7), 100 + (int)(i % 5), f, 0x81, (uint8_t)(i & 7), 0xFF, 0, 0, 0);
    run_frame(&rg);
    case_end(opts & HX_AE_OPT_COARSE ? "overflow pile 2x2" : "overflow pile");
}

static void c_cost(const char *name, unsigned w, int spread_x, int spread_y, int pile, uint8_t opts) {
    HxAeRegs rg = { 0, 0, 4u << 5, opts };
    HxAeHits hb;
    HxAeSweepCost c;
    case_begin(0);
    scene_reset(0x10000);
    const uint32_t f = frame(w, w, SH_RING, 0, 0, 0, 0);
    for (unsigned i = 0; i < 128; ++i)
        slot(i, pile ? (int)(i % 4) : rr(0, spread_x), pile ? (int)(i % 3) : rr(0, spread_y), f, 0x81, 0, 0xFF, 0, 0, 0);
    hx_ae_collide_sweep(table, mem2, opts, &hb, &c);
    run_frame(&rg);
    char nm[64];
    snprintf(nm, sizeof nm, "cost %s", name);
    case_end(nm);
    printf("         model: %u bytes, %u pair tests, %u clocks\n", c.mask_bytes, c.pair_tests, c.cycles);
}


/* 32 large and 96 small, all piled on the same lines. In 2x2 cells the
 * masks are half the sprite's size (a 64x64 actor is 32 cell rows of 4
 * bytes). */
static void c_cost_mix(const char *name, unsigned wl, unsigned ws, uint8_t opts) {
    HxAeRegs rg = { 0, 0, 4u << 5, opts };
    HxAeHits hb;
    HxAeSweepCost c;
    case_begin(0);
    scene_reset(0x10000);
    const uint32_t fl = frame(wl, wl, SH_RING, 0, 0, 0, 0);
    const uint32_t fs = frame(ws, ws, SH_RING, 0, 0, 0, 0);
    for (unsigned i = 0; i < 128; ++i)
        slot(i, (int)(i % 4), (int)(i % 3), i < 32 ? fl : fs, 0x81, 0, 0xFF, 0, i < 32, 0);
    hx_ae_collide_sweep(table, mem2, opts, &hb, &c);
    run_frame(&rg);
    char nm[64];
    snprintf(nm, sizeof nm, "cost %s", name);
    case_end(nm);
    printf("         model: %u bytes, %u pair tests, %u clocks\n", c.mask_bytes, c.pair_tests, c.cycles);
}

/* the shuffle: 12 large actors on one row (4 fit), one of them locked, and
   a locked, pinned cursor */
static void c_shuffle_row(unsigned F) {
    HxAeRegs rg = { 0, 0, 2u << 5, HX_AE_OPT_SHUFFLE };
    case_begin(0);
    scene_reset(0x3000);
    const uint32_t big = frame(64, 64, SH_SOLID, -32, -64, -32, -64);
    const uint32_t sml = frame(8, 8, SH_BOX, 0, 0, 0, 0);
    slot(0, 100, 10, sml, 0x80 | HX_AE_F_LOCKED | HX_AE_F_PINNED, 0, 0, 0, 0, 0);
    for (unsigned i = 1; i <= 12; ++i)
        slot(2 * i, 8 + 16 * (int)i, 150, big, (uint8_t)(0x81 | (i == 2 ? HX_AE_F_LOCKED : 0)), 0, 0, 0, 1, 0);
    for (unsigned f = 0; f < F; ++f) run_frame(&rg);
    case_end("shuffle row");
}

int main(int argc, char **argv) {
    const int cost = argc > 1 && strcmp(argv[1], "cost") == 0;
    lean = argc > 1 && strcmp(argv[1], "lean") == 0;
    if (cost) dir = "vcost";
    if (lean) dir = "vlean";
    if (!cost) {
        group = "draw";
        c_sort();
        c_camera();
        c_fair(5, 20, 30);
        c_fair(7, 40, 50);
        c_groups();
        c_pins();
        c_clamp();
        group = "walkers";
        c_walkers(3u << 5, 0, 100, 30, "walkers 16/32");
        c_walkers(4u << 5, HX_AE_OPT_ONSCREEN_SLIVERS, 128, 30, "walkers 16/64 on-screen");
        c_walkers(0u << 5, 0, 128, 20, "walkers 8/16");
        group = "chaos";
        c_chaos(12);
        group = "collide";
        static const int regions[5] = { 20, 80, 200, 600, 32000 };
        for (unsigned s = 0; s < 20; ++s) c_collide(s == 0 ? 0 : s == 1 ? 1 : s == 2 ? 2 : (unsigned)rr(3, 128), regions[s % 5], 0);
        c_overflow(0);
        group = "coarse";
        for (unsigned s = 0; s < 15; ++s) c_collide(s == 0 ? 2 : (unsigned)rr(3, 128), regions[s % 5], HX_AE_OPT_COARSE);
        c_overflow(HX_AE_OPT_COARSE);
        group = "modes";
        walk_lock = 1;
        c_walkers(3u << 5, HX_AE_OPT_DEPTH, 100, 24, "walkers depth, locked");
        c_walkers(3u << 5, HX_AE_OPT_SHUFFLE, 100, 24, "walkers shuffle, locked");
        c_walkers(4u << 5, HX_AE_OPT_DIRECT, 128, 16, "walkers direct");
        walk_lock = 0;
        c_shuffle_row(40);
    } else {
        c_cost("16x16 scattered", 16, 240, 208, 0, 0);
        c_cost("64x64 scattered", 64, 192, 160, 0, 0);
        c_cost("64x64 piled", 64, 0, 0, 1, 0);
        c_cost_mix("32 at 64x64 + 96 at 16x16 piled", 64, 16, 0);
        c_cost_mix("same, 2x2 cells (32x32 + 8x8)", 32, 8, HX_AE_OPT_COARSE);
        c_cost("16x16 scattered, 2x2 cells", 8, 240, 208, 0, HX_AE_OPT_COARSE);
        c_cost("64x64 scattered, 2x2 cells", 32, 192, 160, 0, HX_AE_OPT_COARSE);
        c_cost("64x64 piled, 2x2 cells", 32, 0, 0, 1, HX_AE_OPT_COARSE);
    }

    char fn[64];
    snprintf(fn, sizeof fn, "%s/ncases.txt", dir);
    FILE *f = fopen(fn, "w");
    fprintf(f, "%d\n", ncase);
    fclose(f);
    snprintf(fn, sizeof fn, "%s/groups.txt", dir);
    f = fopen(fn, "w");
    for (int k = 0; k < ncase; ++k) fprintf(f, "%d %s\n", k, case_group[k]);
    fclose(f);
    return 0;
}
