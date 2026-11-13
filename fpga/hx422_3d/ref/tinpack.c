/* ============================================================
 *  tinpack.c -- the mesh's tiles packed for the cart (included by tin.c; John, 2026-11-12: "build the
 *  compact-format packer in the model").
 *  (docs/3d-core.md, "The world's data"). The world is always resident in PSRAM (John, 2026-11-12: up to 12 MB of
 *  it the world map's), so a tile at a level is one blob, whole in itself, found through a directory.
 *
 *  -tinpack: every tile is packed and unpacked again in place after the build, so the pictures are the packed
 *  world's; the sizes, what packing changed, and the image's room in the 12 MB are reported.
 *  -tinpackfile F: the image too (below, "the image").
 *
 *  A blob, a bit stream (LSB first), byte aligned at its end:
 *    1        big (else small: under 64 vertices and triangles, under 16 palette entries, no specials)
 *    6 | 14   nv, the tile's vertices (shared by its triangles)
 *    6 | 14   nt, its triangles
 *    4 | 8    np, its palette's entries
 *    - | 14   ns, its special triangles (a cliff's faces: hundreds in a large tile along a canyon)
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
 *             (fl 7 is the packer's: by the lava, the scorched fringe: fv the crust's share at each corner, x 16)
 *  The tile's own least and most heights and its blob's place are the directory's (5 B a tile at a level).
 *  -tinbig: the last level's tiles are TIN_TF cells (its x, z and box fields as wide as that takes).
 *  The skirts' segments aren't stored: a triangle's edge with both ends on one side of the tile is one.
 *
 *  Not carried yet (drawn from the model's own data still): the lava's scorched fringe (a field), a river's
 *  flow, the roofs, the cliffs' lips and the falls' volume and mist, the trees.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
static int opt_tinpack = 0;
static int pk_int = 0;                                    /* the tiles are the pack's: the draw's rules in whole numbers (tin.c: tin_k, tin_qhot, tin_qlow) */
static const char *opt_tinpackfile = NULL;
#define PK_Q 16                                           /* x, z: 16ths of a cell */
#define PK_DIR 5                                          /* a directory entry, bytes: the blob's place 3 (from the image's start), hmin, hmax;
                                                             its length: to the next entry's place (the blobs lie in the directory's order) */
#define PK_DIRP 3                                         /* a tile's pines': their place (their box is the tile's, a pine taller) */
#define PK_ROOM (12L << 20)                               /* the world map's PSRAM */
#define PK_ROOMMAX (14L << 20)                            /* (John, 2026-11-12: "We can go up to 14 megabytes if necessary") */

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
static long pk_flowing;                                   /* (the river's triangles given their flowing material) */
static long pk_fringe;                                    /* (the triangles given the lava's fringe) */
static long pk_clamped, pk_merged, pk_sect[TIN_L][5];     /* (the sections' bits a level: the head and groups, the palette, the vertices, the triangles, the specials) */

/* tile ti of level L, appended to o: its bytes */
static long tin_pack_tile(int L, int ti, pkbuf *o) {
    tintile *T = &tin[L][ti];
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
            tintri *t = &B->t[k];
            int dk = t->dk;
            {   /* a river's running triangle: its flowing material, said here once (tin_gather's rule: inland water over a
                   cell that runs; the draw finds the same again from the material it is given) */
                int A = t->m & 15;
                if (!t->fl && (A == 1 || A == 2)) {
                    const tinv *va = &B->v[t->a], *vb = &B->v[t->b], *vc = &B->v[t->c];
                    double cx = (va->x + vb->x + vc->x) / 3, cz = (va->z + vb->z + vc->z) / 3;
                    if (iw_at((int)floor(cx), (int)floor(cz)) && flow_runs(cx, cz, (va->h + vb->h + vc->h) / 3)) { t->m = (uint16_t)flow_mat(A); pk_flowing++; }
                }
            }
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
            } else if (tin_lfringe() && tin_lvf && (t->m & 15) > 2 && (t->m & 15) != 11 && (t->m & 15) != 13 && !t->sea) {
                /* by the lava, scorched (tin_gather's rule, from the field: here once): the crust's share at each corner, as a special,
                   fl 7, its three bytes the shares x 16 (16ths of 16ths) */
                const tinv *vf[3] = { &B->v[t->a], &B->v[t->b], &B->v[t->c] };
                double e0 = hypot(vf[0]->x - vf[1]->x, vf[0]->z - vf[1]->z), e1 = hypot(vf[1]->x - vf[2]->x, vf[1]->z - vf[2]->z), e2 = hypot(vf[2]->x - vf[0]->x, vf[2]->z - vf[0]->z);
                double el = fmax(e0, fmax(e1, e2)), fk = el > 3 ? 3 / el * 3 / el : 1;
                int w[3], any = 0, q;
                for (q = 0; q < 3; q++) {
                    double f = (tin_bil(tin_lvf, vf[q]->x, vf[q]->z) - 0.04) * 2.2 * fk;
                    w[q] = (int)lrint((f < 0 ? 0 : f > 0.85 ? 0.85 : f) * 16 * 256);
                    any |= w[q] > 128;
                }
                if (any) { sp[ns].tri = nt; sp[ns].fl = 7; for (q = 0; q < 3; q++) sp[ns].fv[q] = (int)lrint(w[q] / 16.0); sp[ns].cs = 0; ns++; pk_fringe++; }
            }
            nt++;
        }
    }
    if (nu >= 1 << 14 || nt >= 1 << 14 || ns >= 1 << 14) { fprintf(stderr, "tinpack: level %d tile %d: %d vertices, %d triangles, %d specials: past the head's fields\n", L, ti, nu, nt, ns); exit(1); }
    big = !(nu < 64 && nt < 64 && np < 16 && ns == 0);
    ib = pk_bits(nu > 1 ? nu - 1 : 1); pb = np > 1 ? pk_bits(np - 1) : 0; tb = pk_bits(nt);
    pk_put(o, big, 1);
    if (big) { pk_put(o, nu, 14); pk_put(o, nt, 14); pk_put(o, np, 8); pk_put(o, ns, 14); }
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
    if (big) { nu = (int)pk_get(p, &n, 14); nt = (int)pk_get(p, &n, 14); np = (int)pk_get(p, &n, 8); ns = (int)pk_get(p, &n, 14); }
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
            v->sd = a / 15.0f; v->fo = b2 / 15.0f; v->qsd = (int16_t)a; v->qfo = (int16_t)b2;
            if (D) { a += pk_sget(p, &n, sb); b2 += pk_sget(p, &n, sb); }
            v->sdm = a / 15.0f; v->fom = b2 / 15.0f; v->qdsd = (int16_t)(a - v->qsd); v->qdfo = (int16_t)(b2 - v->qfo);
        }
        if (H) { a = (int)pk_get(p, &n, 4); v->ht = a / 15.0f; v->qht = (int16_t)a; v->qdht = (int16_t)(D ? pk_sget(p, &n, sb) : 0); v->htm = (a + v->qdht) / 15.0f; }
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
        if (t->fl && t->fl != 7) { K->k[12 + i] = (r + i) % 3 == 0 ? t->fv[0] : (r + i) % 3 == 1 ? t->fv[1] : t->fv[2]; K->k[15 + i] = v[(r + i) % 3]->cside > 0; }
    }
    K->k[18] = (t->m & 4095) | t->s << 12 | t->sea << 20; K->k[19] = t->dk | (t->fl == 7 ? 0 : t->fl) << 8;   /* (7, the fringe, is the packer's own: the original has none) */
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
#define PK_TL 1                                           /* the pines' levels: all of a tile's (streamed, there were a quarter and a sixteenth too) */
#define PK_NL (TIN_L + PK_TL)
static long *pk_len[PK_NL];                               /* (a blob's bytes: the mesh's levels, then the pines') */

/* ---- the pines (John, 2026-11-12: "then pack the trees") ----
   A pine is its cell's: where it stands, how tall, its turn and its rank are the cell's hashes (the core's hash
   unit); what the cart must hold is which cells have one, and a pine's ground (the cell's, 8 bits), its edge (2
   bits: the forest's outermost cells' pines are smaller, the next few keep their trunks farther) and its forest's
   kind (the two pines' heights, or a low wood's little tree: those stand where the wood's field is 0.75 or more
   at the cell and the one diagonally on, and are drawn near only). Thinned with the distance, (PINE_DENSE / r)^2 of them by rank: the core reads a
   tile's pines and keeps those whose rank (the cell's hash) is under the density there (John, 2026-11-12: "drop
   the thin pine levels": resident, the two thinned copies, 0.40 MB with their directory, bought nothing but the
   reads). A blob (none for a tile without pines):
     9   n, its pines            8   the least ground (or the first pine's)       4   the grounds' bits
     2   the kinds: 0, 1, 2 all the one (a middling pine, a tall one, a low wood's tree), 3: 2 bits each   1   the form
     1   the grounds: 0 over the least; 1 each from the pine's before it (signed), the less
     form 1: 256 bits, a cell each (rows of 16); form 0: a pine's cell, 8 bits, before its values
     a pine: its ground, its edge 2, its height's bit if they differ
     then, from the next byte: the ground under the tile for its pines at levels 1, 2, 3: 25 B each, the level's
     surface at every fourth cell's corner (5 x 5, rows of 5), units (r3d_ref.c: pk_tree_ground)
   A pine's ground is level 0's surface at its cell's middle, not the cell's own height: what it stands on near.
   (The low woods' bodies: the domes, below.) Was not here: the ground a pine stands on
   at the mesh's other levels (the model takes the drawn mesh's, sliding as it does) */
typedef struct { int cell, g, e, h; } pkpine;
static long pk_tpines[PK_TL], pk_tbytes[PK_TL], pk_tblobs[PK_TL], pk_tdif, pk_lowwood;
static int pk_surf(int L, double x, double z, int fallback) {   /* level L's surface there, units (the tiles as they stand) */
    double h = tin_surf(&tin[L][TIN_TI(L, (int)floor(x < GN ? x : GN - 0.001), (int)floor(z < GN ? z : GN - 0.001))], x, z);
    long v = h < 0 ? fallback : lrint(h);
    return v < 0 ? 0 : v > 255 ? 255 : (int)v;
}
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
            if (!FPINE(f)) {                                 /* a low wood's tree (forest_mesh's rule) */
                if (lev || CELL(fv, X0 + x, Z0 + z) < 0.75 || CELL(fv, X0 + x + 1, Z0 + z + 1) < 0.75) continue;
                pk_lowwood++;
                p[n].cell = z * TIN_T + x; p[n].g = pk_surf(0, X0 + x + 0.5, Z0 + z + 0.5, CELL(hgtg, X0 + x, Z0 + z)); p[n].e = pk_tedge(X0 + x, Z0 + z); p[n].h = 2;
                if (p[n].g < gmin) gmin = p[n].g;
                if (p[n].g > gmax) gmax = p[n].g;
                hs |= 4; n++;
                continue;
            }
            if (pine_rank(X0 + x, Z0 + z) >= lim) continue;
            p[n].cell = z * TIN_T + x; p[n].g = pk_surf(0, X0 + x + 0.5, Z0 + z + 0.5, CELL(hgtg, X0 + x, Z0 + z)); p[n].e = pk_tedge(X0 + x, Z0 + z); p[n].h = fheight[f] > (fh_small + (int)lrint(26 * 24.0 / HS)) / 2;
            if (p[n].g < gmin) gmin = p[n].g;
            if (p[n].g > gmax) gmax = p[n].g;
            hs |= 1 << p[n].h; n++;
        }
    if (!n) return 0;
    gb = gmax > gmin ? pk_bits(gmax - gmin) : 0; hm = hs == 1 ? 0 : hs == 2 ? 1 : hs == 4 ? 2 : 3;
    for (i = 1; i < n; i++) if (pk_sbits(p[i].g - p[i - 1].g) > dbits) dbits = pk_sbits(p[i].g - p[i - 1].g);
    dm = dbits < gb;                                     /* (the grounds each from the one before: fewer bits on a slope) */
    if (dm) { gb = dbits; gmin = p[0].g; }
    form = TIN_T * TIN_T < n * 8;                        /* (the cells' bits, or 8 a pine: the less) */
    pk_put(o, n, 9); pk_put(o, gmin, 8); pk_put(o, gb, 4); pk_put(o, hm, 2); pk_put(o, form, 1); pk_put(o, dm, 1);
    if (form) { int k = 0; for (i = 0; i < TIN_T * TIN_T; i++) { int on = k < n && p[k].cell == i; pk_put(o, on, 1); k += on; } }
    for (i = 0; i < n; i++) {
        if (!form) pk_put(o, p[i].cell, 8);
        pk_put(o, (unsigned)(dm ? (i ? p[i].g - p[i - 1].g : 0) : p[i].g - gmin), gb); pk_put(o, p[i].e, 2);
        if (hm == 3) pk_put(o, p[i].h, 2);
    }
    pk_put(o, 0, (int)((8 - (o->n & 7)) & 7));
    if (!lev) {                                          /* the ground under the tile at levels 1, 2, 3: every fourth cell's corner */
        int L, gx, gz;
        for (L = 1; L < TIN_L; L++)
            for (gz = 0; gz <= TIN_T; gz += 4)
                for (gx = 0; gx <= TIN_T; gx += 4) pk_put(o, pk_surf(L, X0 + gx, Z0 + gz, CELL(hgtg, X0 + gx, Z0 + gz)), 8);
    }
    {   /* read back: the same pines */
        const uint8_t *b = o->p + a;
        long q = 0;
        int n2 = (int)pk_get(b, &q, 9), g0 = (int)pk_get(b, &q, 8), gb2 = (int)pk_get(b, &q, 4), hm2 = (int)pk_get(b, &q, 2), f2 = (int)pk_get(b, &q, 1), dm2 = (int)pk_get(b, &q, 1), k = 0, gp = g0;
        int cells[TIN_T * TIN_T];
        if (f2) { for (i = 0; i < TIN_T * TIN_T; i++) if (pk_get(b, &q, 1)) cells[k++] = i; }
        if (n2 != n || (f2 && k != n)) pk_tdif++;
        else
            for (i = 0; i < n; i++) {
                int c = f2 ? cells[i] : (int)pk_get(b, &q, 8), g = dm2 ? (gp += pk_sget(b, &q, gb2)) : g0 + (int)pk_get(b, &q, gb2), e = (int)pk_get(b, &q, 2), h = hm2 == 3 ? (int)pk_get(b, &q, 2) : hm2;
                if (c != p[i].cell || g != p[i].g || e != p[i].e || h != p[i].h) pk_tdif++;
            }
    }
    pk_tpines[lev] += n; pk_tblobs[lev]++;
    return (o->n >> 3) - a;
}
static pkbuf pk_pines;                                    /* the pines' blobs, tile after tile */
static long *pk_pine_off;                                 /* (where a tile's lies in them) */
static const uint8_t *pk_tgrid;                           /* pines_draw's tile: its ground's grids, its corner (cells, as walked), */
static int pk_tgx, pk_tgz, pk_tg0;                        /*   the pine's own ground */
static const uint8_t *pk_pgrid;                           /* (pk_pines_read's: where the blob's grids start) */
/* a tile's pines out of its blob: each one's cell, ground, edge, kind; how many */
static int pk_pines_read(const uint8_t *b, pkpine *p) {
    long q = 0;
    int n = (int)pk_get(b, &q, 9), g0 = (int)pk_get(b, &q, 8), gb = (int)pk_get(b, &q, 4), hm = (int)pk_get(b, &q, 2), form = (int)pk_get(b, &q, 1), dm = (int)pk_get(b, &q, 1), i, k = 0, gp = g0;
    if (form) { for (i = 0; i < TIN_T * TIN_T; i++) if (pk_get(b, &q, 1)) p[k++].cell = i; }
    for (i = 0; i < n; i++) {
        if (!form) p[i].cell = (int)pk_get(b, &q, 8);
        p[i].g = dm ? (gp += pk_sget(b, &q, gb)) : g0 + (int)pk_get(b, &q, gb);
        p[i].e = (int)pk_get(b, &q, 2);
        p[i].h = hm == 3 ? (int)pk_get(b, &q, 2) : hm;
    }
    pk_pgrid = b + ((q + 7) >> 3);
    return n;
}
/* -tinpack: the pines and the low woods' trees drawn from the blobs: the tiles the pines' reach covers, a tile's
   in its cells' order (the model's own walk is the cells' rows across the whole reach: the same trees) */
typedef struct {                                          /* a frame's numbers for the pines (r3d_ref.c: pine_frame) */
    int R16, LOOP16, D16, FR16, TREE16, TRE16, TRI16, HB16, H[3], FFL, lt[4], lc[3][8][4];
    int SC16;                                             /* -treescale: the pines past this are scaled stamps, 16ths of a cell (0: none) */
    int ST16, SB16;                                       /* the stamps' distance and its band, 16ths of a cell (0: none) */
    i64 KD, RK, RD;
} pinep_t;
static pinep_t pinep;
static void pine_frame(void);                             /* (r3d_ref.c: a pine in whole numbers) */
static void pine_q(const camera *c, int x, int z, int kind, int edge, i64 dx, i64 dz, stats *st);
static void pines_draw(const camera *c, stats *st) {
    int cx = (int)((ring_on ? ring_x : c->x) >> 8), cz = (int)((ring_on ? ring_z : c->z) >> 8), R = FOREST_LOOP;
    int tx0 = (int)floor((cx - (double)R) / TIN_T), tx1 = (int)floor((cx + (double)R) / TIN_T), tz0 = (int)floor((cz - (double)R) / TIN_T), tz1 = (int)floor((cz + (double)R) / TIN_T), tx, tz, i;
    pkpine p[TIN_T * TIN_T];
    int whole = !opt_trunkcol && !opt_pinesquare && !getenv("PK_FLOATPINES");   /* (the columns: the model's own generator still) */
    if (!(pk_pines.n >> 3)) return;
    if (whole) pine_frame();
    for (tz = tz0; tz <= tz1; tz++)
        for (tx = tx0; tx <= tx1; tx++) {
            int ti = (tz & (TIN_NT - 1)) * TIN_NT + (tx & (TIN_NT - 1)), n;
            if (!pk_len[TIN_L][ti]) continue;
            {   /* the tile's pines' box: its ground's heights (level 0's, the directory's) 24 under to the tallest tip over; and its
                   nearest cell within the reach */
                int lo = tin[0][ti].hmin - 24, hi = tin[0][ti].hmax + (int)ceil(1.5 * lrint(26 * 24.0 / HS)) + 2;
                double ddx = cx < tx * TIN_T ? tx * TIN_T - cx : cx > tx * TIN_T + TIN_T - 1 ? cx - (tx * TIN_T + TIN_T - 1) : 0, ddz = cz < tz * TIN_T ? tz * TIN_T - cz : cz > tz * TIN_T + TIN_T - 1 ? cz - (tz * TIN_T + TIN_T - 1) : 0;
                if (ddx * ddx + ddz * ddz >= (double)PINE_R * PINE_R) continue;
                st->blocks += opt_cull; st->sram += 5 * opt_cull;
                if (opt_cull && box_out(c, tx * TIN_T, tx * TIN_T + TIN_T, tz * TIN_T, tz * TIN_T + TIN_T, lo < 0 ? 0 : lo, hi > 255 ? 255 : hi)) continue;
            }
            n = pk_pines_read(pk_pines.p + pk_pine_off[ti], p);
            st->sram += pk_len[TIN_L][ti];
            for (i = 0; i < n; i++) {
                int x = tx * TIN_T + p[i].cell % TIN_T, z = tz * TIN_T + p[i].cell / TIN_T, dx = x - cx, dz = z - cz, f = CELL(fid, x, z);
                double r = sqrt((double)(dx * dx + dz * dz));
                if (!whole) {
                    if (r > FOREST_LOOP) continue;
                    if (p[i].h == 2 ? r > opt_forest_r || r >= TREE_R : r >= PINE_R) continue;   /* (a low wood's tree: near only) */
                }
                pk_tgrid = pk_pgrid; pk_tgx = tx * TIN_T; pk_tgz = tz * TIN_T; pk_tg0 = p[i].g;
                if (whole) pine_q(c, x, z, p[i].h, p[i].e, dx, dz, st); else forest_tree(c, x, z, f, r, st);
                pk_tgrid = NULL;
            }
        }
}
static void tin_pack_trees(void) {
    int i;
    if (!pk_pine_off) pk_pine_off = malloc(sizeof(long) * TIN_NT * TIN_NT);
    pk_tdif = pk_lowwood = 0;
    free(pk_pines.p); pk_pines.p = NULL; pk_pines.n = pk_pines.cap = 0;
    if (!pk_len[TIN_L]) pk_len[TIN_L] = malloc(sizeof(long) * TIN_NT * TIN_NT);
    pk_tpines[0] = pk_tbytes[0] = pk_tblobs[0] = 0;
    for (i = 0; i < TIN_NT * TIN_NT; i++) { long b; pk_pine_off[i] = pk_pines.n >> 3; b = nforest ? tin_pack_pines(0, i, &pk_pines) : 0; pk_len[TIN_L][i] = b; pk_tbytes[0] += b; }
    pk_pines_on = !getenv("PK_LIVEPROPS");
    fprintf(stderr, "tinpack: the pines: %ld in %ld tiles, %.2f MB (%.2f B a pine); read back: %ld differ; %ld of them the low woods' trees\n",
            pk_tpines[0], pk_tblobs[0], pk_tbytes[0] / 1e6, pk_tpines[0] ? (double)pk_tbytes[0] / pk_tpines[0] : 0, pk_tdif, pk_lowwood);
}

/* ---- the pieces made from a few numbers, baked to triangles (John, 2026-11-12: "continue as proposed") ----
   The cliffs' overhanging lips, the roofs (land bridges, tunnels), the falls' volume and their mist are made by
   the model each frame from a line, a width, a height. The core wants triangles: so at the pack each is made
   once (no camera's culling, the clock at 0) and its triangle() calls are caught with where their corners lie in
   the world and the state they were drawn in, filed by the 16-cell tile their middle is over. A tile's blob:
      0  n, its triangles (2)     2  the least and most height, units     4  its box: x0, x1, z0, z1, cells
                                                                             from the tile's corner (int16 each)
     12  a triangle, 48 B:
          0  the ground flag 2, the shadow 2, fine 1, sea 1, land 1, inland water 1     1  the opacity (16 solid)
          2  its kind (measuring)     3  which piece: 1 a lip, 2 a roof, 3 a fall's volume, 4 mist
          4  the flow, its speed, its way x, y (the flow patterns' state)     8  m (2)     10  s
         11  its dither pattern's offset (a curtain off a lip: 6; the mist's steps with the clock instead)
         12  a corner, 12 B: x, z from the tile's corner, 256ths of a cell (int16); the height x 256 (int24);
             its opacity; its blend share; its light (-1 none)
         48  if the piece's byte has $80: the corners sway (wv_vertex, r3d_ref.c: a fall's volume's sides), 8 B each:
             the sway x, z (256ths of a cell a unit of the wave), its height's (x 256), int16 each; its two phases
   Drawn (-tinpack: props_draw) by tile, each piece in turn as the model's calls were. The mist's dither pattern
   steps every second frame, as it did (the piece says so). The fall's volume's sides sway with the clock, by
   the corners' sways */
#define PK_PREC 48
static int pk_props_on = 0, bake_src = 0;
typedef struct { int src, flags, a, pat, kind, flow, fsp, fdx, fdy, m, s, sway; i64 x[3], z[3], h[3]; int al[3], mw[3], lt[3], dx[3], dz[3], dh[3], wa[3], wb[3]; } bktri;
#define PK_PLEN(t) (PK_PREC + ((t)->sway ? 24 : 0))
static bktri *bk; static long nbk, cbk;
static void bake_tri(const vtx *a, const vtx *b, const vtx *c, int m, int s) {
    const vtx *v[3] = { a, b, c };
    bktri *t;
    int k;
    if (nbk == cbk) { cbk = cbk ? cbk * 2 : 4096; bk = realloc(bk, sizeof *bk * cbk); }
    t = &bk[nbk++];
    t->src = bake_src; t->flags = (cur_terr & 3) | (cur_shadow & 3) << 2 | (cur_fine != 0) << 4 | (cur_sea != 0) << 5 | (cur_land != 0) << 6 | (cur_iw != 0) << 7;
    t->a = cur_a; t->pat = cur_pat; t->kind = cur_kind; t->flow = cur_flow; t->fsp = cur_fsp; t->fdx = cur_fdx; t->fdy = cur_fdy; t->m = m; t->s = s;
    t->sway = 0;
    for (k = 0; k < 3; k++) {
        t->x[k] = v[k]->wx; t->z[k] = v[k]->wz; t->h[k] = v[k]->wh; t->al[k] = v[k]->al; t->mw[k] = v[k]->mw; t->lt[k] = v[k]->lt;
        t->dx[k] = v[k]->wdx; t->dz[k] = v[k]->wdz; t->dh[k] = v[k]->wdh; t->wa[k] = v[k]->wa; t->wb[k] = v[k]->wb;
        if (t->dx[k] | t->dz[k] | t->dh[k]) t->sway = 1;
        if (t->dx[k] < -32768 || t->dx[k] > 32767 || t->dz[k] < -32768 || t->dz[k] > 32767 || t->dh[k] < -32768 || t->dh[k] > 32767) { fprintf(stderr, "tinpack: a sway past its field\n"); exit(1); }
    }
}
static pkbuf pk_props;                                    /* the baked pieces' blobs, tile after tile (bytes: n is bits) */
static long *pk_plen, *pk_poff;
static void pk_p16(pkbuf *o, long v) { pk_put(o, (unsigned)(v & 0xFFFF), 16); }
static int pk_g16(const uint8_t *p) { int v = p[0] | p[1] << 8; return v >= 32768 ? v - 65536 : v; }
static void tin_pack_props(void) {
    camera cam;
    stats st;
    int cull0 = opt_cull, anim0 = anim_t, i, k;
    long *first, *next, bad = 0, nsrc[5] = { 0 }, tiles = 0;
    memset(&cam, 0, sizeof cam); memset(&st, 0, sizeof st);
    cam.x = (i64)(GN / 2) * 256; cam.z = (i64)(GN / 2) * 256;
    nbk = 0; opt_cull = 0; anim_t = 0; bake_on = 1;
    bake_src = 1; if (ncliff) cliff_lips(&cam, &st);
    bake_src = 2; if (nroof) roofs_draw(&cam, &st);
    bake_src = 3; if (ncliff && opt_fallvol) cliff_fallvol(&cam, &st);
    bake_src = 4; if (ncliff) cliff_mist(&cam, &st);
    bake_on = 0; opt_cull = cull0; anim_t = anim0;
    cur_pat = 0; cur_a = 16;
    /* by tile: a triangle's middle's */
    first = malloc(sizeof(long) * TIN_NT * TIN_NT); next = malloc(sizeof(long) * (nbk + 1));
    for (i = 0; i < TIN_NT * TIN_NT; i++) first[i] = -1;
    for (i = (int)nbk - 1; i >= 0; i--) {
        double cx = (bk[i].x[0] + bk[i].x[1] + bk[i].x[2]) / 3.0 / 256, cz = (bk[i].z[0] + bk[i].z[1] + bk[i].z[2]) / 3.0 / 256;
        int t = ((int)floor(cz / TIN_T) & (TIN_NT - 1)) * TIN_NT + ((int)floor(cx / TIN_T) & (TIN_NT - 1));
        next[i] = first[t]; first[t] = i;
        nsrc[bk[i].src]++;
    }
    free(pk_props.p); pk_props.p = NULL; pk_props.n = pk_props.cap = 0;
    if (!pk_plen) { pk_plen = malloc(sizeof(long) * TIN_NT * TIN_NT); pk_poff = malloc(sizeof(long) * TIN_NT * TIN_NT); }
    for (i = 0; i < TIN_NT * TIN_NT; i++) {
        long a = pk_props.n >> 3, j, n = 0;
        int hmin = 255, hmax = 0, x0 = 32767, x1 = -32768, z0 = 32767, z1 = -32768;
        pk_poff[i] = a; pk_plen[i] = 0;
        if (first[i] < 0) continue;
        tiles++;
        for (j = first[i]; j >= 0; j = next[j]) {
            const bktri *t = &bk[j];
            /* (where the tile lies, by this triangle's middle: a piece across the world's seam is given past it) */
            double cx = (t->x[0] + t->x[1] + t->x[2]) / 3.0 / 256, cz = (t->z[0] + t->z[1] + t->z[2]) / 3.0 / 256;
            i64 X0 = (i64)floor(cx / TIN_T) * TIN_T * 256, Z0 = (i64)floor(cz / TIN_T) * TIN_T * 256;
            n++;
            for (k = 0; k < 3; k++) {
                i64 rx = t->x[k] - X0, rz = t->z[k] - Z0;
                int hu = (int)(t->h[k] >> 8), xc0 = (int)floor(rx / 256.0), xc1 = (int)ceil(rx / 256.0), zc0 = (int)floor(rz / 256.0), zc1 = (int)ceil(rz / 256.0);
                if (rx < -32768 || rx > 32767 || rz < -32768 || rz > 32767 || t->h[k] < -(1 << 23) || t->h[k] >= 1 << 23 || t->lt[k] < -128 || t->lt[k] > 127
                    || t->al[k] < -32768 || t->al[k] > 32767 || t->mw[k] < -32768 || t->mw[k] > 32767) { fprintf(stderr, "tinpack: a baked piece's corner past its fields\n"); exit(1); }
                if (hu < hmin) hmin = hu < 0 ? 0 : hu;
                if (hu + 1 > hmax) hmax = hu + 1 > 255 ? 255 : hu + 1;
                if (xc0 < x0) x0 = xc0;
                if (xc1 > x1) x1 = xc1;
                if (zc0 < z0) z0 = zc0;
                if (zc1 > z1) z1 = zc1;
            }
        }
        if (n > 65535) { fprintf(stderr, "tinpack: a tile's baked pieces: %ld triangles\n", n); exit(1); }
        pk_p16(&pk_props, n); pk_put(&pk_props, hmin, 8); pk_put(&pk_props, hmax, 8);
        pk_p16(&pk_props, x0); pk_p16(&pk_props, x1); pk_p16(&pk_props, z0); pk_p16(&pk_props, z1);
        for (j = first[i]; j >= 0; j = next[j]) {
            const bktri *t = &bk[j];
            double cx = (t->x[0] + t->x[1] + t->x[2]) / 3.0 / 256, cz = (t->z[0] + t->z[1] + t->z[2]) / 3.0 / 256;
            i64 X0 = (i64)floor(cx / TIN_T) * TIN_T * 256, Z0 = (i64)floor(cz / TIN_T) * TIN_T * 256;
            pk_put(&pk_props, t->flags, 8); pk_put(&pk_props, t->a, 8); pk_put(&pk_props, t->kind, 8); pk_put(&pk_props, t->src | (t->sway ? 0x80 : 0), 8);
            pk_put(&pk_props, t->flow, 8); pk_put(&pk_props, t->fsp, 8); pk_put(&pk_props, (unsigned)t->fdx & 255, 8); pk_put(&pk_props, (unsigned)t->fdy & 255, 8);
            pk_p16(&pk_props, t->m); pk_put(&pk_props, t->s, 8); pk_put(&pk_props, t->pat & 255, 8);
            for (k = 0; k < 3; k++) {
                pk_p16(&pk_props, (long)(t->x[k] - X0)); pk_p16(&pk_props, (long)(t->z[k] - Z0)); pk_put(&pk_props, (unsigned)(t->h[k] & 0xFFFFFF), 24);
                pk_p16(&pk_props, t->al[k]); pk_p16(&pk_props, t->mw[k]); pk_put(&pk_props, (unsigned)t->lt[k] & 255, 8);
            }
            if (t->sway)
                for (k = 0; k < 3; k++) { pk_p16(&pk_props, t->dx[k]); pk_p16(&pk_props, t->dz[k]); pk_p16(&pk_props, t->dh[k]); pk_put(&pk_props, t->wa[k] & 255, 8); pk_put(&pk_props, t->wb[k] & 255, 8); }
        }
        pk_plen[i] = (pk_props.n >> 3) - a;
        {   /* read back: the triangles as caught */
            const uint8_t *p = pk_props.p + a;
            long q = 12;
            if ((p[0] | p[1] << 8) != n) bad++;
            for (j = first[i]; j >= 0; q += PK_PLEN(&bk[j]), j = next[j]) {
                const bktri *t = &bk[j];
                double cx = (t->x[0] + t->x[1] + t->x[2]) / 3.0 / 256, cz = (t->z[0] + t->z[1] + t->z[2]) / 3.0 / 256;
                i64 X0 = (i64)floor(cx / TIN_T) * TIN_T * 256, Z0 = (i64)floor(cz / TIN_T) * TIN_T * 256;
                if (p[q] != t->flags || p[q + 1] != t->a || p[q + 3] != (t->src | (t->sway ? 0x80 : 0)) || (p[q + 8] | p[q + 9] << 8) != (t->m & 0xFFFF) || p[q + 10] != t->s || p[q + 11] != (t->pat & 255)) bad++;
                for (k = 0; k < 3; k++) {
                    const uint8_t *v = p + q + 12 + 12 * k;
                    int h = v[4] | v[5] << 8 | v[6] << 16;
                    if (h >= 1 << 23) h -= 1 << 24;
                    if (pk_g16(v) != t->x[k] - X0 || pk_g16(v + 2) != t->z[k] - Z0 || h != t->h[k] || pk_g16(v + 7) != t->al[k] || pk_g16(v + 9) != t->mw[k] || (int8_t)v[11] != t->lt[k]) bad++;
                    if (t->sway) { const uint8_t *w = p + q + PK_PREC + 8 * k; if (pk_g16(w) != t->dx[k] || pk_g16(w + 2) != t->dz[k] || pk_g16(w + 4) != t->dh[k] || w[6] != (t->wa[k] & 255) || w[7] != (t->wb[k] & 255)) bad++; }
                }
            }
        }
    }
    fprintf(stderr, "tinpack: the baked pieces: %ld triangles (lips %ld, roofs %ld, falls' volume %ld, mist %ld) in %ld tiles, %.0f KB; read back: %ld differ\n",
            nbk, nsrc[1], nsrc[2], nsrc[3], nsrc[4], tiles, (pk_props.n >> 3) / 1024.0, bad);
    free(first); free(next);
    pk_props_on = !getenv("PK_LIVEPROPS");              /* (PK_LIVEPROPS: a test, the pieces made each frame as before, to compare) */
}
/* -tinpack: the baked pieces drawn from their blobs: the tiles the mesh's gather went over, a piece in turn */
static void props_draw(const camera *c, stats *st, int tx0, int tx1, int tz0, int tz1) {
    int tx, tz, pass, k, terr0 = cur_terr, sh0 = cur_shadow, fine0 = cur_fine, sea0 = cur_sea, land0 = cur_land, iw0 = cur_iw, a0 = cur_a, kind0 = cur_kind;
    if (!(pk_props.n >> 3)) return;
    for (pass = 1; pass <= 4; pass++)
        for (tz = tz0; tz <= tz1; tz++)
            for (tx = tx0; tx <= tx1; tx++) {
                int ti = (tz & (TIN_NT - 1)) * TIN_NT + (tx & (TIN_NT - 1)), n, j;
                const uint8_t *p;
                if (!pk_plen[ti]) continue;
                p = pk_props.p + pk_poff[ti];
                n = p[0] | p[1] << 8;
                if (pass == 1) { st->blocks += opt_cull; st->sram += 12 * opt_cull; }
                if (opt_cull && box_out(c, tx * TIN_T + pk_g16(p + 4), tx * TIN_T + pk_g16(p + 6), tz * TIN_T + pk_g16(p + 8), tz * TIN_T + pk_g16(p + 10), p[2], p[3])) continue;
                {
                const uint8_t *r = p + 12;
                for (j = 0; j < n; j++, r += PK_PREC + (r[3] & 0x80 ? 24 : 0)) {
                    vtx v[3];
                    if ((r[3] & 0x7F) != pass) continue;
                    st->sram += PK_PREC + (r[3] & 0x80 ? 24 : 0);
                    for (k = 0; k < 3; k++) {
                        const uint8_t *q = r + 12 + 12 * k, *w = r + PK_PREC + 8 * k;
                        int h = q[4] | q[5] << 8 | q[6] << 16;
                        if (h >= 1 << 23) h -= 1 << 24;
                        if (r[3] & 0x80) v[k] = wv_vertex(c, (i64)tx * TIN_T * 256 + pk_g16(q), (i64)tz * TIN_T * 256 + pk_g16(q + 2), h, pk_g16(w), pk_g16(w + 2), pk_g16(w + 4), w[6], w[7]);
                        else v[k] = transform_q(c, (i64)tx * TIN_T * 256 + pk_g16(q), (i64)tz * TIN_T * 256 + pk_g16(q + 2), h);
                        v[k].al = pk_g16(q + 7); v[k].mw = pk_g16(q + 9); v[k].lt = (int8_t)q[11];
                    }
                    cur_terr = r[0] & 3; cur_shadow = r[0] >> 2 & 3; cur_fine = r[0] >> 4 & 1; cur_sea = r[0] >> 5 & 1; cur_land = r[0] >> 6 & 1; cur_iw = r[0] >> 7 & 1;
                    cur_a = r[1]; cur_kind = r[2]; cur_flow = r[4]; cur_fsp = r[5]; cur_fdx = (int8_t)r[6]; cur_fdy = (int8_t)r[7];
                    cur_pat = pass == 4 ? (anim_t >> 1) & 15 : r[11];
                    triangle(&v[0], &v[1], &v[2], r[8] | r[9] << 8, r[10], st);
                }
                }
            }
    cur_terr = terr0; cur_shadow = sh0; cur_fine = fine0; cur_sea = sea0; cur_land = land0; cur_iw = iw0; cur_a = a0; cur_kind = kind0;
    cur_flow = 0; cur_pat = 0;
}

/* ---- the low woods' bodies (John, 2026-11-12: "keep both. Some variety is good") ----
   A wood under 120 cells is a rounded body, its top and its rim's bands, made by the model a cell at a time
   (fobj_cell) and only near, rising as the camera comes. Resident, they are made once, whole, and drawn at any
   distance: caught as the other pieces are, but a mesh, not records: 46 K triangles would be 2.2 MB at 48 B. A
   tile's blob:
      0  nt, its triangles (2)     2  nv, its vertices (2)     4  np, its states     5  0
      6  the least and most height, units     8  its box: x0, x1, z0, z1, cells from the tile's corner (int16)
     16  a state, 8 B: the flags and the opacity (as a baked piece's bytes 0, 1), the pattern, the kind, m (2), s, 0
         a vertex, 9 B: x, z from the tile's corner, 256ths of a cell (int16); the height x 256 (int24); the
         blend's share (int16). (A dome's corners are solid, with no light of their own: the pack says if not)
         a triangle: its three vertices (1 B each if nv <= 256, else 2) and its state (1) */
static int tin_far;                                       /* (tin.c, below) */
static pkbuf pk_domes;
static long *pk_dlen, *pk_doff;
typedef struct { i64 x, z, h; int mw; } dmv;
static void tin_pack_domes(void) {
    camera cam;
    stats st;
    int cull0 = opt_cull, i, k, x, z;
    long *first, *next, bad = 0, tiles = 0, cells = 0, nvall = 0;
    memset(&cam, 0, sizeof cam); memset(&st, 0, sizeof st);
    cam.x = (i64)(GN / 2) * 256; cam.z = (i64)(GN / 2) * 256;
    nbk = 0; opt_cull = 0; bake_on = 1; bake_src = 5;
    sun_q14(cam.x, fsun);
    if (nforest)
        for (z = 0; z < GN; z++)
            for (x = 0; x < GN; x++) {
                int f = CELL(fid, x, z), fn = f ? f : fnear(x, z);
                if (!fn || FPINE(fn)) continue;
                if (CELL(fv, x, z) < 0.5 && CELL(fv, x + 1, z) < 0.5 && CELL(fv, x, z + 1) < 0.5 && CELL(fv, x + 1, z + 1) < 0.5) continue;
                cells++;
                fobj_cell(&cam, x, z, 1.0, &st);
            }
    bake_on = 0; opt_cull = cull0; cur_terr = 1; cur_shadow = 0;
    first = malloc(sizeof(long) * TIN_NT * TIN_NT); next = malloc(sizeof(long) * (nbk + 1));
    for (i = 0; i < TIN_NT * TIN_NT; i++) first[i] = -1;
    for (i = (int)nbk - 1; i >= 0; i--) {
        double cx = (bk[i].x[0] + bk[i].x[1] + bk[i].x[2]) / 3.0 / 256, cz = (bk[i].z[0] + bk[i].z[1] + bk[i].z[2]) / 3.0 / 256;
        int t = ((int)floor(cz / TIN_T) & (TIN_NT - 1)) * TIN_NT + ((int)floor(cx / TIN_T) & (TIN_NT - 1));
        next[i] = first[t]; first[t] = i;
        for (k = 0; k < 3; k++) if (bk[i].al[k] != 4096 || bk[i].lt[k] != -1 || bk[i].flow || bk[i].sway) { fprintf(stderr, "tinpack: a dome's triangle the mesh's blob doesn't carry\n"); exit(1); }
    }
    free(pk_domes.p); pk_domes.p = NULL; pk_domes.n = pk_domes.cap = 0;
    if (!pk_dlen) { pk_dlen = malloc(sizeof(long) * TIN_NT * TIN_NT); pk_doff = malloc(sizeof(long) * TIN_NT * TIN_NT); }
    for (i = 0; i < TIN_NT * TIN_NT; i++) {
        static dmv *dv; static int *ti3, dcap;
        long a = pk_domes.n >> 3, j, n = 0;
        int nv = 0, np = 0, hmin = 255, hmax = 0, x0 = 32767, x1 = -32768, z0 = 32767, z1 = -32768, q;
        int pal[256][6];
        pk_doff[i] = a; pk_dlen[i] = 0;
        if (first[i] < 0) continue;
        tiles++;
        for (j = first[i]; j >= 0; j = next[j]) n++;
        if (n * 3 + 8 > dcap) { dcap = (int)n * 3 + 4096; dv = realloc(dv, sizeof *dv * dcap); ti3 = realloc(ti3, sizeof *ti3 * dcap * 2); }
        n = 0;
        for (j = first[i]; j >= 0; j = next[j], n++) {
            const bktri *t = &bk[j];
            double cx = (t->x[0] + t->x[1] + t->x[2]) / 3.0 / 256, cz = (t->z[0] + t->z[1] + t->z[2]) / 3.0 / 256;
            i64 X0 = (i64)floor(cx / TIN_T) * TIN_T * 256, Z0 = (i64)floor(cz / TIN_T) * TIN_T * 256;
            int key[6] = { t->flags, t->a, t->pat, t->kind, t->m, t->s };
            for (q = 0; q < np; q++) if (!memcmp(pal[q], key, sizeof key)) break;
            if (q == np) { if (np == 256) { fprintf(stderr, "tinpack: a tile's domes: past 256 states\n"); exit(1); } memcpy(pal[np++], key, sizeof key); }
            ti3[n * 4 + 3] = q;
            for (k = 0; k < 3; k++) {
                dmv v = { t->x[k] - X0, t->z[k] - Z0, t->h[k], t->mw[k] };
                int hu = (int)(v.h >> 8), xc0 = (int)floor(v.x / 256.0), xc1 = (int)ceil(v.x / 256.0), zc0 = (int)floor(v.z / 256.0), zc1 = (int)ceil(v.z / 256.0);
                if (v.x < -32768 || v.x > 32767 || v.z < -32768 || v.z > 32767 || v.h < -(1 << 23) || v.h >= 1 << 23 || v.mw < -32768 || v.mw > 32767) { fprintf(stderr, "tinpack: a dome's corner past its fields\n"); exit(1); }
                for (q = 0; q < nv; q++) if (dv[q].x == v.x && dv[q].z == v.z && dv[q].h == v.h && dv[q].mw == v.mw) break;
                if (q == nv) dv[nv++] = v;
                ti3[n * 4 + k] = q;
                if (hu < hmin) hmin = hu < 0 ? 0 : hu;
                if (hu + 1 > hmax) hmax = hu + 1 > 255 ? 255 : hu + 1;
                if (xc0 < x0) x0 = xc0;
                if (xc1 > x1) x1 = xc1;
                if (zc0 < z0) z0 = zc0;
                if (zc1 > z1) z1 = zc1;
            }
        }
        if (n > 65535 || nv > 65535) { fprintf(stderr, "tinpack: a tile's domes: %ld triangles, %d vertices\n", n, nv); exit(1); }
        nvall += nv;
        pk_p16(&pk_domes, n); pk_p16(&pk_domes, nv); pk_put(&pk_domes, np & 255, 8); pk_put(&pk_domes, 0, 8); pk_put(&pk_domes, hmin, 8); pk_put(&pk_domes, hmax, 8);
        pk_p16(&pk_domes, x0); pk_p16(&pk_domes, x1); pk_p16(&pk_domes, z0); pk_p16(&pk_domes, z1);
        for (q = 0; q < np; q++) { pk_put(&pk_domes, pal[q][0], 8); pk_put(&pk_domes, pal[q][1], 8); pk_put(&pk_domes, pal[q][2] & 255, 8); pk_put(&pk_domes, pal[q][3], 8); pk_p16(&pk_domes, pal[q][4]); pk_put(&pk_domes, pal[q][5], 8); pk_put(&pk_domes, 0, 8); }
        for (q = 0; q < nv; q++) { pk_p16(&pk_domes, (long)dv[q].x); pk_p16(&pk_domes, (long)dv[q].z); pk_put(&pk_domes, (unsigned)(dv[q].h & 0xFFFFFF), 24); pk_p16(&pk_domes, dv[q].mw); }
        for (j = 0; j < n; j++) { for (k = 0; k < 3; k++) pk_put(&pk_domes, ti3[j * 4 + k], nv <= 256 ? 8 : 16); pk_put(&pk_domes, ti3[j * 4 + 3], 8); }
        pk_dlen[i] = (pk_domes.n >> 3) - a;
        {   /* read back: the triangles as caught */
            const uint8_t *p = pk_domes.p + a, *pp = p + 16, *pv = pp + 8 * np, *pt = pv + 9 * nv;
            int ib = nv <= 256 ? 1 : 2;
            long jj = 0;
            for (j = first[i]; j >= 0; j = next[j], jj++) {
                const bktri *t = &bk[j];
                double cx = (t->x[0] + t->x[1] + t->x[2]) / 3.0 / 256, cz = (t->z[0] + t->z[1] + t->z[2]) / 3.0 / 256;
                i64 X0 = (i64)floor(cx / TIN_T) * TIN_T * 256, Z0 = (i64)floor(cz / TIN_T) * TIN_T * 256;
                const uint8_t *r = pt + jj * (3 * ib + 1), *s8 = pp + 8 * r[3 * ib];
                if (s8[0] != t->flags || s8[1] != t->a || (s8[4] | s8[5] << 8) != (t->m & 0xFFFF) || s8[6] != t->s) bad++;
                for (k = 0; k < 3; k++) {
                    int vi = ib == 1 ? r[k] : r[2 * k] | r[2 * k + 1] << 8, h;
                    const uint8_t *v = pv + 9 * vi;
                    h = v[4] | v[5] << 8 | v[6] << 16; if (h >= 1 << 23) h -= 1 << 24;
                    if (pk_g16(v) != t->x[k] - X0 || pk_g16(v + 2) != t->z[k] - Z0 || h != t->h[k] || pk_g16(v + 7) != t->mw[k]) bad++;
                }
            }
        }
    }
    fprintf(stderr, "tinpack: the low woods' bodies: %ld cells' pieces, %ld triangles on %ld vertices in %ld tiles, %.0f KB (%.1f B a triangle); read back: %ld differ\n",
            cells, nbk, nvall, tiles, (pk_domes.n >> 3) / 1024.0, nbk ? (double)(pk_domes.n >> 3) / nbk : 0, bad);
    free(first); free(next);
    pk_domes_on = !getenv("PK_LIVEPROPS");
}
/* -tinpack: the low woods' bodies drawn from their blobs, the tiles the mesh's reach covers */
static void domes_draw(const camera *c, stats *st) {
    int cx = (int)((ring_on ? ring_x : c->x) >> 8), cz = (int)((ring_on ? ring_z : c->z) >> 8);
    int tx0 = (int)floor((cx - (double)tin_far) / TIN_T), tx1 = (int)floor((cx + (double)tin_far) / TIN_T);
    int tz0 = (int)floor((cz - (double)tin_far) / TIN_T), tz1 = (int)floor((cz + (double)tin_far) / TIN_T), tx, tz, k;
    int terr0 = cur_terr, sh0 = cur_shadow, fine0 = cur_fine, sea0 = cur_sea, land0 = cur_land, iw0 = cur_iw, a0 = cur_a, kind0 = cur_kind, pat0 = cur_pat;
    static vtx *tv; static int tvcap;
    if (!(pk_domes.n >> 3)) return;
    for (tz = tz0; tz <= tz1; tz++)
        for (tx = tx0; tx <= tx1; tx++) {
            int ti = (tz & (TIN_NT - 1)) * TIN_NT + (tx & (TIN_NT - 1)), n, nv, np, ib, j;
            const uint8_t *p, *pp, *pv, *pt;
            if (!pk_dlen[ti]) continue;
            p = pk_domes.p + pk_doff[ti];
            n = p[0] | p[1] << 8; nv = p[2] | p[3] << 8; np = p[4] ? p[4] : 256; ib = nv <= 256 ? 1 : 2;
            st->blocks += opt_cull; st->sram += 16 * opt_cull;
            if (opt_cull && box_out(c, tx * TIN_T + pk_g16(p + 8), tx * TIN_T + pk_g16(p + 10), tz * TIN_T + pk_g16(p + 12), tz * TIN_T + pk_g16(p + 14), p[6], p[7])) continue;
            pp = p + 16; pv = pp + 8 * np; pt = pv + 9 * nv;
            st->sram += pk_dlen[ti] - 16;
            if (nv > tvcap) { tvcap = nv + 1024; tv = realloc(tv, sizeof *tv * tvcap); }
            for (j = 0; j < nv; j++) {
                const uint8_t *v = pv + 9 * j;
                int h = v[4] | v[5] << 8 | v[6] << 16;
                if (h >= 1 << 23) h -= 1 << 24;
                tv[j] = transform_q(c, (i64)tx * TIN_T * 256 + pk_g16(v), (i64)tz * TIN_T * 256 + pk_g16(v + 2), h);
                tv[j].mw = pk_g16(v + 7);
            }
            for (j = 0; j < n; j++) {
                const uint8_t *r = pt + (long)j * (3 * ib + 1), *s8 = pp + 8 * r[3 * ib];
                vtx v[3];
                for (k = 0; k < 3; k++) v[k] = tv[ib == 1 ? r[k] : r[2 * k] | r[2 * k + 1] << 8];
                cur_terr = s8[0] & 3; cur_shadow = s8[0] >> 2 & 3; cur_fine = s8[0] >> 4 & 1; cur_sea = s8[0] >> 5 & 1; cur_land = s8[0] >> 6 & 1; cur_iw = s8[0] >> 7 & 1;
                cur_a = s8[1]; cur_pat = s8[2]; cur_kind = s8[3];
                triangle(&v[0], &v[1], &v[2], s8[4] | s8[5] << 8, s8[6], st);
            }
        }
    cur_terr = terr0; cur_shadow = sh0; cur_fine = fine0; cur_sea = sea0; cur_land = land0; cur_iw = iw0; cur_a = a0; cur_kind = kind0; cur_pat = pat0;
}

/* ---- the image: what lies in PSRAM ("R3W2") ----
     0  "R3W2"      4  the world's cells (2)      6  a tile's cells      7  the levels      8  16ths (PK_Q)
     9  the last level's tile's cells      10  PK_DIR      11  PK_DIRP      12  the image's bytes (4)
    16  the walking data's place (4)       20  its bytes (4): the pass map and the boundaries (w3d.c, w3d_pack_walk),
        after the blobs                    24  the tiles' tree's place (4)         28  its bytes (4): after the walking data
    32  the directory: level 0's tiles (row by row), level 1's ... the last's: 5 B each (the place 3, from the
        image's start; hmin; hmax); then the pines': 3 B a 16-cell tile (the place) and 3 B, their end; then
        the baked pieces': the same; then the low woods' bodies': the same
        the blobs, in the directory's order: a blob's length is to the next entry's place (0: no pines there)
    the tiles' tree (the front end's walk: emu/r3d_front.h, r3f_vismap): a node is 2 x 2 of the next size down,
        from a 16-cell tile (size 0) to the whole world; size 0's nodes row by row, then size 1's ... 4 B a node:
        the lowest and the highest height of what is drawn from its tiles whatever the level (the ground at every
        level, a large tile's for each tile under it; the baked pieces' box; the low wood's body's; not the pines:
        their span is the ground's, 24 under to the tallest tip over, the frame's to add), what it holds (1 pines,
        2 baked pieces, 4 a body), and how far a piece's or a body's box stands past its tile's square, cells */
#define PK_HEAD 32
static int pk_s16(const uint8_t *q) { int v = q[0] | q[1] << 8; return v >= 32768 ? v - 65536 : v; }
/* the tree's nodes (4 B each, size 0 first): from the levels' heights and the pieces' and the bodies' blobs */
static uint8_t *tin_pack_tree(uint8_t **hm, long *bytes) {
    int nt = TIN_NT, k, x, z, L, K = 0;
    long tot = 0, at = 0, below;
    uint8_t *t;
    while ((nt >> K) > 1) K++;
    if ((1 << K) != nt) { fprintf(stderr, "tinpack: %d tiles a side: the tree wants a power of two\n", nt); exit(1); }
    for (k = 0; k <= K; k++) tot += 4L * (nt >> k) * (nt >> k);
    t = calloc(1, tot);
    for (z = 0; z < nt; z++)
        for (x = 0; x < nt; x++) {
            int i = z * nt + x, lo = 255, hi = 0, fl = 0, rc = 0, q;
            uint8_t *nd = t + 4L * i;
            for (L = 0; L < TIN_L; L++) {
                int f = TIN_TS(L) / TIN_T, ti = (z / f) * TIN_NTS(L) + x / f;
                if (hm[L][2 * ti] < lo) lo = hm[L][2 * ti];
                if (hm[L][2 * ti + 1] > hi) hi = hm[L][2 * ti + 1];
            }
            if (pk_len[TIN_L][i]) fl |= 1;
            for (q = 0; q < 2; q++) {                      /* the pieces' box, the body's: its heights; past the square */
                const uint8_t *b = q ? (pk_dlen[i] ? pk_domes.p + pk_doff[i] : NULL) : (pk_plen[i] ? pk_props.p + pk_poff[i] : NULL);
                int h0, h1, x0, x1, z0, z1, o;
                if (!b) continue;
                h0 = b[q ? 6 : 2]; h1 = b[q ? 7 : 3];
                x0 = pk_s16(b + (q ? 8 : 4)); x1 = pk_s16(b + (q ? 10 : 6)); z0 = pk_s16(b + (q ? 12 : 8)); z1 = pk_s16(b + (q ? 14 : 10));
                if (h0 < lo) lo = h0;
                if (h1 > hi) hi = h1;
                o = -x0; if (x1 - TIN_T > o) o = x1 - TIN_T; if (-z0 > o) o = -z0; if (z1 - TIN_T > o) o = z1 - TIN_T;
                if (o > rc) rc = o;
                fl |= q ? 4 : 2;
            }
            if (rc > 255) { fprintf(stderr, "tinpack: a piece or a body %d cells past its tile: over the tree's 255\n", rc); exit(1); }
            nd[0] = (uint8_t)lo; nd[1] = (uint8_t)hi; nd[2] = (uint8_t)fl; nd[3] = (uint8_t)rc;
        }
    below = 0; at = 4L * nt * nt;
    for (k = 1; k <= K; k++) {
        int n = nt >> k, nb = nt >> (k - 1);
        for (z = 0; z < n; z++)
            for (x = 0; x < n; x++) {
                uint8_t *nd = t + at + 4L * (z * n + x);
                int c;
                nd[0] = 255;
                for (c = 0; c < 4; c++) {
                    const uint8_t *ch = t + below + 4L * ((2 * z + (c >> 1)) * nb + 2 * x + (c & 1));
                    if (ch[0] < nd[0]) nd[0] = ch[0];
                    if (ch[1] > nd[1]) nd[1] = ch[1];
                    nd[2] |= ch[2];
                    if (ch[3] > nd[3]) nd[3] = ch[3];
                }
            }
        below = at; at += 4L * n * n;
    }
    *bytes = tot;
    return t;
}
static uint8_t *w3d_pack_walk(long *n);                   /* (w3d.c) */
static uint8_t *tin_pack_image(const pkbuf *tiles, long **off, uint8_t **hm, long *size) {
    long ndir = 0, npin = (long)TIN_NT * TIN_NT, base, tb = tiles->n >> 3, pb = pk_pines.n >> 3, qb = pk_props.n >> 3, db = pk_domes.n >> 3, n, at, d, bad = 0, wn = 0, wat, tn = 0, tat;
    uint8_t *im, *walk = w3d_pack_walk(&wn), *tree = tin_pack_tree(hm, &tn);
    int L, i;
    for (L = 0; L < TIN_L; L++) ndir += (long)TIN_NTS(L) * TIN_NTS(L);
    base = PK_HEAD + PK_DIR * ndir + 3 * PK_DIRP * (npin + 1);
    wat = base + tb + pb + qb + db;
    tat = wat + wn;
    n = tat + tn;
    if (wat >= 1L << 24) { fprintf(stderr, "tinpack: an image of %ld B: past the directory's 3 B places\n", n); exit(1); }
    im = calloc(1, n);
    memcpy(im, "R3W2", 4);
    im[4] = (uint8_t)GN; im[5] = (uint8_t)(GN >> 8); im[6] = (uint8_t)TIN_T; im[7] = (uint8_t)TIN_L; im[8] = PK_Q; im[9] = (uint8_t)TIN_TS(TIN_L - 1); im[10] = PK_DIR; im[11] = PK_DIRP;
    im[12] = (uint8_t)n; im[13] = (uint8_t)(n >> 8); im[14] = (uint8_t)(n >> 16); im[15] = (uint8_t)(n >> 24);
    im[16] = (uint8_t)wat; im[17] = (uint8_t)(wat >> 8); im[18] = (uint8_t)(wat >> 16); im[19] = (uint8_t)(wat >> 24);
    im[20] = (uint8_t)wn; im[21] = (uint8_t)(wn >> 8); im[22] = (uint8_t)(wn >> 16); im[23] = (uint8_t)(wn >> 24);
    if (wn) memcpy(im + wat, walk, wn);
    im[24] = (uint8_t)tat; im[25] = (uint8_t)(tat >> 8); im[26] = (uint8_t)(tat >> 16); im[27] = (uint8_t)(tat >> 24);
    im[28] = (uint8_t)tn; im[29] = (uint8_t)(tn >> 8); im[30] = (uint8_t)(tn >> 16); im[31] = (uint8_t)(tn >> 24);
    memcpy(im + tat, tree, tn);
    d = PK_HEAD;
    for (L = 0; L < TIN_L; L++)
        for (i = 0; i < TIN_NTS(L) * TIN_NTS(L); i++, d += PK_DIR) {
            at = base + off[L][i];
            im[d] = (uint8_t)at; im[d + 1] = (uint8_t)(at >> 8); im[d + 2] = (uint8_t)(at >> 16); im[d + 3] = hm[L][2 * i]; im[d + 4] = hm[L][2 * i + 1];
        }
    at = base + tb;
    for (i = 0; i < npin; i++, d += PK_DIRP) { im[d] = (uint8_t)at; im[d + 1] = (uint8_t)(at >> 8); im[d + 2] = (uint8_t)(at >> 16); at += pk_len[TIN_L][i]; }
    im[d] = (uint8_t)at; im[d + 1] = (uint8_t)(at >> 8); im[d + 2] = (uint8_t)(at >> 16); d += PK_DIRP;
    for (i = 0; i < npin; i++, d += PK_DIRP) { im[d] = (uint8_t)at; im[d + 1] = (uint8_t)(at >> 8); im[d + 2] = (uint8_t)(at >> 16); at += pk_plen[i]; }
    im[d] = (uint8_t)at; im[d + 1] = (uint8_t)(at >> 8); im[d + 2] = (uint8_t)(at >> 16); d += PK_DIRP;
    for (i = 0; i < npin; i++, d += PK_DIRP) { im[d] = (uint8_t)at; im[d + 1] = (uint8_t)(at >> 8); im[d + 2] = (uint8_t)(at >> 16); at += pk_dlen[i]; }
    im[d] = (uint8_t)at; im[d + 1] = (uint8_t)(at >> 8); im[d + 2] = (uint8_t)(at >> 16);
    memcpy(im + base, tiles->p, tb);
    if (pb) memcpy(im + base + tb, pk_pines.p, pb);
    if (qb) memcpy(im + base + tb + pb, pk_props.p, qb);
    if (db) memcpy(im + base + tb + pb + qb, pk_domes.p, db);
    {   /* read back through the directory alone: every blob where it says, as long as it says */
        long e = PK_HEAD, a0, a1, po = 0;
#define PK_AT3(q) ((long)im[q] | (long)im[(q) + 1] << 8 | (long)im[(q) + 2] << 16)
        for (L = 0; L < TIN_L; L++)
            for (i = 0; i < TIN_NTS(L) * TIN_NTS(L); i++, e += PK_DIR) {
                a0 = PK_AT3(e); a1 = PK_AT3(e + PK_DIR);
                if (a1 - a0 != pk_len[L][i] || memcmp(im + a0, tiles->p + off[L][i], pk_len[L][i]) || im[e + 3] != hm[L][2 * i] || im[e + 4] != hm[L][2 * i + 1]) bad++;
            }
        for (i = 0; i < npin; i++, e += PK_DIRP) {
            a0 = PK_AT3(e); a1 = PK_AT3(e + PK_DIRP);
            if (a1 - a0 != pk_len[TIN_L][i] || (pk_len[TIN_L][i] && memcmp(im + a0, pk_pines.p + po, pk_len[TIN_L][i]))) bad++;
            po += pk_len[TIN_L][i];
        }
        if (PK_AT3(e) != base + tb + pb) bad++;
        e += PK_DIRP;
        for (i = 0; i < npin; i++, e += PK_DIRP) {
            a0 = PK_AT3(e); a1 = PK_AT3(e + PK_DIRP);
            if (a1 - a0 != pk_plen[i] || (pk_plen[i] && memcmp(im + a0, pk_props.p + pk_poff[i], pk_plen[i]))) bad++;
        }
        if (PK_AT3(e) != base + tb + pb + qb) bad++;
        e += PK_DIRP;
        for (i = 0; i < npin; i++, e += PK_DIRP) {
            a0 = PK_AT3(e); a1 = PK_AT3(e + PK_DIRP);
            if (a1 - a0 != pk_dlen[i] || (pk_dlen[i] && memcmp(im + a0, pk_domes.p + pk_doff[i], pk_dlen[i]))) bad++;
        }
        if (PK_AT3(e) != wat) bad++;
        if (wn && memcmp(im + wat, walk, wn)) bad++;
        if (memcmp(im + tat, tree, tn)) bad++;
    }
    free(walk); free(tree);
    fprintf(stderr, "tinpack: the image: %ld B (%.2f MiB): the directory %.2f MB, the tiles %.2f, the pines %.2f, the baked pieces %.2f, the low woods' bodies %.2f, the walking data %.2f, the tiles' tree %.3f; read back through the directory: %ld blobs wrong. Of the world map's 12 MiB: %s%.0f KB (of the 14 it may have: %s%.0f KB)\n",
            n, n / 1048576.0, (base - PK_HEAD) / 1e6, tb / 1e6, pb / 1e6, qb / 1e6, db / 1e6, wn / 1e6, tn / 1e6, bad, n <= PK_ROOM ? "room for " : "over by ", (n <= PK_ROOM ? PK_ROOM - n : n - PK_ROOM) / 1024.0, n <= PK_ROOMMAX ? "room for " : "OVER by ", (n <= PK_ROOMMAX ? PK_ROOMMAX - n : n - PK_ROOMMAX) / 1024.0);
    *size = n;
    return im;
}

/* after the build: every tile packed, unpacked in its place, measured */
static void tin_pack_world(void) {
    int L, i, k;
    pkbuf o = { NULL, 0, 0 };
    long total = 0, *off[TIN_L], isize = 0;
    uint8_t *hm[TIN_L], *im;
    memset(pk_sect, 0, sizeof pk_sect); pk_clamped = pk_merged = pk_dif = pk_segdif = pk_fringe = pk_flowing = 0; pk_ex = pk_eh = pk_em = 0; pk_chain[0] = pk_chain[1] = 0;
    for (L = 0; L < TIN_L; L++) {
        long sum = 0, *srt = malloc(sizeof(long) * TIN_NT * TIN_NT), nv = 0, nt = 0;
        int n = TIN_NTS(L) * TIN_NTS(L);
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
    fprintf(stderr, "tinpack: the world %.2f MB in tiles; %ld triangles carry the lava's fringe, %ld a river's flowing material\n", total / 1e6, pk_fringe, pk_flowing);
    fprintf(stderr, "tinpack: packing changed: a corner by at most %.4f cells, %.3f units (the slide's end %.3f); %ld triangles not found as they were, %ld tiles' skirt segments; %ld values clamped, %ld triangles with two corners one point; %.0f%% of the triangles given by one corner\n",
            pk_ex, pk_eh, pk_em, pk_dif, pk_segdif, pk_clamped, pk_merged, 100.0 * pk_chain[1] / (pk_chain[0] + pk_chain[1] + 1e-9));
    pk_int = 1;
    tin_pack_trees();
    tin_pack_props();
    tin_pack_domes();
    im = tin_pack_image(&o, off, hm, &isize);
    if (opt_tinpackfile) {
        FILE *f = fopen(opt_tinpackfile, "wb");
        if (!f) { fprintf(stderr, "tinpack: can't write %s\n", opt_tinpackfile); exit(1); }
        fwrite(im, 1, isize, f);
        fclose(f);
        fprintf(stderr, "tinpack: %s, %ld B\n", opt_tinpackfile, isize);
    }
    free(im);
    for (L = 0; L < TIN_L; L++) { free(off[L]); free(hm[L]); }
    free(o.p);
}
