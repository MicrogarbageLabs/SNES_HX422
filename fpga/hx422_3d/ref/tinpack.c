/* ============================================================
 *  tinpack.c -- the mesh's tiles packed for the cart (included by tin.c; John, 2026-11-12: "build the
 *  compact-format packer in the model"). The world streams from the SD card into the SRAM a tile at a time
 *  (docs/3d-core.md, "The world's data"), so a tile at a level is one blob, whole in itself.
 *
 *  -tinpack: every tile is packed and unpacked again in place after the build, so the pictures are the packed
 *  world's; the sizes, what packing changed, and what a streamed window holds and takes are reported.
 *  -tinpackfile F: the world's file too.
 *
 *  A blob, a bit stream (LSB first), byte aligned at its end:
 *    1        big (else small: under 64 vertices and triangles, under 16 palette entries, no specials)
 *    6 | 14   nv, the tile's vertices (shared by its triangles)
 *    6 | 14   nt, its triangles
 *    4 | 8    np, its palette's entries
 *    - | 8    ns, its special triangles
 *    4        the vertices carry: G the grass's shade, W the low ground's shares, H the hot share, D the next
 *             level's values (the slide's ends: every level but the last)
 *    1        grouped: its triangles by block (levels 0-1), each block's count and box; else all one group
 *    (the widths, below, come here)
 *    grouped, a block: its triangles (the bits nt takes); if any: its box x0, x1, z0, z1 (cells in the tile)
 *             and its heights' least and most (8, 8)
 *    palette: m 12 (a material, a second, its share), s 6 (the light), sea 1, 1 + 8 a roof's shade over it
 *    widths:  the least height 10 (quarters of a unit) and the bits the heights over it take, 4; D: the bits
 *             the slides' ends take, signed: the height's 4, the shares' 3
 *    vertex:  1 on whole cells: x, z in cells; else in 16ths of a cell (in the tile); h over the least;
 *             D: hm - h; G: g 4, D: gm - g; W: sd 4, fo 4, D: sdm - sd, fom - fo (15ths); H: ht 4, D: htm - ht
 *    triangle: a, b, c (the bits nv - 1 takes), its palette entry (the bits np - 1 takes); in block order
 *    special: which triangle (the bits nt takes), fl 3, fv 3 x 8, its corners on a cliff's top side 3
 *  The tile's own least and most heights and its blob's place are the directory's (8 B a tile at a level).
 *  -tinbig: the last level's tiles are TIN_TF cells (its x, z and box fields as wide as that takes).
 *  The skirts' segments aren't stored: a triangle's edge with both ends on one side of the tile is one.
 *
 *  Not carried yet (drawn from the model's own data still): the lava's scorched fringe (a field), a river's
 *  flow, the roofs, the cliffs' lips and the falls' volume and mist, the trees.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
static int opt_tinpack = 0;
static int opt_tinalt;                                   /* (tin.c, below: the reach and the levels by the height) */
static int tin_reach(double alt);
static const char *opt_tinpackfile = NULL;
#define PK_Q 16                                           /* x, z: 16ths of a cell */
#define PK_DIR 8                                          /* a directory entry, bytes: the place 4, the length 2, hmin, hmax */
#define PK_SLOT 6                                         /* a resident tile's entry in the SRAM: its place 3, hmin, hmax, its level */

typedef struct { uint8_t *p; long n, cap; } pkbuf;        /* n: bits */
static void pk_put(pkbuf *b, unsigned v, int n) {
    int i;
    for (i = 0; i < n; i++, b->n++) {
        if ((b->n >> 3) >= b->cap) {
            long c = b->cap ? b->cap * 2 : 4096;
            b->p = realloc(b->p, c); memset(b->p + b->cap, 0, c - b->cap); b->cap = c;
        }
        if (v >> i & 1) b->p[b->n >> 3] |= (uint8_t)(1 << (b->n & 7));
    }
}
static unsigned pk_get(const uint8_t *p, long *n, int k) {
    unsigned v = 0;
    int i;
    for (i = 0; i < k; i++, (*n)++) v |= (unsigned)(p[*n >> 3] >> (*n & 7) & 1) << i;
    return v;
}
static int pk_bits(int n) { int k = 0; while (n >> k) k++; return k; }   /* the bits 0..n take */
static int pk_sbits(int v) { int k = 0; while (v < -(1 << k >> 1) || v > (1 << k >> 1) - 1) k++; return k; }   /* the bits v takes, signed (0: 0) */
static int pk_sget(const uint8_t *p, long *n, int k) { int v = (int)pk_get(p, n, k); return k && v >> (k - 1) ? v - (1 << k) : v; }
static int pk_cl(double v, int lo, int hi, long *cl) { long q = lrint(v); if (q < lo) { q = lo; if (cl) (*cl)++; } if (q > hi) { q = hi; if (cl) (*cl)++; } return (int)q; }

typedef struct { int x, z, h, d, g, gm, sd, fo, sdm, fom, ht, htm; } pkv;
typedef struct { int a, b, c, pal, blk; } pkt;
typedef struct { int tri, fl, fv[3], cs; } pks;
typedef struct { int m, s, sea, dk; } pkp;
static long pk_clamped, pk_merged, pk_sect[TIN_L][5];     /* (the sections' bits a level: the head and groups, the palette, the vertices, the triangles, the specials) */

/* tile ti of level L, appended to o: its bytes */
static long tin_pack_tile(int L, int ti, pkbuf *o) {
    const tintile *T = &tin[L][ti];
    int ts = TIN_TS(L), X0 = (ti % TIN_NTS(L)) * ts, Z0 = (ti / TIN_NTS(L)) * ts, bi, k, i, nu = 0, nt = 0, np = 0, ns = 0, tot = 0;
    int D = L < TIN_L - 1, G = 0, W = 0, H = 0, grouped = L < 2, big, cb = pk_bits(ts * PK_Q), bb = pk_bits(ts), ib, pb, tb, hlo, hhi, hb, db, sb;
    static pkv *uv; static pkt *tr; static pks *sp; static int *lm; static int cap;
    pkp pal[256];
    long n0 = o->n, n1;
    for (bi = 0; bi < TIN_NB * TIN_NB; bi++) tot += T->b[bi].nt;
    if (tot * 3 + 8 > cap) {
        cap = tot * 3 + 4096;
        uv = realloc(uv, sizeof *uv * cap); tr = realloc(tr, sizeof *tr * cap); sp = realloc(sp, sizeof *sp * cap); lm = realloc(lm, sizeof *lm * cap);
    }
    for (bi = 0; bi < TIN_NB * TIN_NB; bi++) {
        const tinblk *B = &T->b[bi];
        for (k = 0; k < B->nv; k++) {
            const tinv *v = &B->v[k];
            pkv q;
            memset(&q, 0, sizeof q);
            q.x = pk_cl((v->x - X0) * PK_Q, 0, ts * PK_Q, &pk_clamped); q.z = pk_cl((v->z - Z0) * PK_Q, 0, ts * PK_Q, &pk_clamped);
            q.h = pk_cl(v->h * 4, 0, 1023, &pk_clamped);
            q.g = pk_cl(v->g, 0, 15, NULL); q.sd = pk_cl(v->sd * 15, 0, 15, NULL); q.fo = pk_cl(v->fo * 15, 0, 15, NULL); q.ht = pk_cl(v->ht * 15, 0, 15, NULL);
            if (D) {
                q.d = pk_cl(v->hm * 4, 0, 1023, &pk_clamped) - q.h;
                q.gm = pk_cl(v->gm, 0, 15, NULL); q.sdm = pk_cl(v->sdm * 15, 0, 15, NULL); q.fom = pk_cl(v->fom * 15, 0, 15, NULL); q.htm = pk_cl(v->htm * 15, 0, 15, NULL);
            }
            for (i = 0; i < nu; i++) if (uv[i].x == q.x && uv[i].z == q.z && uv[i].h == q.h && uv[i].d == q.d) break;
            if (i == nu) uv[nu++] = q;
            lm[k] = i;
            if (q.g || q.gm) G = 1;
            if (q.sd || q.fo || q.sdm || q.fom) W = 1;
            if (q.ht || q.htm) H = 1;
        }
        for (k = 0; k < B->nt; k++) {
            const tintri *t = &B->t[k];
            int dk = t->dk;
            tr[nt].a = lm[t->a]; tr[nt].b = lm[t->b]; tr[nt].c = lm[t->c]; tr[nt].blk = bi;
            if (tr[nt].a == tr[nt].b || tr[nt].b == tr[nt].c || tr[nt].a == tr[nt].c) pk_merged++;   /* (two corners one point at 16ths: kept, no area) */
            for (i = 0; i < np; i++) if (pal[i].m == (t->m & 4095) && pal[i].s == t->s && pal[i].sea == t->sea && pal[i].dk == dk) break;
            if (i == np) {
                if (np == 256 || t->s > 63) { fprintf(stderr, "tinpack: level %d tile %d: a palette past 256, or a light past 63\n", L, ti); exit(1); }
                pal[np].m = t->m & 4095; pal[np].s = t->s; pal[np].sea = t->sea; pal[np].dk = dk; np++;
            }
            tr[nt].pal = i;
            if (t->fl) {
                sp[ns].tri = nt; sp[ns].fl = t->fl & 7; sp[ns].fv[0] = t->fv[0]; sp[ns].fv[1] = t->fv[1]; sp[ns].fv[2] = t->fv[2];
                sp[ns].cs = (B->v[t->a].cside > 0) | (B->v[t->b].cside > 0) << 1 | (B->v[t->c].cside > 0) << 2;
                ns++;
            }
            nt++;
        }
    }
    if (nu >= 1 << 14 || nt >= 1 << 14 || ns > 255) { fprintf(stderr, "tinpack: level %d tile %d: %d vertices, %d triangles, %d specials: past the head's fields\n", L, ti, nu, nt, ns); exit(1); }
    big = !(nu < 64 && nt < 64 && np < 16 && ns == 0);
    ib = pk_bits(nu > 1 ? nu - 1 : 1); pb = np > 1 ? pk_bits(np - 1) : 0; tb = pk_bits(nt);
    pk_put(o, big, 1);
    if (big) { pk_put(o, nu, 14); pk_put(o, nt, 14); pk_put(o, np, 8); pk_put(o, ns, 8); }
    else { pk_put(o, nu, 6); pk_put(o, nt, 6); pk_put(o, np, 4); }
    pk_put(o, G | W << 1 | H << 2 | D << 3, 4);
    pk_put(o, grouped, 1);
    hlo = 1023; hhi = 0; db = sb = 0;
    for (i = 0; i < nu; i++) {
        const pkv *q = &uv[i];
        int e;
        if (q->h < hlo) hlo = q->h;
        if (q->h > hhi) hhi = q->h;
        if (pk_sbits(q->d) > db) db = pk_sbits(q->d);
        e = pk_sbits(q->gm - q->g); if (e > sb) sb = e;
        e = pk_sbits(q->sdm - q->sd); if (e > sb) sb = e;
        e = pk_sbits(q->fom - q->fo); if (e > sb) sb = e;
        e = pk_sbits(q->htm - q->ht); if (e > sb) sb = e;
    }
    if (!nu) hlo = hhi = 0;
    hb = hhi > hlo ? pk_bits(hhi - hlo) : 0;
    pk_put(o, hlo, 10); pk_put(o, hb, 4);
    if (D) { pk_put(o, db, 4); pk_put(o, sb, 3); }
    if (grouped)
        for (bi = 0; bi < TIN_NB * TIN_NB; bi++) {
            const tinblk *B = &T->b[bi];
            pk_put(o, B->nt, tb);
            if (!B->nt) continue;
            pk_put(o, pk_cl(floor(B->x0) - X0, 0, ts, &pk_clamped), bb); pk_put(o, pk_cl(ceil(B->x1) - X0, 0, ts, &pk_clamped), bb);
            pk_put(o, pk_cl(floor(B->z0) - Z0, 0, ts, &pk_clamped), bb); pk_put(o, pk_cl(ceil(B->z1) - Z0, 0, ts, &pk_clamped), bb);
            pk_put(o, B->hmin, 8); pk_put(o, B->hmax, 8);
        }
    n1 = o->n; pk_sect[L][0] += n1 - n0; n0 = n1;
    for (i = 0; i < np; i++) {
        pk_put(o, pal[i].m, 12); pk_put(o, pal[i].s, 6); pk_put(o, pal[i].sea, 1); pk_put(o, pal[i].dk != 255, 1);
        if (pal[i].dk != 255) pk_put(o, pal[i].dk, 8);
    }
    n1 = o->n; pk_sect[L][1] += n1 - n0; n0 = n1;
    for (i = 0; i < nu; i++) {
        const pkv *q = &uv[i];
        int whole = !(q->x % PK_Q) && !(q->z % PK_Q);
        pk_put(o, whole, 1);
        if (whole) { pk_put(o, q->x / PK_Q, bb); pk_put(o, q->z / PK_Q, bb); } else { pk_put(o, q->x, cb); pk_put(o, q->z, cb); }
        pk_put(o, q->h - hlo, hb);
        if (D) pk_put(o, (unsigned)q->d, db);
        if (G) { pk_put(o, q->g, 4); if (D) pk_put(o, (unsigned)(q->gm - q->g), sb); }
        if (W) { pk_put(o, q->sd, 4); pk_put(o, q->fo, 4); if (D) { pk_put(o, (unsigned)(q->sdm - q->sd), sb); pk_put(o, (unsigned)(q->fom - q->fo), sb); } }
        if (H) { pk_put(o, q->ht, 4); if (D) pk_put(o, (unsigned)(q->htm - q->ht), sb); }
    }
    n1 = o->n; pk_sect[L][2] += n1 - n0; n0 = n1;
    for (i = 0; i < nt; i++) { pk_put(o, tr[i].a, ib); pk_put(o, tr[i].b, ib); pk_put(o, tr[i].c, ib); pk_put(o, tr[i].pal, pb); }
    n1 = o->n; pk_sect[L][3] += n1 - n0; n0 = n1;
    for (i = 0; i < ns; i++) { pk_put(o, sp[i].tri, tb); pk_put(o, sp[i].fl, 3); pk_put(o, sp[i].fv[0], 8); pk_put(o, sp[i].fv[1], 8); pk_put(o, sp[i].fv[2], 8); pk_put(o, sp[i].cs, 3); }
    pk_put(o, 0, (int)((8 - (o->n & 7)) & 7));
    n1 = o->n; pk_sect[L][4] += n1 - n0;
    return (o->n >> 3);
}

/* a blob into T (as tin_tile leaves one: each block its own vertices; the segments found again) */
static void tin_unpack_tile(const uint8_t *p, int L, int ti, int hmin, int hmax, tintile *T) {
    int ts = TIN_TS(L), X0 = (ti % TIN_NTS(L)) * ts, Z0 = (ti / TIN_NTS(L)) * ts, bi, k, i, q, nu, nt, np, ns = 0, fl, G, W, H, D, grouped, cb = pk_bits(ts * PK_Q), bb = pk_bits(ts), ib, pb, tb;
    int bnt[TIN_NB * TIN_NB], box[TIN_NB * TIN_NB][6], t0, hlo, hb, db = 0, sb = 0;
    long n = 0;
    tinv *uv; pkv *qv; pkt *tr; pkp pal[256]; int *lm; uint8_t *spf, (*spv)[4];
    int big = (int)pk_get(p, &n, 1);
    if (big) { nu = (int)pk_get(p, &n, 14); nt = (int)pk_get(p, &n, 14); np = (int)pk_get(p, &n, 8); ns = (int)pk_get(p, &n, 8); }
    else { nu = (int)pk_get(p, &n, 6); nt = (int)pk_get(p, &n, 6); np = (int)pk_get(p, &n, 4); }
    fl = (int)pk_get(p, &n, 4); G = fl & 1; W = fl >> 1 & 1; H = fl >> 2 & 1; D = fl >> 3 & 1;
    grouped = (int)pk_get(p, &n, 1);
    hlo = (int)pk_get(p, &n, 10); hb = (int)pk_get(p, &n, 4);
    if (D) { db = (int)pk_get(p, &n, 4); sb = (int)pk_get(p, &n, 3); }
    ib = pk_bits(nu > 1 ? nu - 1 : 1); pb = np > 1 ? pk_bits(np - 1) : 0; tb = pk_bits(nt);
    memset(bnt, 0, sizeof bnt);
    if (grouped) {
        for (bi = 0; bi < TIN_NB * TIN_NB; bi++) {
            bnt[bi] = (int)pk_get(p, &n, tb);
            if (!bnt[bi]) continue;
            for (k = 0; k < 4; k++) box[bi][k] = (int)pk_get(p, &n, bb);
            box[bi][4] = (int)pk_get(p, &n, 8); box[bi][5] = (int)pk_get(p, &n, 8);
        }
    } else { bnt[0] = nt; box[0][0] = 0; box[0][1] = ts; box[0][2] = 0; box[0][3] = ts; box[0][4] = hmin; box[0][5] = hmax; }
    for (i = 0; i < np; i++) {
        pal[i].m = (int)pk_get(p, &n, 12); pal[i].s = (int)pk_get(p, &n, 6); pal[i].sea = (int)pk_get(p, &n, 1);
        pal[i].dk = pk_get(p, &n, 1) ? (int)pk_get(p, &n, 8) : 255;
    }
    uv = calloc(nu + 1, sizeof *uv); qv = calloc(nu + 1, sizeof *qv); tr = calloc(nt + 1, sizeof *tr); lm = malloc(sizeof *lm * (nu + 1));
    spf = calloc(nt + 1, 1); spv = calloc(nt + 1, sizeof *spv);
    for (i = 0; i < nu; i++) {
        tinv *v = &uv[i];
        int d = 0, a, b2;
        if (pk_get(p, &n, 1)) { qv[i].x = (int)pk_get(p, &n, bb) * PK_Q; qv[i].z = (int)pk_get(p, &n, bb) * PK_Q; }
        else { qv[i].x = (int)pk_get(p, &n, cb); qv[i].z = (int)pk_get(p, &n, cb); }
        qv[i].h = hlo + (int)pk_get(p, &n, hb);
        v->x = X0 + qv[i].x / (float)PK_Q; v->z = Z0 + qv[i].z / (float)PK_Q; v->h = qv[i].h / 4.0f;
        if (D) d = pk_sget(p, &n, db);
        v->hm = (qv[i].h + d) / 4.0f;
        if (G) { a = (int)pk_get(p, &n, 4); v->g = (float)a; v->gm = (float)(a + (D ? pk_sget(p, &n, sb) : 0)); }
        if (W) {
            a = (int)pk_get(p, &n, 4); b2 = (int)pk_get(p, &n, 4);
            v->sd = a / 15.0f; v->fo = b2 / 15.0f;
            if (D) { a += pk_sget(p, &n, sb); b2 += pk_sget(p, &n, sb); }
            v->sdm = a / 15.0f; v->fom = b2 / 15.0f;
        }
        if (H) { a = (int)pk_get(p, &n, 4); v->ht = a / 15.0f; v->htm = (a + (D ? pk_sget(p, &n, sb) : 0)) / 15.0f; }
    }
    for (i = 0; i < nt; i++) { tr[i].a = (int)pk_get(p, &n, ib); tr[i].b = (int)pk_get(p, &n, ib); tr[i].c = (int)pk_get(p, &n, ib); tr[i].pal = pb ? (int)pk_get(p, &n, pb) : 0; }
    for (i = 0; i < ns; i++) {
        int t = (int)pk_get(p, &n, tb), cs;
        spf[t] = (uint8_t)pk_get(p, &n, 3); spv[t][0] = (uint8_t)pk_get(p, &n, 8); spv[t][1] = (uint8_t)pk_get(p, &n, 8); spv[t][2] = (uint8_t)pk_get(p, &n, 8);
        cs = (int)pk_get(p, &n, 3);
        if (cs & 1) uv[tr[t].a].cside = 1;
        if (cs & 2) uv[tr[t].b].cside = 1;
        if (cs & 4) uv[tr[t].c].cside = 1;
    }
    T->hmin = (uint8_t)hmin; T->hmax = (uint8_t)hmax;
    T->nseg = 0; T->seg = malloc(sizeof *T->seg * (nt * 3 + 1));
    t0 = 0;
    for (bi = 0; bi < TIN_NB * TIN_NB; bi++) {
        tinblk *B = &T->b[bi];
        int nv = 0;
        for (i = 0; i < nu; i++) lm[i] = -1;
        for (k = t0; k < t0 + bnt[bi]; k++) { if (lm[tr[k].a] < 0) lm[tr[k].a] = nv++; if (lm[tr[k].b] < 0) lm[tr[k].b] = nv++; if (lm[tr[k].c] < 0) lm[tr[k].c] = nv++; }
        B->nv = nv; B->nt = bnt[bi];
        B->v = malloc(sizeof *B->v * (nv ? nv : 1)); B->t = malloc(sizeof *B->t * (B->nt ? B->nt : 1));
        for (i = 0; i < nu; i++) if (lm[i] >= 0) B->v[lm[i]] = uv[i];
        if (B->nt) { B->x0 = (float)(X0 + box[bi][0]); B->x1 = (float)(X0 + box[bi][1]); B->z0 = (float)(Z0 + box[bi][2]); B->z1 = (float)(Z0 + box[bi][3]); B->hmin = (uint8_t)box[bi][4]; B->hmax = (uint8_t)box[bi][5]; }
        else { B->x0 = B->z0 = 1e9f; B->x1 = B->z1 = -1e9f; B->hmin = 255; B->hmax = 0; }
        for (k = t0; k < t0 + bnt[bi]; k++) {
            tintri *t = &B->t[k - t0];
            const pkp *pp = &pal[tr[k].pal];
            int e[3][2] = { { tr[k].a, tr[k].b }, { tr[k].b, tr[k].c }, { tr[k].c, tr[k].a } };
            memset(t, 0, sizeof *t);
            t->a = (uint16_t)lm[tr[k].a]; t->b = (uint16_t)lm[tr[k].b]; t->c = (uint16_t)lm[tr[k].c];
            t->m = (uint16_t)pp->m; t->s = (uint8_t)pp->s; t->sea = (uint8_t)pp->sea; t->dk = (uint8_t)pp->dk;
            t->mc[0] = t->mc[1] = t->mc[2] = (uint8_t)(pp->m & 15);
            t->fl = spf[k]; t->fv[0] = spv[k][0]; t->fv[1] = spv[k][1]; t->fv[2] = spv[k][2];
            for (q = 0; q < 3; q++) {                    /* a skirt's segment: an edge along a side of the tile */
                const pkv *a = &qv[e[q][0]], *b = &qv[e[q][1]];
                int side = a->z == 0 && b->z == 0 ? 0 : a->z == ts * PK_Q && b->z == ts * PK_Q ? 1 : a->x == 0 && b->x == 0 ? 2 : a->x == ts * PK_Q && b->x == ts * PK_Q ? 3 : -1;
                tinseg *g;
                if (side < 0 || e[q][0] == e[q][1]) continue;
                g = &T->seg[T->nseg++];
                g->a = uv[e[q][0]]; g->b = uv[e[q][1]]; g->m = t->m; g->s = t->s; g->sea = t->sea; g->side = (uint8_t)side;
            }
        }
        t0 += bnt[bi];
    }
    free(uv); free(qv); free(tr); free(lm); free(spf); free(spv);
}

/* what packing changed: the original's triangles against the unpacked one's, in order */
static double pk_ex, pk_eh, pk_em, pk_esh;
static long pk_dif, pk_segdif;
static void tin_pack_cmp(const tintile *A, const tintile *U, int grouped) {
    int bi, k, q, ub = 0, uk = 0;
    for (bi = 0; bi < TIN_NB * TIN_NB; bi++)
        for (k = 0; k < A->b[bi].nt; k++) {
            const tinblk *B = &A->b[bi], *C;
            const tintri *t = &B->t[k], *u;
            while (uk >= U->b[ub].nt) { ub++; uk = 0; }
            C = &U->b[ub]; u = &C->t[uk++];
            if (grouped && ub != bi) pk_dif++;
            if ((t->m & 4095) != u->m || t->s != u->s || t->sea != u->sea || t->dk != u->dk || t->fl != u->fl || (t->fl && memcmp(t->fv, u->fv, 3))) pk_dif++;
            for (q = 0; q < 3; q++) {
                const tinv *v = &B->v[q == 0 ? t->a : q == 1 ? t->b : t->c], *w = &C->v[q == 0 ? u->a : q == 1 ? u->b : u->c];
                double e;
                e = fmax(fabs(v->x - w->x), fabs(v->z - w->z)); if (e > pk_ex) pk_ex = e;
                e = fabs(v->h - w->h); if (e > pk_eh) pk_eh = e;
                e = fabs(v->hm - w->hm); if (e > pk_em) pk_em = e;
                e = fmax(fmax(fabs(v->g - w->g) / 16, fabs(v->gm - w->gm) / 16), fmax(fmax(fabs(v->sd - w->sd), fabs(v->fo - w->fo)), fmax(fabs(v->ht - w->ht), fabs(v->htm - w->htm))));
                if (v->g <= 15 && e > pk_esh) pk_esh = e;
            }
        }
    if (A->nseg != U->nseg) pk_segdif++;
}

static int pk_cmpl(const void *a, const void *b) { long x = *(const long *)a, y = *(const long *)b; return x < y ? -1 : x > y; }
static long *pk_len[TIN_L];
/* a flight: from (x0, z0), (dx, dz) cells a frame, nf frames, the camera alt cells up. What is held: a 16-cell tile
   at a level from marg cells before it is drawn there till marg after (the levels by tin_level's rule: -tinalt, the
   height in the distance, and the reach by it); -tinbig: a large tile from marg before every tile under it is the
   last level's, the level before it under it till marg after */
static void tin_pack_stream(const char *name, double x0, double z0, double dx, double dz, int nf, double alt, int marg) {
    static int *seen[TIN_L];
    int L, fr, lo[TIN_L], hi[TIN_L], far_ = tin_reach(alt), bigf = TIN_TS(TIN_L - 1) / TIN_T, last = TIN_L - 1;
    double resmax = 0, tot = 0, sec = 0, secmax = 0, frmax = 0, resL[TIN_L] = { 0 }, al = opt_tinalt ? alt : 0;
    long cntmax = 0;
    for (L = 0; L < TIN_L; L++) {
        int i;
        if (!seen[L]) seen[L] = malloc(sizeof(int) * TIN_NT * TIN_NT);
        for (i = 0; i < TIN_NT * TIN_NT; i++) seen[L][i] = -2;
        lo[L] = L ? TIN_R[L - 1] : 0; hi[L] = L < TIN_L - 1 ? TIN_R[L] : 1 << 30;
    }
    for (fr = 0; fr < nf; fr++) {
        double px = x0 + dx * fr, pz = z0 + dz * fr, res = 0, in = 0, rl[TIN_L] = { 0 };
        long cnt = 0;
        int tx0 = (int)floor((px - far_ - marg) / TIN_T) - 1, tx1 = (int)floor((px + far_ + marg) / TIN_T) + 1;
        int tz0 = (int)floor((pz - far_ - marg) / TIN_T) - 1, tz1 = (int)floor((pz + far_ + marg) / TIN_T) + 1, tx, tz, i, j;
        tx0 = (int)floor((double)tx0 / bigf) * bigf; tz0 = (int)floor((double)tz0 / bigf) * bigf;
        tx1 = (int)floor((double)tx1 / bigf) * bigf + bigf - 1; tz1 = (int)floor((double)tz1 / bigf) * bigf + bigf - 1;
#define PK_D(tx, tz, flat) { double d2 = fabs((tz) * TIN_T + TIN_T / 2 - pz); flat = fabs((tx) * TIN_T + TIN_T / 2 - px); if (d2 > flat) flat = d2; }
        for (tz = tz0; tz <= tz1; tz++)
            for (tx = tx0; tx <= tx1; tx++) {
                double d, e, bmin = 1e9, bflat = 1e9;
                PK_D(tx, tz, d);
                e = sqrt(d * d + al * al);
                if (bigf > 1) {                          /* its large tile: the nearest of the tiles under it */
                    int bx = (int)floor((double)tx / bigf) * bigf, bz = (int)floor((double)tz / bigf) * bigf;
                    for (j = 0; j < bigf; j++)
                        for (i = 0; i < bigf; i++) { double f; PK_D(bx + i, bz + j, f); if (f < bflat) bflat = f; }
                    bmin = sqrt(bflat * bflat + al * al);
                    if (tx == bx && tz == bz && bmin >= TIN_R[last - 1] - marg && bflat < far_ + marg) {
                        int ti = TIN_TI(last, tx * TIN_T, tz * TIN_T);
                        double b = (double)pk_len[last][ti] + PK_SLOT;
                        cnt++; res += b; rl[last] += b;
                        if (seen[last][ti] != fr - 1 && fr) in += b;
                        seen[last][ti] = fr;
                    }
                }
                if (d >= far_ + marg) continue;
                for (L = 0; L < (bigf > 1 ? last : TIN_L); L++) {
                    int ti = (tz & (TIN_NT - 1)) * TIN_NT + (tx & (TIN_NT - 1));
                    double b = (double)pk_len[L][ti] + PK_SLOT;
                    if (e < lo[L] - marg) continue;
                    if (bigf > 1 && L == last - 1) { if (bmin >= TIN_R[last - 1] + marg) continue; }
                    else if (L < TIN_L - 1 && e >= hi[L] + marg) continue;
                    cnt++; res += b; rl[L] += b;
                    if (seen[L][ti] != fr - 1 && fr) in += b;
                    seen[L][ti] = fr;
                }
            }
        if (res > resmax) { resmax = res; for (L = 0; L < TIN_L; L++) resL[L] = rl[L]; }
        if (cnt > cntmax) cntmax = cnt;
        tot += in; sec += in; if (in > frmax) frmax = in;
        if (fr % 20 == 19) { if (sec > secmax) secmax = sec; sec = 0; }
    }
    fprintf(stderr, "tinpack: %-34s reach %d: held at most %4.0f KB (levels %.0f %.0f %.0f %.0f; %ld tiles); streamed %.1f KB/s, %.1f KB the worst second, %.1f KB the worst frame\n",
            name, far_, resmax / 1024, resL[0] / 1024, resL[1] / 1024, resL[2] / 1024, resL[3] / 1024, cntmax, tot / 1024 / (nf / 20.0), secmax / 1024, frmax / 1024);
}

/* after the build: every tile packed, unpacked in its place, measured */
static void tin_pack_world(void) {
    int L, i, k;
    long ndir = 0;
    pkbuf o = { NULL, 0, 0 };
    long total = 0, *off[TIN_L];
    uint8_t *hm[TIN_L];
    char nm[96];
    memset(pk_sect, 0, sizeof pk_sect); pk_clamped = pk_merged = pk_dif = pk_segdif = 0; pk_ex = pk_eh = pk_em = pk_esh = 0;
    for (L = 0; L < TIN_L; L++) {
        long sum = 0, *srt = malloc(sizeof(long) * TIN_NT * TIN_NT), nv = 0, nt = 0;
        int n = TIN_NTS(L) * TIN_NTS(L);
        ndir += n;
        if (!pk_len[L]) pk_len[L] = malloc(sizeof(long) * TIN_NT * TIN_NT);
        off[L] = malloc(sizeof(long) * n); hm[L] = malloc(2 * n);
        for (i = 0; i < n; i++) {
            tintile *T = &tin[L][i], U;
            long a = o.n >> 3, b;
            b = tin_pack_tile(L, i, &o);
            off[L][i] = a; pk_len[L][i] = b - a; hm[L][2 * i] = T->hmin; hm[L][2 * i + 1] = T->hmax;
            memset(&U, 0, sizeof U);
            tin_unpack_tile(o.p + a, L, i, T->hmin, T->hmax, &U);
            tin_pack_cmp(T, &U, L < 2);
            for (k = 0; k < TIN_NB * TIN_NB; k++) nt += T->b[k].nt;
            tin_free(T);
            *T = U;
            sum += b - a; srt[i] = b - a;
        }
        (void)nv;
        qsort(srt, n, sizeof(long), pk_cmpl);
        fprintf(stderr, "tinpack: level %d: %.2f MB, %.3f B a cell, %.2f B a triangle all told; a tile: mean %ld, median %ld, 99%% %ld, most %ld B; head %.0f%%, palette %.0f%%, vertices %.0f%%, triangles %.0f%%, specials %.0f%%\n",
                L, sum / 1e6, sum / ((double)GN * GN), nt ? (double)sum / nt : 0, sum / n, srt[n / 2], srt[n * 99 / 100], srt[n - 1],
                pk_sect[L][0] / 8.0 / sum * 100, pk_sect[L][1] / 8.0 / sum * 100, pk_sect[L][2] / 8.0 / sum * 100, pk_sect[L][3] / 8.0 / sum * 100, pk_sect[L][4] / 8.0 / sum * 100);
        total += sum;
        free(srt);
    }
    fprintf(stderr, "tinpack: the world %.2f MB in tiles, its directory %.2f MB (%d B a tile at a level)\n", total / 1e6, (double)PK_DIR * ndir / 1e6, PK_DIR);
    fprintf(stderr, "tinpack: packing changed: a corner by at most %.4f cells, %.3f units (the slide's end %.3f), a share %.3f; %ld triangles' or groups' values differ, %ld tiles' skirt segments; %ld values clamped, %ld triangles with two corners one point\n",
            pk_ex, pk_eh, pk_em, pk_esh, pk_dif, pk_segdif, pk_clamped, pk_merged);
    if (GN >= 2048) {
        static const double alts[4] = { 16, 50, 100, 150 };
        for (k = 0; k < (opt_tinalt ? 4 : 1); k++) {
            const char *w = k ? "boost" : "walking";
            double v = k ? 1.5 : 0.2;
            sprintf(nm, "%.0f up, %s east (z 100)", alts[k], w);  tin_pack_stream(nm, 0, 100, v, 0, (int)(GN * 2 / 3 * 1.5 / v > 4000 ? 4000 : GN * 2 / 3), alts[k], TIN_T);
            sprintf(nm, "%.0f up, %s east (z 612)", alts[k], w);  tin_pack_stream(nm, 0, 612, v, 0, (int)(GN * 2 / 3 * 1.5 / v > 4000 ? 4000 : GN * 2 / 3), alts[k], TIN_T);
            sprintf(nm, "%.0f up, %s diagonal", alts[k], w);      tin_pack_stream(nm, 0, 0, v * 0.707, v * 0.707, (int)(GN / 1.06 * 1.5 / v > 4000 ? 4000 : GN / 1.06), alts[k], TIN_T);
            if (!k) {
                sprintf(nm, "%.0f up, boost east (z 100)", alts[k]);  tin_pack_stream(nm, 0, 100, 1.5, 0, GN * 2 / 3, alts[k], TIN_T);
                sprintf(nm, "%.0f up, boost diagonal", alts[k]);      tin_pack_stream(nm, 0, 0, 1.06, 1.06, (int)(GN / 1.06), alts[k], TIN_T);
            }
        }
    }
    if (opt_tinpackfile) {                               /* "R3W1", the world's cells, a tile's, the levels, 16ths, the directory's entry, the last level's tile; the directory; the tiles */
        FILE *f = fopen(opt_tinpackfile, "wb");
        long base = 12 + (long)PK_DIR * ndir;
        uint8_t h[12] = { 'R', '3', 'W', '1', (uint8_t)GN, (uint8_t)(GN >> 8), (uint8_t)TIN_T, (uint8_t)TIN_L, PK_Q, PK_DIR, (uint8_t)TIN_TS(TIN_L - 1), 0 };
        if (!f) { fprintf(stderr, "tinpack: can't write %s\n", opt_tinpackfile); exit(1); }
        fwrite(h, 1, 12, f);
        for (L = 0; L < TIN_L; L++)
            for (i = 0; i < TIN_NTS(L) * TIN_NTS(L); i++) {
                long a = base + off[L][i];
                uint8_t d[PK_DIR] = { (uint8_t)a, (uint8_t)(a >> 8), (uint8_t)(a >> 16), (uint8_t)(a >> 24), (uint8_t)pk_len[L][i], (uint8_t)(pk_len[L][i] >> 8), hm[L][2 * i], hm[L][2 * i + 1] };
                if (pk_len[L][i] > 65535) { fprintf(stderr, "tinpack: a tile of %ld B: past the directory's length\n", pk_len[L][i]); exit(1); }
                fwrite(d, 1, PK_DIR, f);
            }
        fwrite(o.p, 1, o.n >> 3, f);
        fclose(f);
        fprintf(stderr, "tinpack: %s, %ld B\n", opt_tinpackfile, base + (o.n >> 3));
    }
    for (L = 0; L < TIN_L; L++) { free(off[L]); free(hm[L]); }
    free(o.p);
}
