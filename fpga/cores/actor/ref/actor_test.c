/* ============================================================
 *  actor_test.c -- self-test of the actor engine's golden model.
 *
 *  Every check is a consequence, recomputed independently of the model:
 *  OAM is decoded the way the PPU reads it, the front-to-back order is
 *  re-sorted here from the table, line counts are re-counted from the
 *  decoded OAM, the sweep is checked against the pairwise definition, and
 *  the pairwise definition against the built collider's golden model
 *  (collide_ref.c). Ends with the sweep's cost for the doc's scenes.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "actor_ref.h"
#include "collide_ref.h"

static uint8_t  mem2[HX_AE_MEM2_SIZE];
static uint8_t  table[HX_AE_TABLE_BYTES];
static uint32_t alloc_at;
static unsigned checks, fails;

#define CHECK(c, ...) do { ++checks; if (!(c)) { if (++fails <= 25) { \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)

static uint32_t seed = 12345u;
static uint32_t rnd(void) { seed = seed * 1103515245u + 12345u; return seed >> 8; }
static int rr(int lo, int hi) { return lo + (int)(rnd() % (uint32_t)(hi - lo + 1)); }

/* ---- scene building -------------------------------------------------------- */

enum { SH_BOX, SH_SOLID, SH_DISC, SH_RING, SH_NOISE };

static void w2(uint32_t a, uint8_t v) { mem2[a & (HX_AE_MEM2_SIZE - 1u)] = v; }

static void scene_reset(uint32_t at) {
    memset(table, 0, sizeof table);
    for (unsigned i = 0; i < HX_AE_TABLE_BYTES; ++i)   /* junk the 65816 may leave */
        if ((i & 15u) == 15u) table[i] = (uint8_t)rnd();
    alloc_at = at;
}

static int shape_px(int shape, unsigned w, unsigned h, unsigned x, unsigned y) {
    const int cx = (int)w - 1, cy = (int)h - 1;          /* doubled centre */
    const int dx = 2 * (int)x - cx, dy = 2 * (int)y - cy;
    const int r  = (int)(w < h ? w : h);                 /* doubled radius */
    switch (shape) {
    case SH_SOLID: return 1;
    case SH_DISC:  return dx * dx + dy * dy <= r * r;
    case SH_RING:  return dx * dx + dy * dy <= r * r && dx * dx + dy * dy > (r * r) / 3;
    case SH_NOISE: return rnd() % 3u == 0;
    default:       return 1;
    }
}

/* A frame descriptor with its mask. Padding bits past w are set at random:
 * the engine must ignore them. */
static uint32_t frame(unsigned w, unsigned h, int shape, int mox, int moy, int sox, int soy) {
    const uint32_t a = alloc_at & (HX_AE_MEM2_SIZE - 1u);
    const unsigned stride = shape == SH_BOX ? 0u : (w + 7u) / 8u;
    w2(a, (uint8_t)w);
    w2(a + 1, (uint8_t)h);
    w2(a + 2, (uint8_t)(stride | (rnd() & 0xF0u)));     /* high nibble ignored */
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
    alloc_at = a + 8 + h * stride;
    return a;
}

static void slot(unsigned i, int x, int y, uint32_t fp, uint8_t flags, uint8_t layer,
                 uint8_t cmask, int z, int large, unsigned fgroup) {
    uint8_t *e = table + 16u * i;
    e[0] = (uint8_t)x;  e[1] = (uint8_t)((unsigned)x >> 8);
    e[2] = (uint8_t)y;  e[3] = (uint8_t)((unsigned)y >> 8);
    e[4] = (uint8_t)fp; e[5] = (uint8_t)(fp >> 8); e[6] = (uint8_t)((fp >> 16) | (rnd() & 0xF8u));
    e[7] = flags;
    e[8] = (uint8_t)(layer | (rnd() & 0xF8u));          /* junk above bit 2 */
    e[9] = cmask;
    e[10] = (uint8_t)z; e[11] = (uint8_t)((unsigned)z >> 8);
    e[12] = (uint8_t)i;                                  /* tile = slot: identifies the entry */
    e[13] = (uint8_t)rnd();
    e[14] = (uint8_t)((large ? 1u : 0u) | (fgroup << 1));
}

/* ---- the PPU's view of an OAM image ---------------------------------------- */

typedef struct { int x, y; unsigned w, h, large; uint8_t b2, b3; } Ent;

static Ent ent(const uint8_t *oam, uint8_t obsel, unsigned k) {
    Ent e;
    const unsigned hi = (oam[512 + k / 4] >> (2 * (k % 4))) & 3u;
    const int x9 = oam[4 * k] | (int)((hi & 1u) << 8);
    e.x = x9 >= 256 ? x9 - 512 : x9;
    e.y = oam[4 * k + 1];
    e.large = hi >> 1;
    hx_ae_sprite_size(obsel, (int)e.large, &e.w, &e.h);
    e.b2 = oam[4 * k + 2];
    e.b3 = oam[4 * k + 3];
    return e;
}

/* Rows a sprite shows on, as the PPU draws it: one line below OAM y, wrapping. */
static int ent_row(const Ent *e, unsigned L) {
    if (!(e->x > -(int)e->w && e->x < 256)) return 0;
    return (unsigned)(((int)L - (e->y + 1)) & 255) < e->h;
}

static unsigned ent_slivers(const Ent *e, uint8_t opts) {
    if (!(opts & HX_AE_OPT_ONSCREEN_SLIVERS)) return e->w / 8;
    unsigned n = 0;
    for (unsigned c = 0; c < e->w / 8; ++c) {
        const int x0 = e->x + 8 * (int)c;
        if (x0 + 8 > 0 && x0 < 256) ++n;
    }
    return n;
}

/* ---- independent expectations from the table ------------------------------- */

typedef struct { int ok, x, y, key, locked; unsigned w, h, dgroup, slot; } Want;

/* the shuffle's numbers, written out again here */
static uint16_t my_rng;
static uint16_t my_xs(void) {
    uint16_t x = my_rng;
    x = (uint16_t)(x ^ (x << 7));
    x = (uint16_t)(x ^ (x >> 9));
    x = (uint16_t)(x ^ (x << 8));
    return my_rng = x;
}

/* call for every slot in order: it takes the slot's random number */
static Want want(unsigned i, const HxAeRegs *rg) {
    Want w = {0};
    const uint8_t *e = table + 16u * i;
    const uint16_t r = my_xs();
    const unsigned mode = rg->opts & 0x18u;
    w.slot = i;
    if ((e[7] & 0xC0u) != 0x80u) return w;              /* inactive or hidden */
    const uint32_t fp = (e[4] | (e[5] << 8) | ((uint32_t)e[6] << 16)) & 0x7FFFFu;
    const int fixed = (e[7] >> 4) & 1;
    const int x = (int16_t)(e[0] | (e[1] << 8)), y = (int16_t)(e[2] | (e[3] << 8));
    const int z = (int16_t)(e[10] | (e[11] << 8));
    const int gx = (int16_t)(x - (fixed ? 0 : rg->cam_x));
    const int gy = (int16_t)(y - (fixed ? 0 : rg->cam_y));
    hx_ae_sprite_size(rg->obsel, e[14] & 1, &w.w, &w.h);
    w.x = (int16_t)(gx + (int8_t)mem2[(fp + 5) & 0x7FFFFu]);
    w.y = (int16_t)(gy - z + (int8_t)mem2[(fp + 6) & 0x7FFFFu]);
    w.key = (mode == 0x08u) ? (int)r : gy;
    w.locked = (mode & 0x10u) || (e[7] & 0x04u);
    w.dgroup = e[7] & 3u;
    w.ok = w.x > -(int)w.w && w.x < 256 && w.y > -(int)w.h && w.y < 224;
    return w;
}

static int want_cmp(const void *pa, const void *pb) {
    const Want *a = pa, *b = pb;
    if (a->dgroup != b->dgroup) return a->dgroup > b->dgroup ? -1 : 1;
    if (a->key != b->key) return a->key > b->key ? -1 : 1;
    return a->slot < b->slot ? -1 : 1;
}

static int pinned_ish(unsigned i, const HxAeDebug *dbg) {
    const uint8_t *e = table + 16u * i;
    if (e[7] & HX_AE_F_PINNED) return 1;
    const unsigned g = HX_AE_FGROUP(e[14]);
    if (!g) return 0;
    for (unsigned k = 0; k < 128; ++k)
        if (dbg->eligible[k] && (table[16 * k + 7] & HX_AE_F_PINNED) && HX_AE_FGROUP(table[16 * k + 14]) == g)
            return 1;
    return 0;
}

/* Run one frame and check everything that must always hold. */
static uint8_t oam[HX_AE_OAM_BYTES], res[HX_AE_RES_BYTES];
static HxAeDebug dbg;

static void run_checked(const HxAeRegs *rg, HxAeState *st, const char *tag) {
    uint16_t stamp_before[128];
    const uint16_t drops_before = st->drops;
    const int direct = (rg->opts & 0x10u) != 0;
    memcpy(stamp_before, st->stamp, sizeof stamp_before);
    my_rng = st->rng;
    hx_ae_run(table, mem2, rg, st, oam, res, &dbg);

    /* the front-to-back order, re-sorted here */
    Want ws[128];
    unsigned nw = 0;
    for (unsigned i = 0; i < 128; ++i) { Want w = want(i, rg); if (w.ok) ws[nw++] = w; }
    qsort(ws, nw, sizeof ws[0], want_cmp);
    CHECK(nw == dbg.n_order, "%s: %u eligible, model says %u", tag, nw, dbg.n_order);
    for (unsigned p = 0; p < nw && p < dbg.n_order; ++p)
        CHECK(ws[p].slot == dbg.order[p], "%s: order[%u] = %u, want %u", tag, p, dbg.order[p], ws[p].slot);

    /* OAM: a drawn locked actor at its slot's entry; the other drawn ones
       in that order (a subsequence: never reordered) in the entries left;
       every other entry hidden */
    int at[128];                                        /* the ws index at each entry, or -1 */
    unsigned drawn = 0;
    for (unsigned k = 0; k < 128; ++k) at[k] = -1;
    for (unsigned p = 0; p < nw; ++p)
        if (dbg.drawn[ws[p].slot] && ws[p].locked) at[ws[p].slot] = (int)p;
    unsigned fill = 0;
    for (unsigned p = 0; p < nw; ++p) {
        if (!dbg.drawn[ws[p].slot] || ws[p].locked) continue;
        while (fill < 128 && at[fill] >= 0) ++fill;
        CHECK(fill < 128, "%s: no OAM entry left for slot %u", tag, ws[p].slot);
        if (fill < 128) at[fill++] = (int)p;
    }
    for (unsigned k = 0; k < 128; ++k) {
        const Ent e = ent(oam, rg->obsel, k);
        if (at[k] < 0) {
            unsigned rows = 0;
            for (unsigned L = 0; L < 224; ++L) rows += (unsigned)ent_row(&e, L);
            CHECK(rows == 0, "%s: unused OAM %u shows on %u rows", tag, k, rows);
            continue;
        }
        const Want *w = &ws[at[k]];
        const unsigned i = w->slot;
        CHECK(e.b2 == i, "%s: OAM %u is slot %u, want %u", tag, k, e.b2, i);
        CHECK(e.x == w->x && e.y == ((w->y - 1) & 255) && e.w == w->w && e.h == w->h,
              "%s: slot %u placed (%d,%d %ux%u), want (%d,%d %ux%u)", tag, i, e.x, e.y, e.w, e.h,
              w->x, (w->y - 1) & 255, w->w, w->h);
        CHECK(e.b3 == table[16 * i + 13], "%s: slot %u attributes", tag, i);
        ++drawn;
    }
    CHECK(res[HX_AE_RES_DRAWN] == drawn, "%s: drawn %u, want %u", tag, res[HX_AE_RES_DRAWN], drawn);
    if (direct) {                                       /* nothing is left out, no flag */
        for (unsigned p = 0; p < nw; ++p)
            CHECK(dbg.drawn[ws[p].slot], "%s: direct mode left slot %u out", tag, ws[p].slot);
        CHECK(!(res[HX_AE_RES_STATUS] & HX_AE_ST_PINNED_OVER), "%s: direct mode flagged", tag);
    }

    /* line counts from the PPU's view, and the limits */
    for (unsigned L = 0; L < 224; ++L) {
        unsigned s = 0, v = 0;
        for (unsigned q = 0; q < 128; ++q) {
            const Ent e = ent(oam, rg->obsel, q);
            if (ent_row(&e, L)) { ++s; v += ent_slivers(&e, rg->opts); }
        }
        CHECK(s == dbg.spr[L] && v == dbg.sliv[L], "%s: row %u counts %u/%u, model %u/%u",
              tag, L, s, v, dbg.spr[L], dbg.sliv[L]);
        if ((s > 32 || v > 34) && !direct) {
            CHECK(res[HX_AE_RES_STATUS] & HX_AE_ST_PINNED_OVER, "%s: row %u over (%u/%u), no flag", tag, L, s, v);
            for (unsigned q = 0; q < 128; ++q) {               /* only pinned may remain */
                const Ent e = ent(oam, rg->obsel, q);
                if (ent_row(&e, L))
                    CHECK(pinned_ish(e.b2, &dbg), "%s: row %u over with unpinned slot %u drawn", tag, L, e.b2);
            }
        }
    }

    /* who may flicker: only actors on rows that were over before leave-out
       (flicker-group members can follow a partner from another row) */
    for (unsigned p = 0; p < nw; ++p) {
        const unsigned i = ws[p].slot;
        if (pinned_ish(i, &dbg)) {
            CHECK(dbg.drawn[i], "%s: pinned slot %u left out", tag, i);
            continue;
        }
        if (HX_AE_FGROUP(table[16 * i + 14])) continue;
        int over = 0;
        for (unsigned r = 0; r < ws[p].h; ++r) {
            const unsigned L = (unsigned)(ws[p].y + (int)r) & 255u;
            if (L < 224 && (dbg.spr0[L] > 32 || dbg.sliv0[L] > 34)) over = 1;
        }
        if (!over) CHECK(dbg.drawn[i], "%s: slot %u left out with no overloaded row", tag, i);
    }

    /* flicker groups go together */
    for (unsigned i = 0; i < 128; ++i)
        for (unsigned j = i + 1; j < 128; ++j) {
            const unsigned g = HX_AE_FGROUP(table[16 * i + 14]);
            if (!g || g != HX_AE_FGROUP(table[16 * j + 14]) || !dbg.eligible[i] || !dbg.eligible[j]) continue;
            CHECK(dbg.drawn[i] == dbg.drawn[j], "%s: group %u split (%u, %u)", tag, g, i, j);
        }

    /* stamps: one counter step per actor left out; those left out hold
       distinct recent values; new slots are "just left out"; the rest keep
       theirs, clamped to 32768 behind */
    unsigned nleft = 0;
    uint8_t seen[128] = {0};
    for (unsigned i = 0; i < 128; ++i) nleft += dbg.eligible[i] && !dbg.drawn[i];
    CHECK((uint16_t)(st->drops - drops_before) == nleft, "%s: counter moved %u for %u left out", tag,
          (uint16_t)(st->drops - drops_before), nleft);
    for (unsigned i = 0; i < 128; ++i) {
        const int active = (table[16 * i + 7] & HX_AE_F_ACTIVE) != 0;
        const unsigned back = (uint16_t)(st->drops - st->stamp[i]);
        if (!active) {
            CHECK(back == 0, "%s: inactive slot %u stamp %u behind", tag, i, back);
        } else if (dbg.eligible[i] && !dbg.drawn[i]) {
            CHECK(back >= 1 && back <= nleft && !seen[back - 1], "%s: slot %u left out, stamp %u behind of %u", tag, i, back, nleft);
            if (back >= 1 && back <= nleft) seen[back - 1] = 1;
        } else {
            uint16_t w = stamp_before[i];
            if ((uint16_t)(st->drops - w) > 32768u) w = (uint16_t)(st->drops - 32768u);
            CHECK(st->stamp[i] == w, "%s: slot %u stamp %u, want %u", tag, i, st->stamp[i], w);
        }
    }

    CHECK((unsigned)(res[0] | (res[1] << 8)) == st->frame, "%s: frame number", tag);
}

/* ---- draw scenes ------------------------------------------------------------ */

static void test_sort(void) {
    HxAeRegs rg = { 0, 0, 4u << 5, 0 };                  /* 16x16 / 64x64 */
    HxAeState st;
    hx_ae_reset(&st);
    scene_reset(0x1000);
    const uint32_t big = frame(64, 64, SH_SOLID, -32, -64, -32, -64);
    const uint32_t sml = frame(16, 16, SH_SOLID, -8, -16, -8, -16);
    slot(0, 40, 120, big, 0x81, 0, 0, 0, 1, 0);          /* tall, feet 120 */
    slot(1, 80, 121, sml, 0x81, 0, 0, 0, 0, 0);          /* short, feet 121: in front of the tall one */
    slot(2, 120, 120, sml, 0x81, 0, 0, 0, 0, 0);         /* tie with slot 0: behind it */
    slot(3, 160, 100, sml, 0x81, 0, 0, 40, 0, 0);        /* jumping: drawn high, sorted at 100 */
    slot(4, 200, 90, sml, 0x81, 0, 0, 0, 0, 0);
    slot(5, 60, 10, sml, 0x83, 0, 0, 0, 0, 0);           /* group 3: in front of everything */
    slot(6, 100, 200, sml, 0x80, 0, 0, 0, 0, 0);         /* group 0: behind everything */
    slot(7, 140, 150, sml, 0xC1, 0, 0, 0, 0, 0);         /* hidden */
    run_checked(&rg, &st, "sort");
    const unsigned expect[] = { 5, 1, 0, 2, 3, 4, 6 };
    for (unsigned k = 0; k < 7; ++k)
        CHECK(oam[4 * k + 2] == expect[k], "sort: OAM %u is slot %u, want %u", k, oam[4 * k + 2], expect[k]);
    CHECK(oam[4 * 4 + 1] == (uint8_t)(100 - 40 - 16 - 1), "sort: jumping actor's OAM y %u", oam[17]);
    CHECK(res[HX_AE_RES_DRAWN] == 7, "sort: drawn %u", res[HX_AE_RES_DRAWN]);
}

static void test_camera_and_wrap(void) {
    HxAeRegs rg = { 100, 50, 4u << 5, 0 };
    HxAeState st;
    hx_ae_reset(&st);
    scene_reset(0x2000);
    const uint32_t big = frame(64, 64, SH_SOLID, -32, -64, -32, -64);
    const uint32_t sml = frame(16, 16, SH_SOLID, -8, -16, -8, -16);
    slot(0, 150, 150, sml, 0x81, 0, 0, 0, 0, 0);         /* screen (50, 100) */
    slot(1, 8, 24, sml, 0x93, 0, 0, 0, 0, 0);            /* HUD: screen-fixed */
    slot(2, 228, 314, big, 0x81, 0, 0, 0, 1, 0);         /* sprite top at row 200: wraps to rows 0-7 */
    slot(3, 400, 150, sml, 0x81, 0, 0, 0, 0, 0);         /* off the right: not drawn */
    slot(4, 150, 50, sml, 0x81, 0, 0, 0, 0, 0);          /* bottom on row 0: off the top */
    run_checked(&rg, &st, "camera");
    CHECK(dbg.eligible[0] && dbg.eligible[1] && dbg.eligible[2] && !dbg.eligible[3] && !dbg.eligible[4],
          "camera: eligibility %u%u%u%u%u", dbg.eligible[0], dbg.eligible[1], dbg.eligible[2], dbg.eligible[3], dbg.eligible[4]);
    /* rows 0-7 hold only the wrapped tail of slot 2; the HUD is rows 8-23 */
    CHECK(dbg.spr[3] == 1 && dbg.spr[7] == 1 && dbg.spr[200] == 1 && dbg.spr[40] == 0, "camera: wrap rows %u %u %u %u",
          dbg.spr[3], dbg.spr[7], dbg.spr[200], dbg.spr[40]);
}

/* N actors 64 wide on the same rows: 4 fit. Each should show 4 frames in N,
   evenly, starting from saturated ages. */
static void test_fairness(unsigned N) {
    HxAeRegs rg = { 0, 0, 2u << 5, 0 };                  /* 8x8 / 64x64 */
    HxAeState st;
    char tag[32];
    hx_ae_reset(&st);
    scene_reset(0x3000);
    const uint32_t big = frame(64, 64, SH_SOLID, -32, -64, -32, -64);
    for (unsigned i = 0; i < N; ++i) slot(i, 32 + (int)i * 24, 40 + 70 * (int)(i % 3), big, 0x81, 0, 0, 0, 1, 0);
    snprintf(tag, sizeof tag, "fair%u warm", N);
    for (unsigned f = 0; f < 300; ++f) run_checked(&rg, &st, tag);   /* apart: nobody left out */
    for (unsigned i = 0; i < N; ++i) slot(i, 32 + (int)i * 24, 150, big, 0x81, 0, 0, 0, 1, 0);

    const unsigned K = 4, F = 240;
    unsigned shown[16] = {0}, miss_run[16] = {0}, worst_run[16] = {0};
    snprintf(tag, sizeof tag, "fair%u", N);
    for (unsigned f = 0; f < N; ++f) run_checked(&rg, &st, tag);     /* settle */
    for (unsigned f = 0; f < F; ++f) {
        run_checked(&rg, &st, tag);
        unsigned n = 0;
        for (unsigned i = 0; i < N; ++i) {
            if (dbg.drawn[i]) { ++shown[i]; miss_run[i] = 0; ++n; }
            else if (++miss_run[i] > worst_run[i]) worst_run[i] = miss_run[i];
        }
        CHECK(n == (N < K ? N : K), "%s: %u drawn, want %u", tag, n, N < K ? N : K);
    }
    const unsigned limit = N <= K ? 0 : (N - K + K - 1) / K;
    for (unsigned i = 0; i < N; ++i) {
        const int want_shown = (int)(F * (N < K ? N : K) / N);
        CHECK(abs((int)shown[i] - want_shown) <= 1, "%s: slot %u shown %u of %u, want %d", tag, i, shown[i], F, want_shown);
        CHECK(worst_run[i] <= limit, "%s: slot %u missed %u frames running, limit %u", tag, i, worst_run[i], limit);
    }
}

/* The sort modes and locked actors. */
static void test_modes(void) {
    HxAeRegs rg = { 0, 0, 2u << 5, 0 };                  /* 8x8 / 64x64 */
    HxAeState st;
    unsigned shown[16] = {0}, moved = 0, locked_out = 0;
    uint8_t prev[16];

    /* depth: a locked cursor at the top of the screen (it would sort to the
       back) keeps OAM 0; a locked slot 5 keeps OAM 5 */
    hx_ae_reset(&st);
    scene_reset(0x3000);
    const uint32_t sml = frame(8, 8, SH_BOX, 0, 0, 0, 0);
    slot(0, 100, 10, sml, 0x80 | HX_AE_F_LOCKED, 0, 0, 0, 0, 0);
    for (unsigned i = 1; i < 10; ++i) slot(i, 20 + 24 * (int)i, 80 + 9 * (int)i, sml, 0x81, 0, 0, 0, 0, 0);
    table[16 * 5 + 7] |= HX_AE_F_LOCKED;
    run_checked(&rg, &st, "locked depth");
    CHECK(oam[2] == 0, "locked depth: OAM 0 is slot %u", oam[2]);
    CHECK(oam[4 * 5 + 2] == 5, "locked depth: OAM 5 is slot %u", oam[4 * 5 + 2]);
    CHECK(oam[4 * 1 + 2] == 9, "locked depth: OAM 1 is slot %u, want the lowest (9)", oam[4 * 1 + 2]);
    /* a locked actor that isn't drawn leaves its entry to the others */
    table[16 * 5 + 7] |= HX_AE_F_HIDDEN;
    run_checked(&rg, &st, "locked depth, hidden");
    CHECK(oam[4 * 5 + 2] != 5, "locked depth, hidden: OAM 5 still slot 5");

    /* shuffle: 12 large actors on one row, 4 fit: random leave-out, shown
       about a third each; the order changes; locked slot 0 stays at OAM 0 */
    rg.opts = HX_AE_OPT_SHUFFLE;
    hx_ae_reset(&st);
    scene_reset(0x3000);
    const uint32_t big2 = frame(64, 64, SH_SOLID, -32, -64, -32, -64);
    const uint32_t sml2 = frame(8, 8, SH_BOX, 0, 0, 0, 0);
    slot(0, 100, 10, sml2, 0x80 | HX_AE_F_LOCKED | HX_AE_F_PINNED, 0, 0, 0, 0, 0);
    for (unsigned i = 1; i <= 12; ++i)                    /* slots 2-24, gaps between */
        slot(2 * i, 8 + 16 * (int)i, 150, big2, (uint8_t)(0x81 | (i == 2 ? HX_AE_F_LOCKED : 0)), 0, 0, 0, 1, 0);
    memset(prev, 0, sizeof prev);
    const unsigned F = 600;
    for (unsigned f = 0; f < F; ++f) {
        run_checked(&rg, &st, "shuffle");
        unsigned n = 0;
        for (unsigned i = 1; i <= 12; ++i) if (dbg.drawn[2 * i]) { ++shown[i]; ++n; }
        CHECK(n == 4, "shuffle: %u drawn, want 4", n);
        CHECK(oam[2] == 0, "shuffle: OAM 0 is slot %u", oam[2]);
        if (dbg.drawn[4]) CHECK(oam[4 * 4 + 2] == 4, "shuffle: locked slot 4 at OAM %u", oam[4 * 4 + 2]);
        else locked_out++;
        if (memcmp(prev, dbg.order, 13) != 0) ++moved;
        memcpy(prev, dbg.order, 13);
    }
    unsigned dev = 0;
    for (unsigned i = 1; i <= 12; ++i) {
        CHECK(shown[i] > F / 3 - 60 && shown[i] < F / 3 + 60, "shuffle: slot %u shown %u of %u", 2 * i, shown[i], F);
        const unsigned d = (unsigned)abs((int)shown[i] - (int)(F / 3));
        if (d > dev) dev = d;
    }
    /* stamps would rotate exactly (every count within 1); random ones spread */
    CHECK(dev > 3, "shuffle: shown counts all within %u: a rotation, not random", dev);
    CHECK(locked_out > 0, "shuffle: the locked slot was never left out");
    CHECK(moved > F - 10, "shuffle: the order changed in %u of %u frames", moved, F);
    /* depth on the same scene never changes the order */
    rg.opts = HX_AE_OPT_DEPTH;
    moved = 0;
    for (unsigned f = 0; f < 20; ++f) {
        run_checked(&rg, &st, "shuffle scene, depth");
        if (f && memcmp(prev, dbg.order, 13) != 0) ++moved;
        memcpy(prev, dbg.order, 13);
    }
    CHECK(moved == 0, "depth: the order changed");

    /* direct: 40 actors on one row (over), every one at its slot's entry,
       inactive and off-screen slots hidden at theirs */
    rg.opts = HX_AE_OPT_DIRECT | HX_AE_OPT_NO_COLLIDE;
    hx_ae_reset(&st);
    scene_reset(0x3000);
    const uint32_t s16 = frame(8, 8, SH_BOX, 0, 0, 0, 0);
    for (unsigned i = 0; i < 40; ++i) slot(i * 3, (int)i * 6, 100, s16, 0x80 | (i & 3u), 0, 0, 0, i & 1u, 0);
    slot(7, 300, 100, s16, 0x80, 0, 0, 0, 0, 0);          /* off screen */
    run_checked(&rg, &st, "direct");
    for (unsigned i = 0; i < 40; ++i)
        CHECK(oam[4 * (i * 3) + 2] == i * 3, "direct: OAM %u is slot %u", i * 3, oam[4 * (i * 3) + 2]);
    CHECK(res[HX_AE_RES_DRAWN] == 40, "direct: drawn %u", res[HX_AE_RES_DRAWN]);
    rg.opts = 0x18;                                       /* mode 3 is direct too */
    run_checked(&rg, &st, "direct (3)");
    CHECK(res[HX_AE_RES_DRAWN] == 40, "direct (3): drawn %u", res[HX_AE_RES_DRAWN]);
}

static void test_groups_and_pins(void) {
    HxAeRegs rg = { 0, 0, 2u << 5, 0 };
    HxAeState st;
    hx_ae_reset(&st);
    scene_reset(0x4000);
    const uint32_t big = frame(64, 64, SH_SOLID, -32, -64, -32, -64);
    /* a two-piece macro actor (group 5) among 5 others on the same rows */
    slot(0, 40, 150, big, 0x81, 0, 0, 0, 1, 5);
    slot(1, 70, 150, big, 0x81, 0, 0, 0, 1, 5);
    for (unsigned i = 2; i < 7; ++i) slot(i, 40 + 30 * (int)i, 150, big, 0x81, 0, 0, 0, 1, 0);
    for (unsigned f = 0; f < 60; ++f) run_checked(&rg, &st, "group");

    /* six pinned on one row: can't fit, all drawn, flag set; two unpinned
       on that row are always left out */
    hx_ae_reset(&st);
    scene_reset(0x5000);
    const uint32_t big2 = frame(64, 64, SH_SOLID, -32, -64, -32, -64);
    for (unsigned i = 0; i < 6; ++i) slot(i, 30 + 30 * (int)i, 120, big2, 0xA1, 0, 0, 0, 1, 0);
    slot(6, 100, 125, big2, 0x81, 0, 0, 0, 1, 0);
    slot(7, 140, 125, big2, 0x81, 0, 0, 0, 1, 0);
    for (unsigned f = 0; f < 10; ++f) {
        run_checked(&rg, &st, "pinned");
        CHECK(res[HX_AE_RES_STATUS] & HX_AE_ST_PINNED_OVER, "pinned: no flag");
        CHECK(!dbg.drawn[6] && !dbg.drawn[7], "pinned: unpinned drawn on a pinned-full row");
    }
}

/* Random walkers: 300 frames, every invariant every frame. */
static void test_walkers(uint8_t obsel, uint8_t opts, unsigned nact, const char *tag) {
    HxAeRegs rg = { 0, 0, obsel, opts };
    HxAeState st;
    int px[128], py[128], vx[128], vy[128];
    uint32_t fr[4];
    hx_ae_reset(&st);
    scene_reset(0x60000);
    fr[0] = frame(16, 16, SH_DISC, -8, -16, -8, -16);
    fr[1] = frame(32, 32, SH_RING, -16, -32, -16, -32);
    fr[2] = frame(16, 32, SH_NOISE, -8, -32, -8, -32);
    fr[3] = frame(64, 64, SH_BOX, -32, -64, -32, -64);
    for (unsigned i = 0; i < nact; ++i) {
        px[i] = rr(-40, 400); py[i] = rr(-40, 320); vx[i] = rr(-3, 3); vy[i] = rr(-2, 2);
    }
    for (unsigned f = 0; f < 300; ++f) {
        rg.cam_x = (int16_t)(f / 3); rg.cam_y = (int16_t)(f / 5);
        for (unsigned i = 0; i < nact; ++i) {
            px[i] += vx[i]; py[i] += vy[i];
            if (px[i] < -60 || px[i] > 460) vx[i] = -vx[i];
            if (py[i] < -60 || py[i] > 360) vy[i] = -vy[i];
            uint8_t flags = (uint8_t)(0x81 | (i % 37 == 0 ? HX_AE_F_PINNED : 0) | (i % 23 == 5 ? HX_AE_F_HIDDEN : 0));
            if (i < 4) flags = 0xB3;                     /* HUD: pinned, fixed, group 3 */
            const int large = (int)((i + f / 50) & 1u);
            slot(i, i < 4 ? 8 + 16 * (int)i : px[i], i < 4 ? 24 : py[i], fr[i & 3], flags,
                 (uint8_t)(i & 7), 0xFF, (i % 11 == 0) ? (int)(f % 32) : 0, large,
                 (i % 19 == 3 || i % 19 == 4) ? 9u : 0u);
        }
        for (unsigned i = nact; i < 128; ++i) table[16 * i + 7] = (uint8_t)(rnd() & 0x7Fu);   /* inactive junk */
        if (f % 97 == 50) table[16 * 10 + 7] = 0;        /* despawn: age must clear */
        run_checked(&rg, &st, tag);
    }
}

/* ---- collision ---------------------------------------------------------------- */

static HxAeHits ha, hb;

static void random_collision_scene(unsigned n, int region) {
    scene_reset((uint32_t)rr(0, 0x7FFFF));               /* sometimes wraps the bus */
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
}

static void compare_hits(const char *tag) {
    CHECK(ha.n == hb.n, "%s: pairwise %u hits, sweep %u", tag, ha.n, hb.n);
    for (unsigned k = 0; k < ha.n && k < hb.n; ++k)
        if (memcmp(&ha.hit[k], &hb.hit[k], sizeof ha.hit[k]) != 0) {
            CHECK(0, "%s: hit %u differs: (%u,%u @%d,%d) vs (%u,%u @%d,%d)", tag, k,
                  ha.hit[k].a, ha.hit[k].b, ha.hit[k].cx, ha.hit[k].cy,
                  hb.hit[k].a, hb.hit[k].b, hb.hit[k].cx, hb.hit[k].cy);
            break;
        }
    CHECK(memcmp(ha.touched, hb.touched, 128) == 0, "%s: touched differs", tag);
}

static void test_sweep_equals_pairwise(void) {
    HxAeSweepCost c;
    unsigned total = 0;
    for (unsigned s = 0; s < 1500; ++s) {
        const int region = (int)(s % 5 == 0 ? 20 : s % 5 == 1 ? 80 : s % 5 == 2 ? 200 : s % 5 == 3 ? 600 : 32000);
        random_collision_scene((unsigned)rr(0, 128), region);
        for (unsigned m = 0; m < 2; ++m) {
            const uint8_t opts = m ? HX_AE_OPT_COARSE : 0;
            hx_ae_collide_pairwise(table, mem2, opts, &ha);
            hx_ae_collide_sweep(table, mem2, opts, &hb, &c);
            compare_hits(m ? "sweep coarse" : "sweep");
            total += ha.n;
        }
    }
    printf("sweep = pairwise on 1500 scenes, pixels and 2x2 cells (%u hits)\n", total);
}

/* 2x2 cells by a second definition: the same scene with every mask drawn
   at twice the size, at its cell's pixel position, collided pixel by pixel,
   must give the same contacts. Masks up to 32 cells so the copy fits 64. */
static HxAeBox cb[HX_AE_SLOTS];

static void test_coarse_is_doubled_pixels(void) {
    unsigned total = 0;
    for (unsigned s = 0; s < 600; ++s) {
        const int region = s % 4 == 0 ? 12 : s % 4 == 1 ? 60 : s % 4 == 2 ? 300 : 8000;
        scene_reset((uint32_t)rr(0, 0x7FFFF));
        uint32_t fr[6];
        for (unsigned k = 0; k < 6; ++k)
            fr[k] = frame((unsigned)rr(1, 32), (unsigned)rr(1, 32), rr(0, 4), rr(-64, 63), rr(-64, 63), 0, 0);
        const unsigned n = (unsigned)rr(0, 128);
        for (unsigned i = 0; i < n; ++i) {
            const unsigned c = rnd() % 8u;
            const uint8_t cmask = c == 0 ? 0 : c == 1 ? (uint8_t)rnd() : 0xFF;
            slot(i, rr(-region, region), rr(-region, region), fr[rnd() % 6], (rnd() % 9 ? 0x80 : 0x00) | (uint8_t)(rnd() & 0x7F),
                 (uint8_t)(rnd() & 7), cmask, 0, 0, 0);
        }
        hx_ae_collide_pairwise(table, mem2, HX_AE_OPT_COARSE, &ha);
        for (unsigned i = 0; i < HX_AE_SLOTS; ++i) hx_ae_load_box(table, mem2, HX_AE_OPT_COARSE, i, &cb[i]);

        scene_reset(0x40000);
        for (unsigned i = 0; i < HX_AE_SLOTS; ++i) {
            const HxAeBox *b = &cb[i];
            if (!b->active) continue;
            const unsigned w = 2 * b->w, h = 2 * b->h, st = b->box_only ? 0u : (w + 7u) / 8u;
            const uint32_t a = alloc_at;
            w2(a, (uint8_t)w); w2(a + 1, (uint8_t)h); w2(a + 2, (uint8_t)st);
            for (unsigned k = 3; k < 8; ++k) w2(a + k, 0);
            for (unsigned y = 0; y < h; ++y)
                for (unsigned k = 0; k < st; ++k) {
                    uint8_t v = 0;
                    for (unsigned t = 0; t < 8; ++t) {
                        const unsigned x = 8 * k + t, cx = x / 2, cy = y / 2;
                        if (x < w && (b->rows[cy * b->stride + cx / 8] & (0x80u >> (cx % 8)))) v |= (uint8_t)(0x80u >> t);
                    }
                    w2(a + 8 + y * st + k, v);
                }
            alloc_at = a + 8 + h * st;
            slot(i, 2 * b->x, 2 * b->y, a, 0x80, b->layer, b->cmask, 0, 0, 0);
        }
        hx_ae_collide_pairwise(table, mem2, 0, &hb);
        compare_hits("coarse vs doubled");
        total += ha.n;
    }
    printf("2x2 cells = doubled masks in pixels on 600 scenes (%u hits)\n", total);
}

/* Cells are floor(x / 2), negative coordinates included. */
static void test_coarse_edges(void) {
    static const struct { int ax, bx, hit, cx; } T[] = {
        { -2, -1, 1, -2 }, { -1,  0, 0, 0 }, { -3, -2, 0, 0 }, {  0,  1, 1, 0 },
        {  1,  2, 0, 0 },  { -4, -3, 1, -4 }, { 7, 6, 1, 6 },
    };
    for (unsigned t = 0; t < sizeof T / sizeof T[0]; ++t) {
        scene_reset(0x1000);
        const uint32_t f = frame(1, 1, SH_SOLID, 0, 0, 0, 0);
        slot(0, T[t].ax, -5, f, 0x80, 1, 0xFF, 0, 0, 0);
        slot(1, T[t].bx, -6, f, 0x80, 2, 0xFF, 0, 0, 0);
        hx_ae_collide_pairwise(table, mem2, HX_AE_OPT_COARSE, &ha);
        CHECK(ha.n == (unsigned)T[t].hit, "coarse edge %d/%d: %u hits", T[t].ax, T[t].bx, ha.n);
        if (ha.n && T[t].hit)
            CHECK(ha.hit[0].cx == T[t].cx && ha.hit[0].cy == -6, "coarse edge %d/%d: contact %d,%d",
                  T[t].ax, T[t].bx, ha.hit[0].cx, ha.hit[0].cy);
    }
}

/* The built collider's golden model, on the same scene in its own format
   (5-byte header, 24-bit PSRAM), must find the same contacts. */
static uint8_t old_mem[0x100000];

static int hit_sort(const void *pa, const void *pb) {
    const HxAeHit *a = pa, *b = pb;
    if (a->cy != b->cy) return a->cy < b->cy ? -1 : 1;
    if (a->a != b->a) return a->a < b->a ? -1 : 1;
    return a->b < b->b ? -1 : a->b > b->b;
}

static void test_against_collide_ref(void) {
    unsigned compared = 0;
    for (unsigned s = 0; s < 400; ++s) {
        const unsigned n = (unsigned)rr(0, 64);
        random_collision_scene(n, s % 2 ? 60 : 150);
        for (unsigned i = 64; i < 128; ++i) table[16 * i + 7] = 0;
        memset(old_mem, 0, sizeof old_mem);
        uint32_t at = 0x8000;
        for (unsigned i = 0; i < 64; ++i) {
            uint8_t *e = old_mem + 16 * i;
            memcpy(e, table + 16 * i, 16);
            const uint32_t fp = (table[16 * i + 4] | (table[16 * i + 5] << 8) | ((uint32_t)table[16 * i + 6] << 16)) & 0x7FFFFu;
            const unsigned w = mem2[fp & 0x7FFFF], h = mem2[(fp + 1) & 0x7FFFF], st = mem2[(fp + 2) & 0x7FFFF] & 15u;
            for (unsigned k = 0; k < 5; ++k) old_mem[at + k] = mem2[(fp + k) & 0x7FFFF];
            old_mem[at + 2] = (uint8_t)st;
            for (unsigned k = 0; k < h * st; ++k) old_mem[at + 5 + k] = mem2[(fp + 8 + k) & 0x7FFFF];
            e[4] = (uint8_t)at; e[5] = (uint8_t)(at >> 8); e[6] = (uint8_t)(at >> 16);
            at += 5 + h * st + 1;
            (void)w;
        }
        uint8_t r[HX422_COLL_RES_BYTES];
        hx422_collide_ref(old_mem, sizeof old_mem, 0, 64, r);
        hx_ae_collide_pairwise(table, mem2, 0, &ha);
        if (r[1]) continue;                              /* over its 64 cap: not comparable */
        HxAeHit old[64];
        for (unsigned k = 0; k < r[0]; ++k) {
            const uint8_t *c = r + 2 + 6 * k;
            old[k].a = c[0]; old[k].b = c[1];
            old[k].cx = (int16_t)(c[2] | (c[3] << 8)); old[k].cy = (int16_t)(c[4] | (c[5] << 8));
        }
        qsort(old, r[0], sizeof old[0], hit_sort);
        CHECK(ha.n == r[0], "collide_ref: %u hits, model %u", r[0], ha.n);
        if (ha.n == r[0]) CHECK(memcmp(old, ha.hit, ha.n * sizeof old[0]) == 0, "collide_ref: contacts differ");
        ++compared;
    }
    printf("pairwise = collide_ref.c on %u scenes\n", compared);
}

static void test_results_and_overflow(void) {
    HxAeRegs rg = { 0, 0, 3u << 5, 0 };
    HxAeState st;
    hx_ae_reset(&st);
    scene_reset(0x7000);
    const uint32_t f = frame(32, 32, SH_SOLID, 0, 0, 0, -32);
    for (unsigned i = 0; i < 128; ++i) slot(i, 100 + (int)(i % 7), 100 + (int)(i % 5), f, 0x81, (uint8_t)(i & 7), 0xFF, 0, 0, 0);
    run_checked(&rg, &st, "overflow");
    hx_ae_collide_pairwise(table, mem2, 0, &ha);
    CHECK(ha.n == HX_AE_MAX_HITS, "overflow: %u hits, want every pair", ha.n);
    CHECK((res[2] | (res[3] << 8)) == 256 && (res[4] & HX_AE_ST_OVERFLOW), "overflow: count %u status %u",
          res[2] | (res[3] << 8), res[4]);
    for (unsigned k = 0; k < 256; ++k) {
        const uint8_t *c = res + HX_AE_RES_CONTACTS + 6 * k;
        const HxAeHit *h = &ha.hit[k];
        CHECK(c[0] == h->a && c[1] == h->b && (int16_t)(c[2] | (c[3] << 8)) == h->cx && (int16_t)(c[4] | (c[5] << 8)) == h->cy,
              "overflow: contact %u encoded wrong", k);
    }
    for (unsigned i = 0; i < 128; ++i) CHECK(res[HX_AE_RES_TOUCHED + i] == 0xFF, "overflow: touched[%u] = %02X", i, res[8 + i]);
}

/* ---- cost of the doc's scenes ---------------------------------------------- */

static void cost(const char *name, unsigned w, int spread_x, int spread_y, int pile, uint8_t opts) {
    HxAeSweepCost c;
    scene_reset(0x10000);
    const uint32_t f = frame(w, w, SH_RING, 0, 0, 0, 0);   /* rings: hits come late or never */
    for (unsigned i = 0; i < 128; ++i)
        slot(i, pile ? (int)(i % 4) : rr(0, spread_x), pile ? (int)(i % 3) : rr(0, spread_y), f, 0x81, 0, 0xFF, 0, 0, 0);
    hx_ae_collide_sweep(table, mem2, opts, &hb, &c);
    printf("  %-34s %6u bytes %8u pair tests %8u clocks = %5.2f ms (%u hits)\n", name, c.mask_bytes,
           c.pair_tests, c.cycles, c.cycles / 96000.0, hb.n);
}

int main(void) {
    test_sort();
    test_camera_and_wrap();
    for (unsigned n = 4; n <= 9; ++n) test_fairness(n);
    test_groups_and_pins();
    test_modes();
    test_walkers(3u << 5, 0, 100, "walk16/32");
    test_walkers(4u << 5, HX_AE_OPT_ONSCREEN_SLIVERS, 128, "walk16/64 onscreen");
    test_walkers(0u << 5, 0, 128, "walk8/16");
    test_sweep_equals_pairwise();
    test_coarse_is_doubled_pixels();
    test_coarse_edges();
    test_against_collide_ref();
    test_results_and_overflow();

    printf("collision sweep cost at 96 MHz (128 actors, ring masks):\n");
    cost("16x16 scattered", 16, 240, 208, 0, 0);
    cost("64x64 scattered", 64, 192, 160, 0, 0);
    cost("64x64 piled", 64, 0, 0, 1, 0);
    cost("16x16 scattered, 2x2 cells", 8, 240, 208, 0, HX_AE_OPT_COARSE);
    cost("64x64 scattered, 2x2 cells", 32, 192, 160, 0, HX_AE_OPT_COARSE);
    cost("64x64 piled, 2x2 cells", 32, 0, 0, 1, HX_AE_OPT_COARSE);


    if (fails) { printf("ACTOR REF FAIL: %u of %u checks\n", fails, checks); return 1; }
    printf("ACTOR REF PASS: %u checks\n", checks);
    return 0;
}
