/* ============================================================
 *  actor_ref.c -- golden model of the HX-422 actor engine: the draw half
 *  (sort, line counts, leave-out, ages, OAM) and collision by definition.
 *  See actor_ref.h for the formats and rules.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include <stdlib.h>
#include <string.h>
#include "actor_ref.h"
#include "hx421_mask.h"

/* OBSEL bits 7-5: small w, h, large w, h */
static const uint8_t SIZES[8][4] = {
    { 8,  8, 16, 16}, { 8,  8, 32, 32}, { 8,  8, 64, 64}, {16, 16, 32, 32},
    {16, 16, 64, 64}, {32, 32, 64, 64}, {16, 32, 32, 64}, {16, 32, 32, 32},
};

void hx_ae_sprite_size(uint8_t obsel, int large, unsigned *w, unsigned *h) {
    const uint8_t *s = SIZES[(obsel >> 5) & 7u];
    *w = large ? s[2] : s[0];
    *h = large ? s[3] : s[1];
}

void hx_ae_reset(HxAeState *st) {
    memset(st, 0, sizeof *st);
    st->rng = HX_AE_RNG_SEED;
}

static uint16_t xs16(uint16_t x) {
    x ^= (uint16_t)(x << 7);
    x ^= (uint16_t)(x >> 9);
    x ^= (uint16_t)(x << 8);
    return x;
}

static uint8_t m2(const uint8_t *mem2, uint32_t a) {
    return mem2[a & (HX_AE_MEM2_SIZE - 1u)];
}

static int16_t le16(const uint8_t *p) {
    return (int16_t)(p[0] | (p[1] << 8));
}

static uint32_t frame_ptr(const uint8_t *e) {
    return (e[4] | ((uint32_t)e[5] << 8) | ((uint32_t)e[6] << 16)) & (HX_AE_MEM2_SIZE - 1u);
}

/* floor(v / 2) of a 16-bit world coordinate: the arithmetic shift the RTL does */
static int half(int v) {
    return (int16_t)v >= 0 ? (int16_t)v / 2 : -((1 - (int16_t)v) / 2);
}

void hx_ae_load_box(const uint8_t *table, const uint8_t *mem2, uint8_t opts, unsigned i,
                    HxAeBox *b) {
    const uint8_t *e  = table + HX_AE_SLOT_BYTES * i;
    const uint32_t fp = frame_ptr(e);
    const unsigned src_stride = m2(mem2, fp + 2) & 15u;

    b->active   = (e[7] & HX_AE_F_ACTIVE) != 0;
    b->layer    = e[8] & 7u;
    b->cmask    = (opts & HX_AE_OPT_NO_COLLIDE) ? 0 : e[9];
    b->w        = m2(mem2, fp);
    b->h        = m2(mem2, fp + 1);
    b->x        = (int16_t)(le16(e)     + (int8_t)m2(mem2, fp + 3));
    b->y        = (int16_t)(le16(e + 2) + (int8_t)m2(mem2, fp + 4));
    b->stride   = (b->w + 7u) / 8u;
    b->box_only = (src_stride == 0);
    b->coarse   = (opts & HX_AE_OPT_COARSE) != 0;
    if (b->coarse) b->x = half(b->x), b->y = half(b->y);
    /* An inactive slot's pointer can aim at anything, so its "descriptor"
       is never read further. An active one must be valid (w, h 1-64); if it
       isn't, the result is undefined but the copy stays inside rows[]. */
    if (!b->active) return;
    if (b->w > 64u) b->w = 64u, b->stride = 8u;
    if (b->h > 64u) b->h = 64u;
    if (b->box_only) {
        memset(b->rows, 0xFF, sizeof b->rows);
        return;
    }
    for (unsigned r = 0; r < b->h && r < 64u; ++r)
        for (unsigned k = 0; k < b->stride && k < 8u; ++k)
            b->rows[r * b->stride + k] = m2(mem2, fp + 8u + r * src_stride + k);
}

/* ---- collision by definition ---------------------------------------------- */

static int hit_cmp(const void *pa, const void *pb) {
    const HxAeHit *a = pa, *b = pb;
    if (a->cy != b->cy) return a->cy < b->cy ? -1 : 1;
    if (a->a  != b->a)  return a->a  < b->a  ? -1 : 1;
    if (a->b  != b->b)  return a->b  < b->b  ? -1 : 1;
    return 0;
}

void hx_ae_collide_pairwise(const uint8_t *table, const uint8_t *mem2, uint8_t opts,
                            HxAeHits *out) {
    static HxAeBox bx[HX_AE_SLOTS];
    const int sc = (opts & HX_AE_OPT_COARSE) ? 2 : 1;   /* cells back to pixels */
    for (unsigned i = 0; i < HX_AE_SLOTS; ++i) hx_ae_load_box(table, mem2, opts, i, &bx[i]);
    out->n = 0;
    memset(out->touched, 0, sizeof out->touched);

    for (unsigned i = 0; i < HX_AE_SLOTS; ++i) {
        if (!bx[i].active) continue;
        for (unsigned j = i + 1; j < HX_AE_SLOTS; ++j) {
            if (!bx[j].active) continue;
            if (!((bx[i].cmask >> bx[j].layer) & 1u)) continue;
            if (!((bx[j].cmask >> bx[i].layer) & 1u)) continue;
            const Hx421Mask ma = { (uint8_t)bx[i].w, (uint8_t)bx[i].h, (uint8_t)bx[i].stride, bx[i].rows };
            const Hx421Mask mb = { (uint8_t)bx[j].w, (uint8_t)bx[j].h, (uint8_t)bx[j].stride, bx[j].rows };
            Hx421MaskHit h;
            if (!hx421_mask_overlap(&ma, bx[i].x, bx[i].y, &mb, bx[j].x, bx[j].y,
                                    HX421_SCAN_TOPLEFT, &h))
                continue;
            HxAeHit *o = &out->hit[out->n++];
            o->a = (uint8_t)i;
            o->b = (uint8_t)j;
            o->cx = (int16_t)(h.x * sc);
            o->cy = (int16_t)(h.y * sc);
            out->touched[i] |= (uint8_t)(1u << bx[j].layer);
            out->touched[j] |= (uint8_t)(1u << bx[i].layer);
        }
    }
    qsort(out->hit, out->n, sizeof out->hit[0], hit_cmp);
}

/* ---- draw ----------------------------------------------------------------- */

typedef struct {
    int      eligible, pinned, locked, large;
    int      spr_x, spr_y, key;
    unsigned w, h, dgroup, fgroup, slivers;
    uint8_t  oam2, oam3;
} Draw;

/* Does the sprite cover screen row L? Same wrap as the PPU's range check. */
static int covers(const Draw *d, unsigned L) {
    return (unsigned)(((int)L - d->spr_y) & 255) < d->h;
}

/* d comes before e (further in front)? */
static int before(const Draw *d, unsigned di, const Draw *e, unsigned ei) {
    if (d->dgroup != e->dgroup) return d->dgroup > e->dgroup;
    if (d->key    != e->key)    return d->key > e->key;
    return di < ei;
}

static void add_lines(const Draw *d, uint16_t *spr, uint16_t *sliv, int sign) {
    for (unsigned r = 0; r < d->h; ++r) {
        const unsigned L = (unsigned)(d->spr_y + (int)r) & 255u;
        if (L >= HX_AE_LINES) continue;
        spr[L]  = (uint16_t)(spr[L]  + sign);
        sliv[L] = (uint16_t)(sliv[L] + sign * (int)d->slivers);
    }
}

void hx_ae_run(const uint8_t *table, const uint8_t *mem2, const HxAeRegs *regs,
               HxAeState *st, uint8_t oam[HX_AE_OAM_BYTES],
               uint8_t res[HX_AE_RES_BYTES], HxAeDebug *dbg) {
    static Draw d[HX_AE_SLOTS];
    static HxAeHits hits;
    uint8_t  order[HX_AE_SLOTS];
    unsigned n = 0;
    uint16_t spr[HX_AE_LINES] = {0}, sliv[HX_AE_LINES] = {0};
    uint8_t  kept[HX_AE_SLOTS];
    uint8_t  gpinned[64] = {0};
    uint8_t  status = 0;
    const unsigned mode = regs->opts & HX_AE_OPT_MODE;
    const int shuffle = (mode == HX_AE_OPT_SHUFFLE);
    const int direct  = (mode & HX_AE_OPT_DIRECT) != 0;

    st->frame++;

    /* 1. which slots are drawn, where, and their keys */
    for (unsigned i = 0; i < HX_AE_SLOTS; ++i) {
        const uint8_t *e = table + HX_AE_SLOT_BYTES * i;
        Draw *a = &d[i];
        memset(a, 0, sizeof *a);
        st->rng = xs16(st->rng);                /* every slot, every mode */
        if (!(e[7] & HX_AE_F_ACTIVE) || (e[7] & HX_AE_F_HIDDEN)) continue;

        const uint32_t fp    = frame_ptr(e);
        const int      fixed = (e[7] & HX_AE_F_FIXED) != 0;
        const int16_t  gx    = (int16_t)(le16(e)     - (fixed ? 0 : regs->cam_x));
        const int16_t  gy    = (int16_t)(le16(e + 2) - (fixed ? 0 : regs->cam_y));
        a->large  = e[14] & HX_AE_B14_LARGE;
        hx_ae_sprite_size(regs->obsel, a->large, &a->w, &a->h);
        a->spr_x  = (int16_t)(gx + (int8_t)m2(mem2, fp + 5));
        a->spr_y  = (int16_t)(gy - le16(e + 10) + (int8_t)m2(mem2, fp + 6));
        if (!(a->spr_x > -(int)a->w && a->spr_x < 256 && a->spr_y > -(int)a->h && a->spr_y < (int)HX_AE_LINES))
            continue;

        a->eligible = 1;
        a->key      = shuffle ? (int)st->rng : gy;
        a->locked   = direct || (e[7] & HX_AE_F_LOCKED) != 0;
        a->dgroup   = e[7] & HX_AE_F_DGROUP;
        a->pinned   = (e[7] & HX_AE_F_PINNED) != 0;
        a->fgroup   = HX_AE_FGROUP(e[14]);
        a->oam2     = e[12];
        a->oam3     = e[13];
        if (regs->opts & HX_AE_OPT_ONSCREEN_SLIVERS) {
            for (unsigned c = 0; c < a->w / 8u; ++c) {
                const int x0 = a->spr_x + 8 * (int)c;
                if (x0 + 8 > 0 && x0 < 256) a->slivers++;
            }
        } else {
            a->slivers = a->w / 8u;
        }
        if (a->pinned && a->fgroup) gpinned[a->fgroup] = 1;

        /* 2. sort: insert after everything that goes in front of it */
        unsigned p = n;
        while (p > 0 && before(a, i, &d[order[p - 1]], order[p - 1])) {
            order[p] = order[p - 1];
            --p;
        }
        order[p] = (uint8_t)i;
        ++n;
    }

    /* 3. count lines */
    for (unsigned p = 0; p < n; ++p) add_lines(&d[order[p]], spr, sliv, +1);
    if (dbg) {
        memcpy(dbg->spr0, spr, sizeof spr);
        memcpy(dbg->sliv0, sliv, sizeof sliv);
    }

    /* 4. leave out */
    for (unsigned i = 0; i < HX_AE_SLOTS; ++i) kept[i] = (uint8_t)d[i].eligible;
    for (unsigned L = 0; L < HX_AE_LINES && !direct; ++L) {
        while (spr[L] > HX_AE_LINE_SPRITES || sliv[L] > HX_AE_LINE_SLIVERS) {
            int best = -1;
            unsigned bval = 0;
            for (unsigned p = 0; p < n; ++p) {
                const unsigned i = order[p];
                if (!kept[i] || !covers(&d[i], L)) continue;
                if (d[i].pinned || (d[i].fgroup && gpinned[d[i].fgroup])) continue;
                const unsigned vi = shuffle ? (unsigned)d[i].key : (uint16_t)(st->drops - st->stamp[i]);
                if (best < 0 || vi >= bval) {                       /* ties: further back */
                    best = (int)i;
                    bval = vi;
                }
            }
            if (best < 0) {
                status |= HX_AE_ST_PINNED_OVER;
                break;
            }
            for (unsigned k = 0; k < HX_AE_SLOTS; ++k) {
                if (!kept[k]) continue;
                if (k != (unsigned)best && !(d[best].fgroup && d[k].fgroup == d[best].fgroup)) continue;
                kept[k] = 0;
                st->stamp[k] = st->drops++;
                add_lines(&d[k], spr, sliv, -1);
            }
        }
    }

    /* stamps: new actors count as just left out; nothing falls 32768 behind */
    for (unsigned i = 0; i < HX_AE_SLOTS; ++i) {
        if (!(table[HX_AE_SLOT_BYTES * i + 7] & HX_AE_F_ACTIVE)) st->stamp[i] = st->drops;
        else if ((uint16_t)(st->drops - st->stamp[i]) > 32768u) st->stamp[i] = (uint16_t)(st->drops - 32768u);
    }

    /* 5. OAM */
    memset(oam, 0, HX_AE_OAM_BYTES);
    unsigned p = 0;
    for (unsigned pos = 0; pos < HX_AE_SLOTS; ++pos) {
        const Draw *a;
        if (kept[pos] && d[pos].locked) {
            a = &d[pos];                        /* a locked actor keeps its slot's entry */
        } else {
            while (p < n && (!kept[order[p]] || d[order[p]].locked)) ++p;
            if (p == n) {
                oam[4u * pos + 1] = (uint8_t)HX_AE_HIDE_Y;
                continue;
            }
            a = &d[order[p++]];
        }
        uint8_t *o = oam + 4u * pos;
        o[0] = (uint8_t)(a->spr_x & 0xFF);
        o[1] = (uint8_t)((a->spr_y - 1) & 0xFF);
        o[2] = a->oam2;
        o[3] = a->oam3;
        oam[512u + pos / 4u] |= (uint8_t)(((((unsigned)a->spr_x >> 8) & 1u) | ((unsigned)a->large << 1))
                                          << (2u * (pos % 4u)));
    }
    unsigned drawn = 0;
    for (unsigned i = 0; i < HX_AE_SLOTS; ++i) drawn += kept[i];

    /* collisions */
    hx_ae_collide_pairwise(table, mem2, regs->opts, &hits);
    const unsigned nc = hits.n < HX_AE_MAX_CONTACTS ? hits.n : HX_AE_MAX_CONTACTS;
    if (hits.n > HX_AE_MAX_CONTACTS) status |= HX_AE_ST_OVERFLOW;

    memset(res, 0, HX_AE_RES_BYTES);
    res[HX_AE_RES_FRAME]     = (uint8_t)(st->frame & 0xFF);
    res[HX_AE_RES_FRAME + 1] = (uint8_t)(st->frame >> 8);
    res[HX_AE_RES_COUNT]     = (uint8_t)(nc & 0xFF);
    res[HX_AE_RES_COUNT + 1] = (uint8_t)(nc >> 8);
    res[HX_AE_RES_STATUS]    = status;
    res[HX_AE_RES_DRAWN]     = (uint8_t)drawn;
    memcpy(res + HX_AE_RES_TOUCHED, hits.touched, HX_AE_SLOTS);
    for (unsigned k = 0; k < nc; ++k) {
        uint8_t *r = res + HX_AE_RES_CONTACTS + 6u * k;
        r[0] = hits.hit[k].a;
        r[1] = hits.hit[k].b;
        r[2] = (uint8_t)((uint16_t)hits.hit[k].cx & 0xFF);
        r[3] = (uint8_t)((uint16_t)hits.hit[k].cx >> 8);
        r[4] = (uint8_t)((uint16_t)hits.hit[k].cy & 0xFF);
        r[5] = (uint8_t)((uint16_t)hits.hit[k].cy >> 8);
    }

    if (dbg) {
        for (unsigned i = 0; i < HX_AE_SLOTS; ++i) {
            dbg->eligible[i] = (uint8_t)d[i].eligible;
            dbg->drawn[i]    = kept[i];
        }
        memcpy(dbg->order, order, n);
        dbg->n_order = n;
        memcpy(dbg->spr, spr, sizeof spr);
        memcpy(dbg->sliv, sliv, sizeof sliv);
    }
}
