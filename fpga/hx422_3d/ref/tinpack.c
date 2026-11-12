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
 *    triangle: 2: how it is given. 0: its three corners a, b, c (the bits nv - 1 takes each); 1, 2, 3: one corner
 *             n, the other two the triangle before's: (c, b, n), (a, c, n), (b, a, n) (the edge they share, turned:
 *             the winding stands). The triangles are put in such an order, a group at a time (a group's first is
 *             0), and a triangle's corners turned round to fit: the same triangle. Then, if the palette has more
 *             than one entry: 1 the entry of the one before (a group's first: entry 0), else 0 and the entry
 *             (the bits np - 1 takes)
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
#define PK_SLOTP 3                                        /* its pines' blob: a place more in the tile's entry (their box is the tile's, a pine taller;
                                                             their level 2 bits of the tile's level byte). A pass walks the table: shorter is fewer reads */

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
typedef struct { int a, b, c, pal, blk, code, src, rot; } pkt;   /* (code: how it is given; src, rot: which it was, turned by how much) */
static long pk_chain[2];                                  /* (the triangles given whole, by one corner) */
static double pk_ex, pk_eh, pk_em;                        /* (what the quantizing moved most: x or z, h, hm) */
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
            { double e = fmax(fabs(v->x - X0 - q.x / (double)PK_Q), fabs(v->z - Z0 - q.z / (double)PK_Q)); if (e > pk_ex) pk_ex = e; e = fabs(v->h - q.h / 4.0); if (e > pk_eh) pk_eh = e; }
            q.g = pk_cl(v->g, 0, 15, NULL); q.sd = pk_cl(v->sd * 15, 0, 15, NULL); q.fo = pk_cl(v->fo * 15, 0, 15, NULL); q.ht = pk_cl(v->ht * 15, 0, 15, NULL);
            if (D) {
                q.d = pk_cl(v->hm * 4, 0, 1023, &pk_clamped) - q.h;
                { double e = fabs(v->hm - (q.h + q.d) / 4.0); if (e > pk_em) pk_em = e; }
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
            tr[nt].a = lm[t->a]; tr[nt].b = lm[t->b]; tr[nt].c = lm[t->c]; tr[nt].blk = grouped ? bi : 0; tr[nt].src = nt;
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
    {   /* the order: a group at a time, each next one a triangle across an edge of the one before, where there is one */
        static pkt *ot; static int *used, *newi; static int ocap;
        int g0, g1, no = 0;
        if (nt + 8 > ocap) { ocap = nt + 4096; ot = realloc(ot, sizeof *ot * ocap); used = realloc(used, sizeof *used * ocap); newi = realloc(newi, sizeof *newi * ocap); }
        for (i = 0; i < nt; i++) used[i] = 0;
        for (g0 = 0; g0 < nt; g0 = g1) {
            int cur = -1, left;
            for (g1 = g0; g1 < nt && tr[g1].blk == tr[g0].blk; g1++) ;
            left = g1 - g0;
            while (left) {
                int j = -1, code = 0, r = 0, q;
                if (cur >= 0) {
                    const pkt *p = &ot[cur];
                    int ex[3] = { p->c, p->a, p->b }, ey[3] = { p->b, p->c, p->a };   /* (the edges turned: codes 1, 2, 3) */
                    for (code = 1; code <= 3 && j < 0; code++)
                        for (k = g0; k < g1 && j < 0; k++) {
                            int v[3] = { tr[k].a, tr[k].b, tr[k].c };
                            if (used[k]) continue;
                            for (q = 0; q < 3; q++) if (v[q] == ex[code - 1] && v[(q + 1) % 3] == ey[code - 1]) { j = k; r = q; break; }
                        }
                    code = j < 0 ? 0 : code - 1;
                }
                if (j < 0) { for (j = g0; used[j]; j++) ; code = 0; r = 0; }
                {
                    int v[3] = { tr[j].a, tr[j].b, tr[j].c };
                    ot[no] = tr[j]; ot[no].a = v[r]; ot[no].b = v[(r + 1) % 3]; ot[no].c = v[(r + 2) % 3]; ot[no].code = code; ot[no].rot = r;
                }
                used[j] = 1; newi[j] = no; cur = no; no++; left--;
            }
        }
        for (i = 0; i < ns; i++) {                       /* the specials: where their triangles went, their corners turned with them */
            int j = newi[sp[i].tri], r = ot[j].rot, f[3] = { sp[i].fv[0], sp[i].fv[1], sp[i].fv[2] }, c = sp[i].cs;
            sp[i].tri = j;
            sp[i].fv[0] = f[r]; sp[i].fv[1] = f[(r + 1) % 3]; sp[i].fv[2] = f[(r + 2) % 3];
            sp[i].cs = (c >> r & 1) | (c >> ((r + 1) % 3) & 1) << 1 | (c >> ((r + 2) % 3) & 1) << 2;
        }
        for (i = 0; i < nt; i++) {
            int first = !i || ot[i].blk != ot[i - 1].blk, prev = first ? 0 : ot[i - 1].pal;
            pk_put(o, ot[i].code, 2);
            if (ot[i].code) pk_put(o, ot[i].c, ib); else { pk_put(o, ot[i].a, ib); pk_put(o, ot[i].b, ib); pk_put(o, ot[i].c, ib); }
            pk_chain[ot[i].code != 0]++;
            if (pb) { pk_put(o, ot[i].pal == prev, 1); if (ot[i].pal != prev) pk_put(o, ot[i].pal, pb); }
        }
    }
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
    {
        int g = 0, gend = bnt[0];
        for (i = 0; i < nt; i++) {
            int first, code = (int)pk_get(p, &n, 2);
            while (i >= gend && g + 1 < TIN_NB * TIN_NB) gend += bnt[++g];
            first = !i || i == gend - bnt[g];
            if (!code) { tr[i].a = (int)pk_get(p, &n, ib); tr[i].b = (int)pk_get(p, &n, ib); tr[i].c = (int)pk_get(p, &n, ib); }
            else {
                const pkt *v = &tr[i - 1];
                tr[i].a = code == 1 ? v->c : code == 2 ? v->a : v->b; tr[i].b = code == 1 ? v->b : code == 2 ? v->c : v->a;
                tr[i].c = (int)pk_get(p, &n, ib);
            }
            tr[i].pal = 0;
            if (pb) { if (pk_get(p, &n, 1)) tr[i].pal = first ? 0 : tr[i - 1].pal; else tr[i].pal = (int)pk_get(p, &n, pb); }
        }
    }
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

/* what packing changed: the original's triangles against the unpacked one's, as sets (the order and the corners'
   turn are the packer's), a block's at a time where they are grouped: each one's corners in 16ths and quarters, its
   material, light and extras must be found once */
typedef struct { int k[20]; } pkkey;
static long pk_dif, pk_segdif;
static int pk_keycmp(const void *a, const void *b) { return memcmp(a, b, sizeof(pkkey)); }
static void pk_key(pkkey *K, const tinblk *B, const tintri *t) {
    const tinv *v[3] = { &B->v[t->a], &B->v[t->b], &B->v[t->c] };
    int q[3][4], i, r = 0;
    for (i = 0; i < 3; i++) { q[i][0] = (int)lrint(v[i]->x * PK_Q); q[i][1] = (int)lrint(v[i]->z * PK_Q); q[i][2] = (int)lrint(v[i]->h * 4); q[i][3] = (int)lrint(v[i]->hm * 4); }
    for (i = 1; i < 3; i++) if (memcmp(q[i], q[r], sizeof q[0]) < 0) r = i;
    memset(K, 0, sizeof *K);
    for (i = 0; i < 3; i++) {
        memcpy(&K->k[i * 4], q[(r + i) % 3], sizeof q[0]);
        if (t->fl) { K->k[12 + i] = (r + i) % 3 == 0 ? t->fv[0] : (r + i) % 3 == 1 ? t->fv[1] : t->fv[2]; K->k[15 + i] = v[(r + i) % 3]->cside > 0; }
    }
    K->k[18] = (t->m & 4095) | t->s << 12 | t->sea << 20; K->k[19] = t->dk | t->fl << 8;
}
static void tin_pack_cmp(const tintile *A, const tintile *U, int grouped) {
    static pkkey *ka, *kb; static int cap;
    int bi, k, na = 0, nb = 0, tot = 0;
    for (bi = 0; bi < TIN_NB * TIN_NB; bi++) tot += A->b[bi].nt;
    if (tot + 8 > cap) { cap = tot + 4096; ka = realloc(ka, sizeof *ka * cap); kb = realloc(kb, sizeof *kb * cap); }
    for (bi = 0; bi < TIN_NB * TIN_NB; bi++) {
        for (k = 0; k < A->b[bi].nt; k++) pk_key(&ka[na++], &A->b[bi], &A->b[bi].t[k]);
        for (k = 0; k < U->b[bi].nt; k++) pk_key(&kb[nb++], &U->b[bi], &U->b[bi].t[k]);
        if (grouped || bi == TIN_NB * TIN_NB - 1) {
            if (na != nb) pk_dif += na > nb ? na - nb : nb - na;
            else {
                qsort(ka, na, sizeof *ka, pk_keycmp); qsort(kb, nb, sizeof *kb, pk_keycmp);
                for (k = 0; k < na; k++) if (memcmp(&ka[k], &kb[k], sizeof *ka)) pk_dif++;
            }
            na = nb = 0;
        }
    }
    if (A->nseg != U->nseg) pk_segdif++;
}

static int pk_cmpl(const void *a, const void *b) { long x = *(const long *)a, y = *(const long *)b; return x < y ? -1 : x > y; }
#define PK_TL 3                                           /* the pines' levels: all of a tile's, a quarter, a sixteenth */
#define PK_NL (TIN_L + PK_TL)
static long *pk_len[PK_NL];                               /* (a blob's bytes: the mesh's levels, then the pines') */

/* ---- the pines (John, 2026-11-12: "then pack the trees") ----
   A pine is its cell's: where it stands, how tall, its turn and its rank are the cell's hashes (the core's hash
   unit); what the cart must hold is which cells have one, and a pine's ground (the cell's, 8 bits), its edge (2
   bits: the forest's outermost cells' pines are smaller, the next few keep their trunks farther) and its forest's
   height (1 bit: two kinds). Thinned with the distance, (PINE_DENSE / r)^2 of them by rank: so three levels a
   16-cell tile, as the mesh's: every pine (to 2 PINE_DENSE), those of rank under a quarter (to 4 PINE_DENSE),
   under a sixteenth (past it). A blob (none for a tile without pines):
     9   n, its pines            8   the least ground (or the first pine's)       4   the grounds' bits
     2   the heights: 0, 1 all the one kind, 2 a bit each   1   the form
     1   the grounds: 0 over the least; 1 each from the pine's before it (signed), the less
     form 1: 256 bits, a cell each (rows of 16); form 0: a pine's cell, 8 bits, before its values
     a pine: its ground, its edge 2, its height's bit if they differ
   Not here yet: the low woods (their cells are the rounded objects', by the cell), and the ground a pine stands on
   at the mesh's other levels (the model takes the drawn mesh's, sliding as it does) */
typedef struct { int cell, g, e, h; } pkpine;
static long pk_tpines[PK_TL], pk_tbytes[PK_TL], pk_tblobs[PK_TL], pk_tdif, pk_lowwood;
static int pk_tedge(int x, int z) { int d = CELL(fdist, x, z); return d <= 1 ? 0 : d <= PINE_EDGE_W ? 1 : 2; }
static long tin_pack_pines(int lev, int ti, pkbuf *o) {
    int X0 = (ti % TIN_NT) * TIN_T, Z0 = (ti / TIN_NT) * TIN_T, x, z, n = 0, gmin = 255, gmax = 0, hs = 0, gb, hm, form, i, dbits = 0, dm;
    int lim = lev == 0 ? 1024 : lev == 1 ? 256 : 64;
    pkpine p[TIN_T * TIN_T];
    long a = o->n >> 3;
    for (z = 0; z < TIN_T; z++)
        for (x = 0; x < TIN_T; x++) {
            int f = CELL(fid, X0 + x, Z0 + z);
            if (!f) continue;
            if (!FPINE(f)) { if (!lev) pk_lowwood++; continue; }
            if (pine_rank(X0 + x, Z0 + z) >= lim) continue;
            p[n].cell = z * TIN_T + x; p[n].g = CELL(hgtg, X0 + x, Z0 + z); p[n].e = pk_tedge(X0 + x, Z0 + z); p[n].h = fheight[f] > (fh_small + (int)lrint(26 * 24.0 / HS)) / 2;
            if (p[n].g < gmin) gmin = p[n].g;
            if (p[n].g > gmax) gmax = p[n].g;
            hs |= 1 << p[n].h; n++;
        }
    if (!n) return 0;
    gb = gmax > gmin ? pk_bits(gmax - gmin) : 0; hm = hs == 3 ? 2 : hs == 2 ? 1 : 0;
    for (i = 1; i < n; i++) if (pk_sbits(p[i].g - p[i - 1].g) > dbits) dbits = pk_sbits(p[i].g - p[i - 1].g);
    dm = dbits < gb;                                     /* (the grounds each from the one before: fewer bits on a slope) */
    if (dm) { gb = dbits; gmin = p[0].g; }
    form = TIN_T * TIN_T < n * 8;                        /* (the cells' bits, or 8 a pine: the less) */
    pk_put(o, n, 9); pk_put(o, gmin, 8); pk_put(o, gb, 4); pk_put(o, hm, 2); pk_put(o, form, 1); pk_put(o, dm, 1);
    if (form) { int k = 0; for (i = 0; i < TIN_T * TIN_T; i++) { int on = k < n && p[k].cell == i; pk_put(o, on, 1); k += on; } }
    for (i = 0; i < n; i++) {
        if (!form) pk_put(o, p[i].cell, 8);
        pk_put(o, (unsigned)(dm ? (i ? p[i].g - p[i - 1].g : 0) : p[i].g - gmin), gb); pk_put(o, p[i].e, 2);
        if (hm == 2) pk_put(o, p[i].h, 1);
    }
    pk_put(o, 0, (int)((8 - (o->n & 7)) & 7));
    {   /* read back: the same pines */
        const uint8_t *b = o->p + a;
        long q = 0;
        int n2 = (int)pk_get(b, &q, 9), g0 = (int)pk_get(b, &q, 8), gb2 = (int)pk_get(b, &q, 4), hm2 = (int)pk_get(b, &q, 2), f2 = (int)pk_get(b, &q, 1), dm2 = (int)pk_get(b, &q, 1), k = 0, gp = g0;
        int cells[TIN_T * TIN_T];
        if (f2) { for (i = 0; i < TIN_T * TIN_T; i++) if (pk_get(b, &q, 1)) cells[k++] = i; }
        if (n2 != n || (f2 && k != n)) pk_tdif++;
        else
            for (i = 0; i < n; i++) {
                int c = f2 ? cells[i] : (int)pk_get(b, &q, 8), g = dm2 ? (gp += pk_sget(b, &q, gb2)) : g0 + (int)pk_get(b, &q, gb2), e = (int)pk_get(b, &q, 2), h = hm2 == 2 ? (int)pk_get(b, &q, 1) : hm2;
                if (c != p[i].cell || g != p[i].g || e != p[i].e || h != p[i].h) pk_tdif++;
            }
    }
    pk_tpines[lev] += n; pk_tblobs[lev]++;
    return (o->n >> 3) - a;
}
static void tin_pack_trees(void) {
    pkbuf o = { NULL, 0, 0 };
    int lev, i;
    pk_tdif = pk_lowwood = 0;
    for (lev = 0; lev < PK_TL; lev++) {
        if (!pk_len[TIN_L + lev]) pk_len[TIN_L + lev] = malloc(sizeof(long) * TIN_NT * TIN_NT);
        pk_tpines[lev] = pk_tbytes[lev] = pk_tblobs[lev] = 0;
        for (i = 0; i < TIN_NT * TIN_NT; i++) { long b = nforest ? tin_pack_pines(lev, i, &o) : 0; pk_len[TIN_L + lev][i] = b; pk_tbytes[lev] += b; }
    }
    fprintf(stderr, "tinpack: the pines: %ld in %ld tiles, %.2f MB (%.2f B a pine); a quarter of them: %ld, %.2f MB; a sixteenth: %ld, %.2f MB; read back: %ld differ. Not packed: %ld cells of low wood\n",
            pk_tpines[0], pk_tblobs[0], pk_tbytes[0] / 1e6, pk_tpines[0] ? (double)pk_tbytes[0] / pk_tpines[0] : 0, pk_tpines[1], pk_tbytes[1] / 1e6, pk_tpines[2], pk_tbytes[2] / 1e6, pk_tdif, pk_lowwood);
    free(o.p);
}
/* ---- the window's memory: the blobs in a heap, as the stream's manager would keep them ----
   Best fit, the free blocks joined again: no moving (a moved blob would be read again from the card). What it
   needs is how far up the heap ever reaches, more than the bytes held: the gaps a blob left that nothing fits.
   (Tried: the small blobs, under 160 B, in a heap of their own from the region's other end: worse, 378-391 KB
   where one heap has 356-392 on the wandering flights) */
typedef struct { long a, n; int used; } pkblk;
static pkblk *pk_hb; static int pk_hn, pk_hcap; static long pk_htop, pk_hlive, pk_hlivemax;
static void pk_heap_reset(void) { pk_hn = 0; pk_htop = 0; pk_hlive = pk_hlivemax = 0; }
static long pk_alloc(long n) {
    int i, best = -1;
    if (pk_hn + 2 > pk_hcap) { pk_hcap = pk_hcap ? pk_hcap * 2 : 8192; pk_hb = realloc(pk_hb, sizeof *pk_hb * pk_hcap); }
    for (i = 0; i < pk_hn; i++) if (!pk_hb[i].used && pk_hb[i].n >= n && (best < 0 || pk_hb[i].n < pk_hb[best].n)) best = i;
    pk_hlive += n; if (pk_hlive > pk_hlivemax) pk_hlivemax = pk_hlive;
    if (best < 0) {                                      /* at the top (the last block, if free, grown) */
        if (pk_hn && !pk_hb[pk_hn - 1].used) { pk_hb[pk_hn - 1].n = n; pk_hb[pk_hn - 1].used = 1; }
        else { pk_hb[pk_hn].a = pk_hn ? pk_hb[pk_hn - 1].a + pk_hb[pk_hn - 1].n : 0; pk_hb[pk_hn].n = n; pk_hb[pk_hn].used = 1; pk_hn++; }
        if (pk_hb[pk_hn - 1].a + n > pk_htop) pk_htop = pk_hb[pk_hn - 1].a + n;
        return pk_hb[pk_hn - 1].a;
    }
    if (pk_hb[best].n > n) {                             /* split */
        memmove(&pk_hb[best + 2], &pk_hb[best + 1], sizeof *pk_hb * (pk_hn - best - 1)); pk_hn++;
        pk_hb[best + 1].a = pk_hb[best].a + n; pk_hb[best + 1].n = pk_hb[best].n - n; pk_hb[best + 1].used = 0;
        pk_hb[best].n = n;
    }
    pk_hb[best].used = 1;
    return pk_hb[best].a;
}
static void pk_free(long a) {
    int lo = 0, hi = pk_hn - 1, i;
    while (lo < hi) { int m = (lo + hi) / 2; if (pk_hb[m].a < a) lo = m + 1; else hi = m; }
    i = lo;
    pk_hb[i].used = 0; pk_hlive -= pk_hb[i].n;
    if (i + 1 < pk_hn && !pk_hb[i + 1].used) { pk_hb[i].n += pk_hb[i + 1].n; memmove(&pk_hb[i + 1], &pk_hb[i + 2], sizeof *pk_hb * (pk_hn - i - 2)); pk_hn--; }
    if (i > 0 && !pk_hb[i - 1].used) { pk_hb[i - 1].n += pk_hb[i].n; memmove(&pk_hb[i], &pk_hb[i + 1], sizeof *pk_hb * (pk_hn - i - 1)); pk_hn--; }
    if (pk_hn && !pk_hb[pk_hn - 1].used) pk_hn--;        /* (the top's free block: the heap ends below it) */
}

/* a flight: nf frames, the camera over (px, pz) cells, alt cells up, each. What is held: a 16-cell tile at a level
   from marg cells before it is drawn there till marg after (the levels by tin_level's rule: -tinalt, the height in
   the distance, and the reach by it); -tinbig: a large tile from marg before every tile under it is the last
   level's, the level before it under it till marg after */
static void tin_pack_stream(const char *name, int nf, const double *pxs, const double *pzs, const double *alts, int marg) {
    static int *seen[PK_NL]; static long *adr[PK_NL]; static int *held, *held2;
    int L, fr, lo[TIN_L], hi[TIN_L], bigf = TIN_TS(TIN_L - 1) / TIN_T, last = TIN_L - 1, nh = 0, farmax = 0;
    double resmax = 0, tot = 0, sec = 0, secmax = 0, frmax = 0, resL[PK_NL] = { 0 };
    long cntmax = 0, tblmax = 0;
    for (L = 0; L < PK_NL; L++) {
        int i;
        if (!seen[L]) { seen[L] = malloc(sizeof(int) * TIN_NT * TIN_NT); adr[L] = malloc(sizeof(long) * TIN_NT * TIN_NT); }
        for (i = 0; i < TIN_NT * TIN_NT; i++) seen[L][i] = -2;
        if (L < TIN_L) { lo[L] = L ? TIN_R[L - 1] : 0; hi[L] = L < TIN_L - 1 ? TIN_R[L] : 1 << 30; }
    }
    if (!held) { held = malloc(sizeof(int) * PK_NL * TIN_NT * TIN_NT); held2 = malloc(sizeof(int) * PK_NL * TIN_NT * TIN_NT); }
    pk_heap_reset();
    for (fr = 0; fr < nf; fr++) {
        double px = pxs[fr], pz = pzs[fr], al = opt_tinalt ? alts[fr] : 0, res = 0, in = 0, rl[PK_NL] = { 0 };
        long cnt = 0, tbl = 0;
        int far_ = tin_reach(alts[fr]), n2 = 0, q;
        double RA = 2 * pine_dense_at(alts[fr]), RB = 4 * pine_dense_at(alts[fr]);   /* (the pines' levels' reaches: by the height with -tinalt) */
        int tx0 = (int)floor((px - far_ - marg) / TIN_T) - 1, tx1 = (int)floor((px + far_ + marg) / TIN_T) + 1;
        int tz0 = (int)floor((pz - far_ - marg) / TIN_T) - 1, tz1 = (int)floor((pz + far_ + marg) / TIN_T) + 1, tx, tz, i, j;
        if (far_ > farmax) farmax = far_;
        tx0 = (int)floor((double)tx0 / bigf) * bigf; tz0 = (int)floor((double)tz0 / bigf) * bigf;
        tx1 = (int)floor((double)tx1 / bigf) * bigf + bigf - 1; tz1 = (int)floor((double)tz1 / bigf) * bigf + bigf - 1;
#define PK_D(tx, tz, flat) { double d2 = fabs((tz) * TIN_T + TIN_T / 2 - pz); flat = fabs((tx) * TIN_T + TIN_T / 2 - px); if (d2 > flat) flat = d2; }
#define PK_HOLD(L, ti) { double b = (double)pk_len[L][ti] + ((L) < TIN_L ? PK_SLOT : PK_SLOTP); cnt++; tbl += (L) < TIN_L ? PK_SLOT : PK_SLOTP; res += b; rl[L] += b; \
                         if (seen[L][ti] != fr - 1) { if (fr) in += b; adr[L][ti] = pk_alloc(pk_len[L][ti]); } \
                         seen[L][ti] = fr; held2[n2++] = (L) * TIN_NT * TIN_NT + (ti); }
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
                        PK_HOLD(last, ti);
                    }
                }
                if (d >= far_ + marg) continue;
                {   /* its pines: every one, a quarter, a sixteenth, by the tile's nearest and farthest cells */
                    int ti = (tz & (TIN_NT - 1)) * TIN_NT + (tx & (TIN_NT - 1));
                    double de = hypot(tx * TIN_T + TIN_T / 2 - px, tz * TIN_T + TIN_T / 2 - pz), dn = de - TIN_T * 0.71, df = de + TIN_T * 0.71, pr = PINE_R < far_ ? PINE_R : far_;
                    if (pk_len[TIN_L][ti] && dn < RA + marg && dn < pr + marg) PK_HOLD(TIN_L, ti);
                    if (pk_len[TIN_L + 1][ti] && df > RA - marg && dn < RB + marg && dn < pr + marg) PK_HOLD(TIN_L + 1, ti);
                    if (pk_len[TIN_L + 2][ti] && df > RB - marg && dn < pr + marg) PK_HOLD(TIN_L + 2, ti);
                }
                for (L = 0; L < (bigf > 1 ? last : TIN_L); L++) {
                    int ti = (tz & (TIN_NT - 1)) * TIN_NT + (tx & (TIN_NT - 1));
                    if (e < lo[L] - marg) continue;
                    if (bigf > 1 && L == last - 1) { if (bmin >= TIN_R[last - 1] + marg) continue; }
                    else if (L < TIN_L - 1 && e >= hi[L] + marg) continue;
                    PK_HOLD(L, ti);
                }
            }
        for (q = 0; q < nh; q++) {                       /* the ones let go */
            int LL = held[q] / (TIN_NT * TIN_NT), ti = held[q] % (TIN_NT * TIN_NT);
            if (seen[LL][ti] != fr) pk_free(adr[LL][ti]);
        }
        { int *t = held; held = held2; held2 = t; nh = n2; }
        if (res > resmax) { resmax = res; for (L = 0; L < PK_NL; L++) resL[L] = rl[L]; }
        if (cnt > cntmax) cntmax = cnt;
        if (tbl > tblmax) tblmax = tbl;
        tot += in; sec += in; if (in > frmax) frmax = in;
        if (fr % 20 == 19) { if (sec > secmax) secmax = sec; sec = 0; }
    }
    fprintf(stderr, "tinpack: %-30s reach %d: held at most %3.0f KB (levels %.0f %.0f %.0f %.0f, pines %.0f; %ld blobs); the heap reached %3.0f KB + the table %2.0f = %3.0f KB; streamed %.1f KB/s, %.1f the worst second, %.1f the worst frame\n",
            name, farmax, resmax / 1024, resL[0] / 1024, resL[1] / 1024, resL[2] / 1024, resL[3] / 1024, (resL[TIN_L] + resL[TIN_L + 1] + resL[TIN_L + 2]) / 1024, cntmax, pk_htop / 1024.0, tblmax / 1024.0,
            (pk_htop + tblmax) / 1024.0, tot / 1024 / (nf / 20.0), secmax / 1024, frmax / 1024);
}
/* a straight flight; a wandering one (the heading drifting, turning back now and then, the height rising and
   falling between a0 and a1 every per frames): the heap's hard case */
static void tin_pack_line(const char *name, double x0, double z0, double dx, double dz, int nf, double alt) {
    double *x = malloc(sizeof(double) * nf * 3), *z = x + nf, *a = z + nf;
    int i;
    for (i = 0; i < nf; i++) { x[i] = x0 + dx * i; z[i] = z0 + dz * i; a[i] = alt; }
    tin_pack_stream(name, nf, x, z, a, TIN_T);
    free(x);
}
static void tin_pack_wander(const char *name, double x0, double z0, double v, int nf, double a0, double a1, int per, unsigned seed) {
    double *x = malloc(sizeof(double) * nf * 3), *z = x + nf, *a = z + nf, th = 0.3, px = x0, pz = z0, turn = 0;
    int i;
    for (i = 0; i < nf; i++) {
        seed = seed * 1664525u + 1013904223u;
        if (i % 100 == 0) turn = ((int)(seed >> 16 & 255) - 128) / 128.0 * 0.03;   /* a new turn rate every 5 s */
        if (i % 1200 == 600) th += 3.14159;              /* a turn back every minute */
        th += turn;
        px += cos(th) * v; pz += sin(th) * v;
        x[i] = px; z[i] = pz; a[i] = a0 + (a1 - a0) * (0.5 - 0.5 * cos(2 * 3.14159265 * i / per));
    }
    tin_pack_stream(name, nf, x, z, a, TIN_T);
    free(x);
}

/* after the build: every tile packed, unpacked in its place, measured */
static void tin_pack_world(void) {
    int L, i, k;
    long ndir = 0;
    pkbuf o = { NULL, 0, 0 };
    long total = 0, *off[TIN_L];
    uint8_t *hm[TIN_L];
    char nm[96];
    memset(pk_sect, 0, sizeof pk_sect); pk_clamped = pk_merged = pk_dif = pk_segdif = 0; pk_ex = pk_eh = pk_em = 0; pk_chain[0] = pk_chain[1] = 0;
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
    fprintf(stderr, "tinpack: packing changed: a corner by at most %.4f cells, %.3f units (the slide's end %.3f); %ld triangles not found as they were, %ld tiles' skirt segments; %ld values clamped, %ld triangles with two corners one point; %.0f%% of the triangles given by one corner\n",
            pk_ex, pk_eh, pk_em, pk_dif, pk_segdif, pk_clamped, pk_merged, 100.0 * pk_chain[1] / (pk_chain[0] + pk_chain[1] + 1e-9));
    tin_pack_trees();
    if (GN >= 2048) {
        static const double alts[4] = { 16, 50, 100, 150 };
        for (k = 0; k < (opt_tinalt ? 4 : 1); k++) {
            sprintf(nm, "%.0f up, boost east (z 100)", alts[k]);  tin_pack_line(nm, 0, 100, 1.5, 0, GN * 2 / 3, alts[k]);
            sprintf(nm, "%.0f up, boost east (z 612)", alts[k]);  tin_pack_line(nm, 0, 612, 1.5, 0, GN * 2 / 3, alts[k]);
            sprintf(nm, "%.0f up, boost diagonal", alts[k]);      tin_pack_line(nm, 0, 0, 1.06, 1.06, (int)(GN / 1.06), alts[k]);
        }
        tin_pack_line("16 up, walking east (z 100)", 0, 100, 0.2, 0, 4000, 16);
        tin_pack_wander("16 up, walking, wandering", 150, -20, 0.2, 12000, 16, 16, 1200, 1);
        tin_pack_wander("16 up, boost, wandering", 150, -20, 1.5, 12000, 16, 16, 1200, 2);
        if (opt_tinalt) {
            tin_pack_wander("16-150 up, boost, wandering", 150, -20, 1.5, 12000, 16, 150, 800, 3);
            tin_pack_wander("16-150 up, boost, wandering 2", 900, 700, 1.5, 12000, 16, 150, 500, 4);
            tin_pack_wander("16-60 up, boost, wandering", 150, 100, 1.5, 12000, 16, 60, 300, 5);
        }
        if (getenv("PK_AT")) {                           /* (PK_AT=x,z: wandering from there, on foot and at boost: a forest's worst) */
            double ax = 0, az = 0;
            sscanf(getenv("PK_AT"), "%lf,%lf", &ax, &az);
            tin_pack_wander("16 up, walking, from PK_AT", ax, az, 0.2, 12000, 16, 16, 1200, 6);
            tin_pack_wander("16-60 up, boost, from PK_AT", ax, az, 1.5, 6000, 16, 60, 300, 7);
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
