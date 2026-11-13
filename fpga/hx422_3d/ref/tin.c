/* ============================================================
 *  tin.c -- a triangle-first terrain (a prototype: r3d_ref -tin)
 *
 *  John, 2026-11-10: "get rid of the tiny square cells and go with something
 *  that starts out using triangles. That way the terrain would need less of
 *  them ... a method of possibly generally painting on a mesh which changes
 *  its material colours and handles triangles for shape and contour
 *  alignment. That would make the fpga work better."
 *
 *  The world is cut into tiles (TIN_T cells a side), each with TIN_L levels
 *  built at the bake. A tile's level is a triangulation (Delaunay, by
 *  insertion) of:
 *    - its edges' points: each edge's own (a function of the edge alone, so
 *      the two tiles that share it have the same, and no crack opens between
 *      them at the same level): its ends, the points a 1D simplification of
 *      its height keeps, and the material borders crossing it;
 *    - the material borders inside it: where two classes' votes tie on the
 *      level's grid lines (the nudge's field: the borders as lines);
 *    - then, greedily, the grid point the surface misses by most, until it
 *      misses none by more than the level's error (TIN_E), or (the near
 *      levels) a point's class differs from its triangle's.
 *  The surface is the drawn ground (hgt: the sea's level under the sea), so
 *  open water is flat and takes a few big triangles; the coast is a border
 *  like any other. A triangle's material is the class with the most votes at
 *  its centroid; the grass keeps its baked shade as a dither (m2, f).
 *
 *  Drawn instead of the rings: each tile at the level its distance from the
 *  rings' centre gives (TIN_R), culled by its box. No geomorph yet (a tile's
 *  level changes at once), no skirts yet (tiles of two levels can crack).
 *
 *  The hardware's view of it (counted in stats.sram): a tile's vertices, 3 B
 *  each (x and z in 1/8 cell inside the tile, the height), its triangles, 4 B
 *  each (three 8-bit indices, the material and light byte).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef TIN_T                                            /* (-DTIN_T=64 -DTIN_MAXP=16384: a measurement's build, larger tiles) */
#define TIN_T 16                                         /* a tile's side, cells */
#endif
#define TIN_L 4                                          /* its levels */
#define TIN_NT (GN / TIN_T)
/* -tinbig: the last level on larger tiles (TIN_TF cells): its size is mostly its tiles' edges' points (97 K vertices
   for 75 K triangles on 16-cell tiles), and it is most of what a streamed window holds at a long reach */
#ifndef TIN_TF
#define TIN_TF 64
#endif
#define TIN_TMAX (TIN_TF > TIN_T ? TIN_TF : TIN_T)
static int opt_tinbig = 0;
#define TIN_TS(L) (opt_tinbig && (L) == TIN_L - 1 && TIN_TF > TIN_T && GN >= 4 * TIN_TF ? TIN_TF : TIN_T)   /* a level's tile, cells */
#define TIN_NTS(L) (GN / TIN_TS(L))
#define TIN_TI(L, x, z) ((((int)floor((z) / (double)TIN_TS(L))) & (TIN_NTS(L) - 1)) * TIN_NTS(L) + (((int)floor((x) / (double)TIN_TS(L))) & (TIN_NTS(L) - 1)))   /* the tile of level L over cell (x, z) */
static int tin_ts = TIN_T;                               /* (the side of the tile being made) */
static int tin_up(int L, int i) { return TIN_TI(L + 1, (i % TIN_NTS(L)) * TIN_TS(L), (i / TIN_NTS(L)) * TIN_TS(L)); }   /* the next level's tile over tile i */
#ifndef TIN_MAXP
#define TIN_MAXP 2048                                    /* a tile's points at most */
#endif
static int opt_tin = 0;
/* -tinfar R: the mesh out to R cells (256: the rings' reach), the world's fall from R - 64 (John, 2026-11-11: "The
   draw distance is too short": on foot the world is 4 x flatter (k / 4), its horizon ~200 cells off for the ground
   and ~400 for a peak, and the fall took everything away from 192). The tiles past 244 are the last level's:
   ~5 triangles each */
static int opt_tinfar = 256;
static double TIN_E[TIN_L] = { 2.0, 4.0, 8.0, 16.0 };   /* the height error a level allows (height units; -tinerr). It was 1, 2.5, 6, 14: John, 2026-11-12, "error 2 is fine": a third fewer triangles at level 0, the packed world 11.55 -> 9.05 MiB, the pictures nearly the same but the lava close by */
/* a tile's level by its centre's distance from the hero (cells), and the slide (geomorph): a vertex of level L
   goes to the height level L + 1's surface has under it (hm) by its own distance, all the way by TIN_R[L] - 16
   (a tile's corners are 16 cells from its centre: when the tile changes level, every vertex of it is already
   on the coarser surface, so the change doesn't move the ground), over TIN_W[L] cells before that. A finer
   tile's edge next to a coarser one is then on the coarser's edge too: no gap. (John, 2026-11-10: "start on
   smooth level switches") */
static int TIN_R[TIN_L - 1] = { 64, 144, 244 };      /* (full detail to 40 cells, sliding 40-56, 112-136, 196-236: farther than 40, 104, 212 (to 20, sliding
                                                           20-32), John 2026-11-10, "Could we move the LOD change farther back?": the start's walk's
                                                           creep 469 -> 29 changed pixels, triangles drawn +30% (still half the grid's); -tinr) */
static int TIN_W[TIN_L - 1] = { 16, 32, 40 };
static int opt_tinmorph = 1, opt_tinskirt = 1;
#define TIN_SRC 0x100                                   /* (tsrc's r for a mesh triangle: this | its level; its corners in 16ths) */
typedef struct { float x, z, h, hm, g, gm, sd, sdm, fo, fom, cnx, cnz, ht, htm; int8_t cside; int16_t cid; int16_t qsd, qfo, qdsd, qdfo, qht, qdht; } tinv;   /* (q...: -tinpack, the shares as the pack has them: 15ths, and their slides' differences) */   /* ht (htm): -lavadither's hot share there (the next level's) */   /* cid: its cliff + 1 (a point of its rows), 0 none */   /* cside: a cliff's pair point, its side (cnx, cnz its line's left normal), 0 none */   /* sd, fo (sdm, fom): its sand's and forest floor's shares (below), and the next level's */    /* hm: the next level's surface under it (the slide's end); g, gm: the grass's
                                                            shade there (its share of 5, 16ths) and the next level's, slid the same way */
/* mc: the material the next level shows at each corner (just inside the triangle): in the slide the triangle
   dithers to it by the corner's slide, as the blend's plane, so the borders go over to the next level's as the
   heights do (John, 2026-11-10: "do the material dither"). Hardware: 3 nibbles a triangle */
typedef struct { uint16_t a, b, c; uint16_t m; uint8_t s, sea, mc[3], fl, fv[3], dk; } tintri;   /* s: its light, lit (tin_s: flat at the draw with -flatground); dk: a roof's shade over it, 255 none */   /* fl: 6 a cliff's face (fv: its corners' heights, units); 1 a fall (fv: its white, or glow, share a corner: the lip's, the foot's), 4 its edge (fv: the stream's share), 3 its foot's apron (fv: the foam's, the glow's), 5 a rim (lava into water: fv the rock's) */   /* fl: 1 a fall (down the screen), 3 its foam, 0 none (a surface's own flow is found at the draw) */
/* a tile's triangles filed by block (TIN_B cells a side, by the centroid), each with its own vertices and
   box, so the culling and the reads go by the block, as the grid's (8 x 8 quads) */
#define TIN_B 8
#define TIN_NB (TIN_T / TIN_B)
typedef struct { int nv, nt; tinv *v; tintri *t; float x0, x1, z0, z1; uint8_t hmin, hmax; } tinblk;
/* a tile's edge segments (side 0 south, 1 north, 2 west, 3 east), for the skirts. With the slide a finer tile's
   edge lies on the coarser one's (its extra points slid onto the coarser's straight edge) but for the world's
   curve (a vertex drops by its own distance, so points on a straight edge aren't, drawn) and the rounding: a
   pixel's gap, either side. The coarser tile hangs a skirt from its edge, its error + 1 deep, both ways: the
   shore walk's 110 one-pixel holes in 64 frames, 0 (the finer tile's skirts left them). Without the slide both
   tiles hang one, both levels' errors deep */
typedef struct { tinv a, b; uint16_t m; uint8_t s, sea, side; } tinseg;
typedef struct { tinblk b[TIN_NB * TIN_NB]; uint8_t hmin, hmax; int nseg; tinseg *seg; } tintile;
static tintile tin[TIN_L][TIN_NT * TIN_NT];
static long tin_nv[TIN_L], tin_ntri[TIN_L], tin_nvb[TIN_L];   /* (tin_nvb: the vertices stored by block, the shared ones again) */

/* ---- the grass's shade, smoothed (John, 2026-11-10: "the ground seems to change shape like an amoeba"): the
   baked share (gshare) is speckled cell to cell (the slope's light, a noise), so a level's vertices and the next
   level's surface under them differed much, and in the slide the patches' edges crept. Averaged over the grass
   cells within TIN_GR cells (a box, the grass's only: not pulled to 0 at a border), the levels agree and little
   slides. -tingblur R (0: the cells' own) */
static int TIN_GR = 3;
static float *tin_gs;                                    /* the field, a cell each */
static void tin_gblur(int x0, int z0, int x1, int z1) { /* (cells x0..x1, z0..z1, wrapping) */
    int x, z, i, j;
    if (!tin_gs) tin_gs = malloc(sizeof *tin_gs * GN * GN);
    for (z = z0; z <= z1; z++)
        for (x = x0; x <= x1; x++) {
            double sum = 0; int n = 0;
            for (j = -TIN_GR; j <= TIN_GR; j++)
                for (i = -TIN_GR; i <= TIN_GR; i++)
                    if (CELL(mat, x + i, z + j) == 4) { sum += CELL(gshare, x + i, z + j); n++; }
            CELL(tin_gs, x, z) = n ? (float)(sum / n) : (float)CELL(gshare, x, z);
        }
}
/* the low ground's materials blended: the grass, the coast's sand and the forest floor, each pair (John, 2026-11-11:
   "Lets add blending between the grass and coastal sand back", then "forest floor to grass, forest floor to sand.
   The goal is to reuse colors even for wrong materials to make things use more negative space"). Per cell, the
   three's shares among their cells within TIN_SR (the water and the rest not counted: the waterline and the
   other borders stay lines). The sand's cells all sand (a narrow beach stays solid to the water), the others'
   sand share x 1.6 (the band on their side); the grass and the forest floor split the rest by their counts (a
   band on both sides of their border). A vertex takes the field there; a triangle of the three with a corner
   short of all its own is drawn as its material and the other of the three most at its corners, dithered by
   their shares as the blend's plane (the grass's shade and the forest floor's own dither give way to it there),
   slid with the heights. -tinsandblend R (0 off) */
static int TIN_SR = 3;
static float *tin_sdf, *tin_fof;
static int tin_low(int c) { return c == 3 ? 0 : c == 4 || c == 5 || c == 6 ? 1 : c == 7 || c == 8 ? 2 : -1; }   /* sand, grass, forest floor */
static void tin_sblur(int x0, int z0, int x1, int z1) {
    int x, z, i, j;
    if (!tin_sdf) { tin_sdf = malloc(sizeof *tin_sdf * GN * GN); tin_fof = malloc(sizeof *tin_fof * GN * GN); }
    for (z = z0; z <= z1; z++)
        for (x = x0; x <= x1; x++) {
            int n[3] = { 0, 0, 0 }, own = tin_low(CELL(ncl[0], x, z)), k;
            double S, F;
            for (j = -TIN_SR; j <= TIN_SR; j++)
                for (i = -TIN_SR; i <= TIN_SR; i++)
                    if ((k = tin_low(CELL(ncl[0], x + i, z + j))) >= 0) n[k]++;
            if (own == 0) { S = 1; F = 0; }                     /* (the sand all sand: the beach solid to the water) */
            else if (n[0] + n[1] + n[2] == 0) { S = 0; F = own == 2; }
            else {
                S = 1.6 * n[0] / (n[0] + n[1] + n[2]); if (S > 1) S = 1;
                F = n[1] + n[2] ? (1 - S) * n[2] / (n[1] + n[2]) : 0;
            }
            CELL(tin_sdf, x, z) = (float)S;
            CELL(tin_fof, x, z) = (float)F;
        }
}
static double tin_bil(const float *f, double x, double z) {
    int X = (int)floor(x), Z = (int)floor(z);
    double fx = x - X, fz = z - Z;
    return (CELL(f, X, Z) * (1 - fx) + CELL(f, X + 1, Z) * fx) * (1 - fz) + (CELL(f, X, Z + 1) * (1 - fx) + CELL(f, X + 1, Z + 1) * fx) * fz;
}
static double tin_gsh(double x, double z) {              /* the field at a point, bilinear */
    int X = (int)floor(x), Z = (int)floor(z);
    double fx = x - X, fz = z - Z;
    return (CELL(tin_gs, X, Z) * (1 - fx) + CELL(tin_gs, X + 1, Z) * fx) * (1 - fz) + (CELL(tin_gs, X, Z + 1) * (1 - fx) + CELL(tin_gs, X + 1, Z + 1) * fx) * fz;
}

/* ---- the surface and its classes ---- */
/* ---- the cliffs, for the mesh (see cliff_t) ----
 * A cliff's own material (mat: its face's, and its overhang's), and its slope (John, 2026-11-11: "Could I get the
 * cliff to be made using different materials? And also, a gentle and rolling slope up it if I wanted?"): slope
 * W > 0 cells: across W centred on the line the height goes from the foot's to the top's as an S (smootherstep:
 * eased at the foot, rolled over at the top), the mesh's rows across it every half cell, all of it the cliff's
 * material. 0: straight down (a pair 2 CL_EPS apart). An overhang is drawn only on a straight one */
#define CL_TMAX 16                                       /* a tile's cliffs at most */
#define CL_ROWMAX 24
static uint8_t cl_tn[TIN_NT * TIN_NT];
static uint8_t cl_tl[TIN_NT * TIN_NT][CL_TMAX];
#define CL_TMAXF 48                                      /* (a large tile's, -tinbig) */
static uint8_t cl_tnf[(GN / TIN_TMAX) * (GN / TIN_TMAX) + 1];
static uint8_t cl_tlf[(GN / TIN_TMAX) * (GN / TIN_TMAX) + 1][CL_TMAXF];
#define TLS __thread                                     /* (the emulator: the world's step and the renderer are two threads; these are each call's own results) */
static TLS int cl_last;                                  /* (the cliff cliff_near found) */
/* the world wraps: a cliff's line taken where it lies nearest ref (a cliff by the seam, or one drawn past it, its
   points' cells negative: the mesh's tiles are made where they wrap to, and a cliff measured from there was a whole
   world off: no cliff at all) */
static double wnear(double v, double ref) { return v + GN * floor((ref - v) / GN + 0.5); }
/* its rows' offsets across the line (+ its left, the top) at level L. A straight one: a pair, the same at every
   level (the slide's end of one is its own). A sloped one: rows 0.5 x 2^L apart (the far levels' many tiny
   triangles, under a pixel, dropped by the set-up: one-pixel holes, 12 frames of a walk with 6 cells' slope) */
static double cl_sp(const cliff_t *C, int L) { return C->slope > 0 ? 0.5 * (1 << L) : 0.5; }   /* (along the line too) */
static int cl_rows(const cliff_t *C, int L, double *off) {
    int R, k;
    if (C->slope <= 0) { off[0] = -CL_EPS; off[1] = CL_EPS; return 2; }
    R = 2 * (int)ceil(C->slope / 2 / cl_sp(C, L));
    if (R < 2) R = 2;
    if (R > CL_ROWMAX) R = CL_ROWMAX;
    for (k = 0; k < R; k++) off[k] = -C->slope / 2 + C->slope * k / (R - 1);
    return R;
}
static void cliff_tiles(void) {                          /* each tile's cliffs (the ones within CL_NEAR + 1 + half its slope of it) */
    int i, k, tx, tz;
    memset(cl_tn, 0, sizeof cl_tn); memset(cl_tnf, 0, sizeof cl_tnf);
    for (i = 0; i < ncliff; i++) {
        double x0 = 1e9, x1 = -1e9, z0 = 1e9, z1 = -1e9, m = CL_NEAR + 1 + cliffs[i].slope / 2;
        for (k = 0; k < cliffs[i].n; k++) {
            if (cliffs[i].x[k] < x0) x0 = cliffs[i].x[k];
            if (cliffs[i].x[k] > x1) x1 = cliffs[i].x[k];
            if (cliffs[i].z[k] < z0) z0 = cliffs[i].z[k];
            if (cliffs[i].z[k] > z1) z1 = cliffs[i].z[k];
        }
        for (tz = (int)floor((z0 - m) / TIN_T); tz <= (int)floor((z1 + m) / TIN_T); tz++)
            for (tx = (int)floor((x0 - m) / TIN_T); tx <= (int)floor((x1 + m) / TIN_T); tx++) {
                int t = (tz & (TIN_NT - 1)) * TIN_NT + (tx & (TIN_NT - 1));
                if (cl_tn[t] < CL_TMAX) cl_tl[t][cl_tn[t]++] = (uint8_t)i;
            }
        for (tz = (int)floor((z0 - m) / TIN_TMAX); tz <= (int)floor((z1 + m) / TIN_TMAX); tz++)
            for (tx = (int)floor((x0 - m) / TIN_TMAX); tx <= (int)floor((x1 + m) / TIN_TMAX); tx++) {
                int nf = GN / TIN_TMAX, t = (tz & (nf - 1)) * nf + (tx & (nf - 1));
                if (cl_tnf[t] < CL_TMAXF) cl_tlf[t][cl_tnf[t]++] = (uint8_t)i;
            }
    }
}
/* the cliffs of the tile being made over (x, z) */
static int cl_get(double x, double z, const uint8_t **l) {
    if (tin_ts == TIN_T) { int t = ((int)floor(z / TIN_T) & (TIN_NT - 1)) * TIN_NT + ((int)floor(x / TIN_T) & (TIN_NT - 1)); *l = cl_tl[t]; return cl_tn[t]; }
    else { int nf = GN / TIN_TMAX, t = ((int)floor(z / TIN_TMAX) & (nf - 1)) * nf + ((int)floor(x / TIN_TMAX) & (nf - 1)); *l = cl_tlf[t]; return cl_tnf[t]; }
}
/* a closed cliff (a loop: a mesa, a pit; John, 2026-11-11: "do 5 and 7"): its last point its first. No ends: no
   "past its ends", no taper of its lip, its last joint as any other */
static int cl_closed(const cliff_t *C) { return C->n >= 4 && fabs(C->x[0] - C->x[C->n - 1]) < 1e-4 && fabs(C->z[0] - C->z[C->n - 1]) < 1e-4; }
/* the cliff nearest (x, z) within lim (+ half its slope): its distance, the side (+1 its left, -1 its right), its
   line's left normal; 0 none (or past its ends). cl_last: which */
static int cliff_near(double x, double z, double lim, double *dist, int *side, double *nx, double *nz) {
    int t = ((int)floor(z / TIN_T) & (TIN_NT - 1)) * TIN_NT + ((int)floor(x / TIN_T) & (TIN_NT - 1)), q, k, found = 0;
    double best = 1e9, bperp = 0;
    for (q = 0; q < cl_tn[t]; q++) {
        const cliff_t *C = &cliffs[cl_tl[t][q]];
        double L = lim + C->slope / 2;
        int closed = cl_closed(C);
        for (k = 0; k + 1 < C->n; k++) {
            double ax = wnear(C->x[k], x), az = wnear(C->z[k], z), dx = C->x[k + 1] - C->x[k], dz = C->z[k + 1] - C->z[k], l2 = dx * dx + dz * dz, u, px, pz, d;
            if (l2 < 1e-12) continue;
            u = ((x - ax) * dx + (z - az) * dz) / l2;
            if (!closed && ((k == 0 && u < 0) || (k + 2 == C->n && u > 1))) continue;   /* (past its ends: no cliff there) */
            u = u < 0 ? 0 : u > 1 ? 1 : u;
            px = ax + u * dx; pz = az + u * dz;
            d = sqrt((x - px) * (x - px) + (z - pz) * (z - pz));
            if (d < L && (d < best - 1e-9 || (d < best + 1e-9 && fabs((x - ax) * -dz + (z - az) * dx) / sqrt(l2) > bperp))) {   /* (at a corner two segments as near: the one it's more squarely off: its side the true one) */
                double l = sqrt(l2), lx = -dz / l, lz = dx / l;
                bperp = fabs((x - ax) * lx + (z - az) * lz);
                best = d; found = 1; cl_last = cl_tl[t][q];
                *side = (x - ax) * lx + (z - az) * lz >= 0 ? 1 : -1;
                *nx = lx; *nz = lz;
            }
        }
    }
    if (found) *dist = best;
    return found;
}
/* the height at (x, z) from one side's cells only */
static double cliff_side_h(double x, double z, int side) {
    double w = 0, h = 0;
    int s2, X = (int)floor(x), Z = (int)floor(z), i, j, keep = cl_last;
    for (j = 0; j <= 1; j++)
        for (i = 0; i <= 1; i++) {
            double dd, wx = i ? x - X : 1 - (x - X), wz = j ? z - Z : 1 - (z - Z), a, b;
            if (cliff_near(X + i, Z + j, CL_NEAR + 1.5, &dd, &s2, &a, &b) && s2 != side) continue;   /* (the other side's; one on the line is its left's) */
            w += wx * wz; h += wx * wz * CELL(hgt, X + i, Z + j);
        }
    if (w > 1e-6) { cl_last = keep; return h / w; }
    {   /* none of its four on its side: the nearest on it */
        double bd = 1e9, bh = nu_h(hgt, x, z);
        for (j = -2; j <= 3; j++)
            for (i = -2; i <= 3; i++) {
                double dd, a, b, e = (X + i - x) * (X + i - x) + (Z + j - z) * (Z + j - z);
                if (cliff_near(X + i, Z + j, CL_NEAR + 3, &dd, &s2, &a, &b) && s2 != side) continue;
                if (e < bd) { bd = e; bh = CELL(hgt, X + i, Z + j); }
            }
        cl_last = keep;
        return bh;
    }
}
/* the height at (x, z): near a cliff, from its own side's cells; on a sloped one's slope, the S from its foot to its top */
static double cliff_h(double x, double z, int *on) {
    double d, nx, nz;
    int side, ci;
    const cliff_t *C;
    *on = 0;
    if (!ncliff || !cliff_near(x, z, CL_NEAR, &d, &side, &nx, &nz)) return nu_h(hgt, x, z);
    *on = side;
    ci = cl_last; C = &cliffs[ci];
    if (C->slope > 0 && d <= C->slope / 2) {
        double W = C->slope, s = side * d, t = (s + W / 2) / W, S = t * t * t * (t * (t * 6 - 15) + 10);
        double ht = cliff_side_h(x + nx * (W / 2 - s + 0.05), z + nz * (W / 2 - s + 0.05), 1);
        double hb = cliff_side_h(x - nx * (s + W / 2 + 0.05), z - nz * (s + W / 2 + 0.05), -1);
        cl_last = ci;
        return hb + (ht - hb) * S;
    }
    return cliff_side_h(x, z, side);
}
static int cliff_excl(double x, double z) {              /* within CL_EXCL (+ half its slope) of a cliff: no ordinary point */
    double d, nx, nz;
    int side;
    return ncliff && cliff_near(x, z, CL_EXCL, &d, &side, &nx, &nz);
}
/* a fall: at (x, z) on a cliff's face (or d cells off it, on its foot's side), the top side's stream just past the
   edge: inland water (a fall of white water: shallow, white streaks) or lava (the glow, crust streaks); 0 none */
static int tin_fall_at(double x, double z, double nx, double nz, double d) {
    int X = (int)floor(x + nx * (d + 0.7)), Z = (int)floor(z + nz * (d + 0.7)), m = CELL(mat, X, Z);
    if (iw_at(X, Z) && m >= 1 && m <= 2) return 2 | 12 << 4 | 5 << 8;
    if (opt_volcano && (m == 11 || m == 13)) return 11 | 13 << 4 | 6 << 8;
    return 0;
}
#define APRON_C(C) ((C)->over > 0 ? (C)->over + (opt_fallvol ? 0.6 : 0) : 0)   /* a fall's landing: this far out from its line */
#define APRON_R(C) ((C)->over > 0 ? 1.9 : FOAM_R)        /* (off an overhang it lands in open water: a ring, smaller) */
#define FOAM_R 2.6                                       /* a fall's apron: this far out from its foot, cells */
/* a face point's fall cover: of 5 places along the line (a cell either way), the part with the stream above; its
   kind (*fk: the fall's material) */
static double tin_fall_cov(double x, double z, double nx, double nz, int *fk) {
    double dx = nz, dz = -nx, o;
    int n = 0;
    *fk = 0;
    if (!tin_fall_at(x, z, nx, nz, 0)) return 0;          /* (no stream above it: rock; the edge's fray inside the stream, not past it: John,
                                                            2026-11-11, "The blending is wider than the river or waterfall source") */
    for (o = -1.0; o <= 1.001; o += 0.5) { int f = tin_fall_at(x + dx * o, z + dz * o, nx, nz, 0); if (f) { n++; *fk = f; } }
    return n / 5.0;
}
/* the rows along the cliffs inside a tile (level L), as tp points */
static int tp_put(double x, double z);
static void cliff_pairs(int L, int X0, int Z0) {
    const uint8_t *cll; int cln = cl_get(X0 + 0.5, Z0 + 0.5, &cll), q, k;
    double lo = 0.05;
    for (q = 0; q < cln; q++) {
        const cliff_t *C = &cliffs[cll[q]];
        double off[CL_ROWMAX], sp = cl_sp(C, L);
        int nr = cl_rows(C, L, off);
        for (k = 0; k + 1 < C->n; k++) {
            double ax = wnear(C->x[k], X0 + tin_ts / 2), az = wnear(C->z[k], Z0 + tin_ts / 2), dx = C->x[k + 1] - C->x[k], dz = C->z[k + 1] - C->z[k], l = sqrt(dx * dx + dz * dz), u, nx, nz;
            int n, i, r;
            if (l < 1e-9) continue;
            nx = -dz / l; nz = dx / l;
            n = (int)ceil(l / sp);
            for (i = 0; i <= n; i++) {
                double px, pz;
                if (i == n && k + 2 < C->n) continue;   /* (the next segment's first) */
                u = (double)i / n;
                px = ax + u * dx; pz = az + u * dz;
                for (r = 0; r < nr; r++) {
                    double qx = px + nx * off[r], qz = pz + nz * off[r];
                    if (qx <= X0 + lo || qx >= X0 + tin_ts - lo || qz <= Z0 + lo || qz >= Z0 + tin_ts - lo) continue;   /* (inside it; the edges have their own) */
                    tp_put(qx, qz);
                }
                if (L <= 1 && C->slope <= 0) {   /* a fall's foot: points out into its pool (the apron's round, whatever the pool's mesh); an overhang's: round its landing */
                    int fk0;
                    if (tin_fall_cov(px, pz, nx, nz, &fk0) > 0 && (fk0 & 15) == 2)
                        for (r = (C->over > 0 ? -2 : 1); r <= 3; r++) {
                            double ao = APRON_C(C) + APRON_R(C) * r / 3 + 0.05, qx = px - nx * ao, qz = pz - nz * ao;
                            if (ao < 0.3) continue;
                            if (qx <= X0 + lo || qx >= X0 + tin_ts - lo || qz <= Z0 + lo || qz >= Z0 + tin_ts - lo) continue;
                            tp_put(qx, qz);
                        }
                }
            }
        }
    }
}
/* the cliffs crossing an edge (from (x0, z0) along (dx, dz), TIN_T cells): a row's point each, along it. The same
   for both tiles that share it (a cliff crossing it is in both their lists: either's will do) */
static int cliff_edge(int L, int x0, int z0, int dx, int dz, double *pt) {
    double mx = x0 + dx * tin_ts / 2.0 + dz * 0.5, mz = z0 + dz * tin_ts / 2.0 + dx * 0.5;
    const uint8_t *cll; int cln = cl_get(mx, mz, &cll), q, k, np = 0;
    for (q = 0; q < cln; q++) {
        const cliff_t *C = &cliffs[cll[q]];
        double off[CL_ROWMAX];
        int nr = cl_rows(C, L, off), r;
        for (k = 0; k + 1 < C->n; k++) {
            double ax = wnear(C->x[k], x0 + dx * tin_ts / 2.0), az = wnear(C->z[k], z0 + dz * tin_ts / 2.0), sx = C->x[k + 1] - C->x[k], sz = C->z[k + 1] - C->z[k];
            double den = sx * dz - sz * dx, u, v, sn;
            if (fabs(den) < 1e-12) continue;
            /* the edge (x0, z0) + v (dx, dz), v 0..TIN_T; the segment a + u s, u 0..1 */
            u = ((x0 - ax) * dz - (z0 - az) * dx) / den;
            v = ((x0 - ax) * sz - (z0 - az) * sx) / den;
            if (u < 0 || u > 1) continue;
            sn = fabs(den) / sqrt(sx * sx + sz * sz);   /* |sin| of the crossing */
            if (sn < 0.2) sn = 0.2;
            for (r = 0; r < nr && np < 48; r++) {        /* (the offsets symmetric: either way along the edge) */
                double w = v + off[r] / sn;
                if (w > 0.05 && w < tin_ts - 0.05) pt[np++] = w;
            }
        }
    }
    return np;
}
/* (testing: a cliff's left side's cells raised D height units at the line, less to none W cells off) */
static void cliff_raise(const cliff_t *C, double D, double W) {
    double x0 = 1e9, x1 = -1e9, z0 = 1e9, z1 = -1e9;
    int k, x, z, n = 0;
    for (k = 0; k < C->n; k++) {
        if (C->x[k] < x0) x0 = C->x[k];
        if (C->x[k] > x1) x1 = C->x[k];
        if (C->z[k] < z0) z0 = C->z[k];
        if (C->z[k] > z1) z1 = C->z[k];
    }
    for (z = (int)floor(z0 - W); z <= (int)ceil(z1 + W); z++)
        for (x = (int)floor(x0 - W); x <= (int)ceil(x1 + W); x++) {
            double d, nx, nz;
            int side, h;
            if (!cliff_near(x, z, W, &d, &side, &nx, &nz) || side < 0) continue;
            h = CELL(hraw, x, z) + (int)lrint(D * (1 - d / W));
            height_set(x, z, h > 250 ? 250 : h);
            n++;
        }
    for (z = (int)floor(z0 - W) - 1; z <= (int)ceil(z1 + W) + 1; z++)
        for (x = (int)floor(x0 - W) - 1; x <= (int)ceil(x1 + W) + 1; x++) cell_rebake(x, z, 0);
    fprintf(stderr, "cliff: %d points, %d cells raised\n", C->n, n);
}
/* ---- the overhangs: a cliff's lip (John, 2026-11-11: "do the overhangs") ----
 * The height map holds one surface at a place, so an overhang is its own strip, made from its cliff's line:
 * a cliff of overhang d (cells) has, along its top edge, a lip: its top the top's ground carried out over the
 * low side to d past the line (the top's material, at the top's height: the top's edge row is its inner edge,
 * so no seam), its front a short drop there (LIP_T cells, rock), and its underside back up into the face
 * (sloping, rock, dark: it faces down). It tapers to nothing over the line's last 1.5 x d cells (2 at least). Every
 * triangle both ways round (each surface is seen from its side only: the top from above, the underside from
 * under it). The core: an object's triangles, its vertices from the line (3 B each, as the mesh's) */
#define LIP_T 0.5                                         /* the lip's front, cells */
#define LIP_END 2.0                                       /* its taper at the line's ends, cells (at least: 1.5 x the overhang; 2 for a 4-cell lip was a block) */
static double lip_reach(const cliff_t *C, double s) {     /* an overhang's depth at s along its line, cells */
    double len = 0, te = fmax(LIP_END, 1.5 * C->over), tp;
    int k;
    if (C->over <= 0) return 0;
    if (cl_closed(C)) return C->over;
    for (k = 0; k + 1 < C->n; k++) len += hypot(C->x[k + 1] - C->x[k], C->z[k + 1] - C->z[k]);
    tp = fmin(1.0, fmin(s / te, (len - s) / te));
    if (tp < 0) tp = 0;
    return C->over * tp * tp * (3 - 2 * tp);
}
static void fv_quad(const camera *c, double P[4][3], const int *mw, int m, int s, stats *st);
#define LIP_STEP 1.0                                      /* its pieces along the line, cells */
static long lip_tris;
static int lip_light(double nx, double ny, double nz, int m) {   /* as tin_light: the fixed sun on its normal */
    double sl = sqrt(0.55 * 0.55 + 0.75 * 0.75 + 0.35 * 0.35), l;
    if (opt_flatground && !FG_DULL(m)) return opt_flatlevel;
    l = (-0.55 * nx + 0.75 * ny - 0.35 * nz) / sl / (sqrt(nx * nx + ny * ny + nz * nz) + 1e-12);
    return (int)lrint((l < 0 ? 0 : l) * 40);
}
static void lip_quad(const camera *c, const double *P0, const double *P1, const double *P2, const double *P3, int m, int s, stats *st) {
    vtx v[4];
    int k;
    for (k = 0; k < 4; k++) {
        const double *p = k == 0 ? P0 : k == 1 ? P1 : k == 2 ? P2 : P3;
        v[k] = transform_q(c, (i64)llround(p[0] * 256), (i64)llround(p[2] * 256), (i64)llround(p[1] * 256));
        v[k].mw = (m >> 8) * 256;                        /* (a blend's share: the curtain's streaks, a stream's) */
    }
    cur_land = 1; cur_sea = 0;
    { vtx a = v[0], b = v[1], q = v[2]; triangle(&a, &b, &q, m, s, st); }   /* both ways round */
    { vtx a = v[0], b = v[2], q = v[1]; triangle(&a, &b, &q, m, s, st); }
    { vtx a = v[0], b = v[2], q = v[3]; triangle(&a, &b, &q, m, s, st); }
    { vtx a = v[0], b = v[3], q = v[2]; triangle(&a, &b, &q, m, s, st); }
    cur_land = 0;
    lip_tris += 4;
}
static void cliff_lips(const camera *c, stats *st) {
    int i, k;
    double camx = c->x / 256.0, camz = c->z / 256.0;
    for (i = 0; i < ncliff; i++) {
        const cliff_t *C = &cliffs[i];
        double len = 0, sacc = 0, x0 = 1e9, x1 = -1e9, z0 = 1e9, z1 = -1e9, ox, oz, prev[4][3] = { { 0 } };
        int have = 0, top_m = 4, pfall = 0, cfall = 0;
        if (C->over <= 0 || C->n < 2 || C->slope > 0) continue;   /* (an overhang on a straight one only) */
        for (k = 0; k + 1 < C->n; k++) len += hypot(C->x[k + 1] - C->x[k], C->z[k + 1] - C->z[k]);
        for (k = 0; k < C->n; k++) { x0 = fmin(x0, C->x[k]); x1 = fmax(x1, C->x[k]); z0 = fmin(z0, C->z[k]); z1 = fmax(z1, C->z[k]); }
        ox = floor((camx - (x0 + x1) / 2) / GN + 0.5) * GN; oz = floor((camz - (z0 + z1) / 2) / GN + 0.5) * GN;   /* (where it lies in the wrapping world) */
        st->blocks++; st->sram += 2;
        if (opt_cull && box_out(c, (int)floor(x0 + ox - C->over - 1), (int)ceil(x1 + ox + C->over + 1), (int)floor(z0 + oz - C->over - 1), (int)ceil(z1 + oz + C->over + 1), 0, 255)) continue;
        for (k = 0; k + 1 < C->n; k++) {
            double ax = C->x[k], az = C->z[k], dx = C->x[k + 1] - ax, dz = C->z[k + 1] - az, l = hypot(dx, dz);
            int n, j;
            if (l < 1e-9) continue;
            n = (int)ceil(l / LIP_STEP);
            for (j = (k ? 1 : 0); j <= n; j++) {
                double u = (double)j / n, px = ax + u * dx, pz = az + u * dz, s = sacc + u * l, nx, nz, tp, d, ht, hb, hu, cur[4][3];
                int on;
                /* its normal toward the top: the segment's left, averaged with the next one's at a joint */
                nx = -dz / l; nz = dx / l;
                if (j == n && k + 2 < C->n) {
                    double ex = C->x[k + 2] - C->x[k + 1], ez = C->z[k + 2] - C->z[k + 1], el = hypot(ex, ez);
                    if (el > 1e-9) { nx = (nx - ez / el) / 2; nz = (nz + ex / el) / 2; tp = hypot(nx, nz); nx /= tp; nz /= tp; }
                }
                if (((j == 0 && k == 0) || (j == n && k + 2 == C->n)) && cl_closed(C)) {   /* (a loop's first and last: the joint of its last segment and its first) */
                    double ex = C->x[1] - C->x[0], ez = C->z[1] - C->z[0], el = hypot(ex, ez), fx = C->x[C->n - 1] - C->x[C->n - 2], fz = C->z[C->n - 1] - C->z[C->n - 2], fl2 = hypot(fx, fz);
                    if (el > 1e-9 && fl2 > 1e-9) { nx = (-ez / el - fz / fl2) / 2; nz = (ex / el + fx / fl2) / 2; tp = hypot(nx, nz); if (tp > 1e-9) { nx /= tp; nz /= tp; } }
                }
                {   double te = fmax(LIP_END, 1.5 * C->over); tp = cl_closed(C) ? 1.0 : fmin(1.0, fmin(s / te, (len - s) / te)); tp = tp * tp * (3 - 2 * tp); }   /* (smooth; a loop: no ends) */
                d = C->over * (tp < 0 ? 0 : tp);
                ht = cliff_h(px + nx * CL_EPS, pz + nz * CL_EPS, &on);   /* the top's edge row's height */
                hb = cliff_h(px - nx * CL_EPS, pz - nz * CL_EPS, &on);   /* the foot's */
                hu = ht - (LIP_T + 0.8 * d) * 256.0 / HS * (tp < 0 ? 0 : tp);   /* where the underside meets the face */
                if (hu < hb + 1) hu = hb + 1;
                if (hu > ht) hu = ht;
                cur[0][0] = px + nx * CL_EPS + ox; cur[0][2] = pz + nz * CL_EPS + oz; cur[0][1] = ht;   /* the top's edge */
                cur[1][0] = px - nx * d + ox; cur[1][2] = pz - nz * d + oz; cur[1][1] = ht;               /* the lip's edge */
                cur[2][0] = cur[1][0]; cur[2][2] = cur[1][2]; cur[2][1] = ht - LIP_T * 256.0 / HS * (tp < 0 ? 0 : tp);   /* under its front */
                if (cur[2][1] < hu) cur[2][1] = hu;
                cur[3][0] = px + nx * CL_EPS + ox; cur[3][2] = pz + nz * CL_EPS + oz; cur[3][1] = hu;   /* the underside at the face (its top side: into the rock, behind the face; at its foot's side a hairline opened, seen edge on) */
                if (j == 0 && k == 0) {                     /* (the top's material: its class a cell in) */
                    int cl = CELL(ncl[0], (int)floor(px + nx * 1.0), (int)floor(pz + nz * 1.0));
                    top_m = cl <= 2 ? 4 : cl;
                    if (top_m == 7) top_m = 7 | 8 << 4 | 4 << 8;
                }
                cfall = tin_fall_at(px, pz, nx, nz, 0);       /* (the top's stream at this sample: a fall off the lip) */
                if ((cfall & 15) == 11) cfall = 11 | 13 << 4 | 6 << 8;
                if (have) {
                    double e1[3], e2[3], nn[3];
                    int q;
                    /* the top: (prev 0, cur 0, cur 1, prev 1); its normal up */
                    for (q = 0; q < 3; q++) { e1[q] = cur[0][q] - prev[0][q]; e2[q] = prev[1][q] - prev[0][q]; }
                    e1[1] *= HS / 256.0; e2[1] *= HS / 256.0;
                    nn[0] = e1[1] * e2[2] - e1[2] * e2[1]; nn[1] = e1[2] * e2[0] - e1[0] * e2[2]; nn[2] = e1[0] * e2[1] - e1[1] * e2[0];
                    if (nn[1] < 0) { nn[0] = -nn[0]; nn[1] = -nn[1]; nn[2] = -nn[2]; }
                    if (d > 1e-3 || prev[1][0] != prev[0][0]) {
                        if (pfall && cfall) { cur_flow = is_lava(cfall & 15) ? 3 : 1; cur_fdx = 0; cur_fdy = 1; cur_fsp = is_lava(cfall & 15) ? LAVA_SLOW(4) : 4; }   /* (the stream on its top, toward the edge) */
                        lip_quad(c, prev[0], cur[0], cur[1], prev[1], pfall && cfall ? (is_lava(cfall & 15) ? flow_mat(11) : 2 | 1 << 4 | 5 << 8) : top_m,
                                 pfall && cfall ? (is_lava(cfall & 15) ? 0 : 22) : lip_light(nn[0], nn[1], nn[2], top_m & 15), st);
                        cur_flow = 0;
                        /* the front: (prev 1, cur 1, cur 2, prev 2), facing out over the low side */
                        {   /* (as a cliff's face, r3d_ref.c flow 5: the top's ground over its edge, the rock under; no foot's shade: it is 2 units tall) */
                            double P[4][3];
                            int mwq[4], e;
                            memcpy(P[0], prev[1], sizeof P[0]); memcpy(P[1], cur[1], sizeof P[0]); memcpy(P[2], cur[2], sizeof P[0]); memcpy(P[3], prev[2], sizeof P[0]);
                            for (e = 0; e < 4; e++) mwq[e] = (int)lrint((P[e][1] < 0 ? 0 : P[e][1] > 250 ? 250 : P[e][1]) * 64);
                            cur_flow = 5; cur_fsp = (int)lrint(ht < 0 ? 0 : ht > 250 ? 250 : ht); cur_fdx = 0; cur_fdy = 0;
                            fv_quad(c, P, mwq, (C->mat & 15) | (top_m & 15) << 4, lip_light(-nx, 0.05, -nz, C->mat), st);
                            cur_flow = 0;
                        }
                        /* the underside: (prev 2, cur 2, cur 3, prev 3), facing down */
                        lip_quad(c, prev[2], cur[2], cur[3], prev[3], C->mat, AMB + 2, st);
                        if (pfall && cfall && !opt_fallvol) {       /* the curtain: the stream off the lip's edge, see-through, to the ground under it (-fallvol: the sheet, fv_run) */
                            double g0[3], g1[3];
                            int on2;
                            g0[0] = prev[1][0]; g0[2] = prev[1][2]; g0[1] = cliff_h(prev[1][0] - ox, prev[1][2] - oz, &on2);
                            g1[0] = cur[1][0]; g1[2] = cur[1][2]; g1[1] = cliff_h(cur[1][0] - ox, cur[1][2] - oz, &on2);
                            cur_a = 11; cur_pat = 6;
                            cur_flow = is_lava(cfall & 15) ? 3 : 1; cur_fdx = 0; cur_fdy = 1; cur_fsp = is_lava(cfall & 15) ? LAVA_SLOW(10) : 10;
                            lip_quad(c, prev[1], cur[1], g1, g0, is_lava(cfall & 15) ? 13 | 11 << 4 | 10 << 8 : cfall, is_lava(cfall & 15) ? 0 : 22, st);
                            cur_flow = 0; cur_a = 16; cur_pat = 0;
                        }
                    }
                }
                memcpy(prev, cur, sizeof prev);
                pfall = cfall;
                have = 1;
                st->sram += 3 * 4;                          /* (its four vertices) */
            }
            sacc += l;
        }
    }
}
/* ---- a fall with volume (-fallvol; John, 2026-11-11: "give the lava and water some volume down the flow ... so
 * when it falls it falls with volume") ---- The fall was paint on the cliff's face. Now also a sheet standing off
 * it: over the lip (a cap from the top's edge), then FV_NR rows down. Water leaves the lip and arcs out (its
 * distance from the face: its thickness + its throw x sqrt(the drop's part): a thrown stream); lava hugs the face,
 * thick, a bulge at its middle. The sheet's distance scaled by the stream's cover (0 at the stream's sides): it
 * closes onto the face there, its sides the turned quads (bluer, the lava's more crust: the thickness seen). Both
 * ways round. 4 x (FV_NR + 1) triangles a half cell of the fall's width */
#define FV_NR 5
static long fv_tris;
typedef struct { double d[3]; int a, b; } fvsway;         /* a corner's sway (cells, units a unit of the wave) and its phases */
static const fvsway *fv_sw;                              /* (fv_run's: the four corners' of the quad it gives fv_quad; NULL none) */
static void fv_quad(const camera *c, double P[4][3], const int *mw, int m, int s, stats *st) {
    vtx v[4];
    int k;
    for (k = 0; k < 4; k++) {
        if (fv_sw) v[k] = wv_vertex(c, (i64)llround(P[k][0] * 256), (i64)llround(P[k][2] * 256), (i64)llround(P[k][1] * 256),
                                    (int)lrint(fv_sw[k].d[0] * 256), (int)lrint(fv_sw[k].d[2] * 256), (int)lrint(fv_sw[k].d[1] * 256), fv_sw[k].a, fv_sw[k].b);
        else v[k] = transform_q(c, (i64)llround(P[k][0] * 256), (i64)llround(P[k][2] * 256), (i64)llround(P[k][1] * 256));
        v[k].mw = mw[k];
    }
    cur_land = 1; cur_sea = 0;
    { vtx a = v[0], b = v[1], q = v[2]; triangle(&a, &b, &q, m, s, st); }
    { vtx a = v[0], b = v[2], q = v[1]; triangle(&a, &b, &q, m, s, st); }
    { vtx a = v[0], b = v[2], q = v[3]; triangle(&a, &b, &q, m, s, st); }
    { vtx a = v[0], b = v[3], q = v[2]; triangle(&a, &b, &q, m, s, st); }
    cur_land = 0;
    fv_tris += 4;
}
/* (John, 2026-11-11: "The lava does not align on the right side. Also, yes, do depth driven thickness. The falls
   are also very boxy": the sheet was the stream's width and a cell more each side, its top at the banks' height
   there (over the notch's sides), flat-fronted with side walls, its thickness one number. Now a run of the line
   with the stream above is one fall:
   - FV_NARROW of the run's width, about its middle (inside the notch: its top the stream's own);
   - its section round: its distance from the face x sqrt(1 - e^2), e -1..1 across it: no side walls, its edges on
     the face, darker by the same roundness;
   - its width by the drop: water necks in to FV_NECK at its foot, lava spreads to FV_SPREAD;
   - lava rounds over the lip (thin at the top, full a quarter down);
   - its thickness by the channel's depth (the banks just past the run's ends over the stream at its middle, in
     cells): x (FV_D0 + FV_DK x the depth), FV_D0 to FV_DMAX: a brook a film, a deep channel a body of water.
   The painted fall on the face is not made with it: the rock behind) */
#define FV_NARROW 0.8
#define FV_NECK 0.8
#define FV_SPREAD 1.12
#define FV_WAVW 0.13                                     /* its sides' waver, cells: water, lava */
#define FV_WAVL 0.12   /* (0.22, 0.26: John, "Could it waver a little less?") */
#define FV_D0 0.6
#define FV_DK 1.6
#define FV_DMAX 2.2
static void cl_at(const cliff_t *C, double s, double *x, double *z, double *nx, double *nz) {   /* the line at s along it */
    int k;
    for (k = 0; k + 1 < C->n; k++) {
        double dx = C->x[k + 1] - C->x[k], dz = C->z[k + 1] - C->z[k], l = hypot(dx, dz);
        if (l < 1e-9) continue;
        if (s <= l || k + 2 == C->n) { *x = C->x[k] + dx * s / l; *z = C->z[k] + dz * s / l; *nx = -dz / l; *nz = dx / l; return; }
        s -= l;
    }
    *x = C->x[0]; *z = C->z[0]; *nx = 0; *nz = 1;
}
static void fv_run(const camera *c, const cliff_t *C, double sa, double sb, int lava, double ox, double oz, stats *st) {
    static const double FT[FV_NR + 1] = { 0, 0.08, 0.25, 0.45, 0.7, 1 };
    /* (off an overhang: John, 2026-11-11, "I would also like for water and lava to fall off of overhangs": the sheet
       leaves the lip's edge (lip_reach out from the line), falls free to the ground under it, and has a back (the
       face is not behind it): the same rows, behind the edge by 0.4 of its thickness, darker: a lens across) */
    double bprev[FV_NR + 2][3] = { { 0 } };
    int bpmw[FV_NR + 2] = { 0 };
    double fph = fmod(C->x[0] * 1.7 + C->z[0] * 2.3 + sa * 0.9, 6.28318), fan = lava ? 0 : anim_t * 0.22;   /* (lava's sides don't move: John, 2026-11-11, "The waver works for water but not the lava": thick rock, its outline uneven but still) */   /* (its edges' waver: this fall's own, running down it) */
    double mid = (sa + sb) / 2, half = (sb - sa) / 2 * FV_NARROW, prev[FV_NR + 2][3] = { { 0 } }, pwv = 0, thick;
    int ns = (int)ceil(2 * half / 0.4), i, r, pmw[FV_NR + 2] = { 0 }, on;
    fvsway psw[FV_NR + 2], pbsw[FV_NR + 2];
    (void)fan;
    memset(psw, 0, sizeof psw); memset(pbsw, 0, sizeof pbsw);
    if (ns < 4) ns = 4;
    if (half < 0.2) return;
    {   /* the channel's depth: the banks past its ends over the stream at its middle */
        double x, z, nx, nz, hm, ha, hb, dep;
        cl_at(C, mid, &x, &z, &nx, &nz); hm = cliff_h(x + nx * 0.6, z + nz * 0.6, &on);
        cl_at(C, sa - 0.7, &x, &z, &nx, &nz); ha = cliff_h(x + nx * 0.6, z + nz * 0.6, &on);
        cl_at(C, sb + 0.7, &x, &z, &nx, &nz); hb = cliff_h(x + nx * 0.6, z + nz * 0.6, &on);
        dep = ((ha > hb ? ha : hb) - hm) * HS / 256.0;
        thick = FV_D0 + FV_DK * (dep < 0 ? 0 : dep);
        if (thick > FV_DMAX) thick = FV_DMAX;
        if (getenv("FVDBG")) fprintf(stderr, "fall: width %.2f, channel depth %.2f cells, thickness x %.2f%c", sb - sa, dep, thick, 10);
    }
    cur_fdx = 0; cur_fdy = 1; cur_fsp = lava ? LAVA_SLOW(10) : 10;
    for (i = 0; i <= ns; i++) {
        double e = -1 + 2.0 * i / ns, w = sqrt(fmax(0, 1 - e * e)), px, pz, nx, nz, ht, cur[FV_NR + 2][3];
        int mw[FV_NR + 2];
        cl_at(C, mid + e * half, &px, &pz, &nx, &nz);
        ht = cliff_h(px + nx * CL_EPS, pz + nz * CL_EPS, &on);
        double d0 = lip_reach(C, mid + e * half), bcur[FV_NR + 2][3], wk = 0;
        int bmw[FV_NR + 2], wa = 0, wb = 0;
        fvsway csw[FV_NR + 2], bsw[FV_NR + 2];
        memset(csw, 0, sizeof csw); memset(bsw, 0, sizeof bsw);
        cur[0][0] = px - nx * (d0 > 0 ? d0 : -CL_EPS) + ox; cur[0][2] = pz - nz * (d0 > 0 ? d0 : -CL_EPS) + oz; cur[0][1] = ht;   /* the top's edge (an overhang: its lip's) */
        mw[0] = lava ? (int)lrint((13 - 5 * (1 - w)) * 256) : (int)lrint(FALL_TOP * 256 * (0.35 + 0.65 * w));
        memcpy(bcur[0], cur[0], sizeof bcur[0]); bmw[0] = lava ? mw[0] - 4 * 256 : mw[0] / 2;
        for (r = 0; r <= FV_NR; r++) {
            double t = FT[r], lat = lava ? 1 + (FV_SPREAD - 1) * t : 1 + (FV_NECK - 1) * t, qx, qz, qnx, qnz, out, oo, hf, sh;
            {   /* its outline uneven (John, 2026-11-11: "make the fall less straight-sided"): each side in and out down the drop, two
                   waves, its own each side, none at the lip (the notch holds it), running down with the flow; the middle still */
                double ph = fph + (e < 0 ? 0 : 2.4), k = fmin(1, t * 3) * e * fabs(e) * (lava ? FV_WAVL : FV_WAVW);
                /* (water: the row's place is its still one, and it sways by wv_vertex's rule: k cells along the line a unit
                   of the wave, its phases the row's; lava: where the wave puts it, still) */
                wk = lava ? 0 : k; wa = (int)lrint((7.0 * t + ph) * (128 / M_PI)) & 255; wb = (int)lrint((15.0 * t + 2.3 * ph) * (128 / M_PI)) & 255;
                lat = e * half * lat + (lava ? k * (sin(7.0 * t + ph) + 0.55 * sin(15.0 * t + 2.3 * ph)) : 0);
            }
            cl_at(C, mid + lat, &qx, &qz, &qnx, &qnz);
            out = lava ? (opt_fvlava * thick * (0.35 + 0.65 * sqrt(fmin(1, t / 0.25)) + 0.2 * sin(M_PI * t)) + 0.25 * t) * w
                       : (opt_fvwater * thick + opt_fvreach * sqrt(t)) * w;
            out += d0;
            oo = out > CL_EPS * 1.5 ? out : CL_EPS * 1.5;
            hf = cliff_h(qx - qnx * oo, qz - qnz * oo, &on);
            cur[r + 1][0] = qx - qnx * out + ox; cur[r + 1][2] = qz - qnz * out + oz; cur[r + 1][1] = ht - (ht - hf) * t;
            if (d0 > 0) {                                  /* its back */
                double ob = d0 - 0.4 * (lava ? opt_fvlava : opt_fvwater) * thick * w * fmin(1, t / 0.12), hb2;
                if (ob < CL_EPS * 1.5) ob = CL_EPS * 1.5;
                hb2 = cliff_h(qx - qnx * ob, qz - qnz * ob, &on);
                bcur[r + 1][0] = qx - qnx * ob + ox; bcur[r + 1][2] = qz - qnz * ob + oz; bcur[r + 1][1] = ht - (ht - hb2) * t;
            }
            {   /* its sway: where a unit of the wave would put it, less where it is */
                fvsway *W = &csw[r + 1], *B = &bsw[r + 1];
                memset(W, 0, sizeof *W); memset(B, 0, sizeof *B);
                W->a = B->a = wa; W->b = B->b = wb;
                if (wk != 0) {
                    double q2x, q2z, q2nx, q2nz, hf2;
                    int on2;
                    cl_at(C, mid + lat + wk, &q2x, &q2z, &q2nx, &q2nz);
                    hf2 = cliff_h(q2x - q2nx * oo, q2z - q2nz * oo, &on2);
                    W->d[0] = q2x - q2nx * out + ox - cur[r + 1][0]; W->d[2] = q2z - q2nz * out + oz - cur[r + 1][2]; W->d[1] = ht - (ht - hf2) * t - cur[r + 1][1];
                    if (d0 > 0) {
                        double ob = d0 - 0.4 * opt_fvwater * thick * w * fmin(1, t / 0.12), hb3;
                        if (ob < CL_EPS * 1.5) ob = CL_EPS * 1.5;
                        hb3 = cliff_h(q2x - q2nx * ob, q2z - q2nz * ob, &on2);
                        B->d[0] = q2x - q2nx * ob + ox - bcur[r + 1][0]; B->d[2] = q2z - q2nz * ob + oz - bcur[r + 1][2]; B->d[1] = ht - (ht - hb3) * t - bcur[r + 1][1];
                    }
                }
            }
            sh = lava ? 13 + (8 - 13) * t - 5 * (1 - w) : (FALL_TOP + (FALL_FOOT - FALL_TOP) * t) * (0.35 + 0.65 * w);
            mw[r + 1] = (int)lrint((sh < 0 ? 0 : sh) * 256);
            bmw[r + 1] = lava ? (mw[r + 1] > 4 * 256 ? mw[r + 1] - 4 * 256 : 0) : mw[r + 1] / 2;
        }
        if (i) {
            for (r = 0; r <= FV_NR; r++) {
                double P[4][3];
                int q[4];
                memcpy(P[0], prev[r], sizeof P[0]); memcpy(P[1], cur[r], sizeof P[0]); memcpy(P[2], cur[r + 1], sizeof P[0]); memcpy(P[3], prev[r + 1], sizeof P[0]);
                q[0] = pmw[r]; q[1] = mw[r]; q[2] = mw[r + 1]; q[3] = pmw[r + 1];
                cur_flow = lava ? 3 : (w < 0.9 || pwv < 0.9) ? 1 : 2;   /* (the crest: its front only) */
                { fvsway S4[4]; S4[0] = psw[r]; S4[1] = csw[r]; S4[2] = csw[r + 1]; S4[3] = psw[r + 1]; fv_sw = S4;
                  fv_quad(c, P, q, lava ? 13 | 11 << 4 | 8 << 8 : 2 | 12 << 4 | 8 << 8, lava ? 0 : 22, st); fv_sw = NULL; }
                if (d0 > 0 && r) {                         /* (its back: under the lip's edge down) */
                    memcpy(P[0], bprev[r], sizeof P[0]); memcpy(P[1], bcur[r], sizeof P[0]); memcpy(P[2], bcur[r + 1], sizeof P[0]); memcpy(P[3], bprev[r + 1], sizeof P[0]);
                    q[0] = bpmw[r]; q[1] = bmw[r]; q[2] = bmw[r + 1]; q[3] = bpmw[r + 1];
                    cur_flow = lava ? 3 : 1;
                    { fvsway S4[4]; S4[0] = pbsw[r]; S4[1] = bsw[r]; S4[2] = bsw[r + 1]; S4[3] = pbsw[r + 1]; fv_sw = S4;
                      fv_quad(c, P, q, lava ? 13 | 11 << 4 | 8 << 8 : 2 | 12 << 4 | 8 << 8, lava ? 0 : 22, st); fv_sw = NULL; }
                }
            }
            cur_flow = 0;
        }
        memcpy(prev, cur, sizeof prev); memcpy(pmw, mw, sizeof pmw); pwv = w;
        memcpy(bprev, bcur, sizeof bprev); memcpy(bpmw, bmw, sizeof bpmw);
        memcpy(psw, csw, sizeof psw); memcpy(pbsw, bsw, sizeof pbsw);
    }
}
static void cliff_fallvol(const camera *c, stats *st) {
    int i, k;
    double camx = c->x / 256.0, camz = c->z / 256.0;
    for (i = 0; i < ncliff; i++) {
        const cliff_t *C = &cliffs[i];
        double x0 = 1e9, x1 = -1e9, z0 = 1e9, z1 = -1e9, ox, oz, len = 0, s, sa = 0;
        int pk = 0;
        if (C->slope > 0 || C->n < 2) continue;                /* (an overhang too: off its lip) */
        for (k = 0; k < C->n; k++) { x0 = fmin(x0, C->x[k]); x1 = fmax(x1, C->x[k]); z0 = fmin(z0, C->z[k]); z1 = fmax(z1, C->z[k]); }
        for (k = 0; k + 1 < C->n; k++) len += hypot(C->x[k + 1] - C->x[k], C->z[k + 1] - C->z[k]);
        ox = floor((camx - (x0 + x1) / 2) / GN + 0.5) * GN; oz = floor((camz - (z0 + z1) / 2) / GN + 0.5) * GN;
        if (opt_cull && box_out(c, (int)floor(x0 + ox - 3), (int)ceil(x1 + ox + 3), (int)floor(z0 + oz - 3), (int)ceil(z1 + oz + 3), 0, 255)) continue;
        for (s = 0; s <= len + 0.25; s += 0.25) {             /* the runs of the line with a stream above: a fall each */
            double px, pz, nx, nz;
            int fk = 0, kind = 0;
            if (s <= len) { cl_at(C, s, &px, &pz, &nx, &nz); fk = tin_fall_at(px, pz, nx, nz, 0); kind = fk ? ((fk & 15) == 2 ? 1 : 2) : 0; }
            if (kind != pk) {
                if (pk) fv_run(c, C, sa - 0.125, s - 0.125, pk == 2, ox, oz, st);
                sa = s;
            }
            pk = kind;
        }
    }
}
/* ---- a fall's mist: at a waterfall's foot a low see-through sheet of white (as the clouds: dithered, thinning to
 * nothing at its top, its pattern stepping each two frames: it shimmers); where lava falls into water, a taller
 * one, slower: steam. Two triangles a cell of the fall's width, both ways round ---- */
static void mist_quad(const camera *c, const double *b0, const double *b1, double h0, double h1, int a0, int a1, stats *st) {
    vtx v[4];
    v[0] = transform_q(c, (i64)llround(b0[0] * 256), (i64)llround(b0[2] * 256), (i64)llround(b0[1] * 256)); v[0].al = a0;
    v[1] = transform_q(c, (i64)llround(b1[0] * 256), (i64)llround(b1[2] * 256), (i64)llround(b1[1] * 256)); v[1].al = a1;
    v[2] = transform_q(c, (i64)llround(b1[0] * 256), (i64)llround(b1[2] * 256), (i64)llround((b1[1] + h1) * 256)); v[2].al = 0;
    v[3] = transform_q(c, (i64)llround(b0[0] * 256), (i64)llround(b0[2] * 256), (i64)llround((b0[1] + h0) * 256)); v[3].al = 0;
    { vtx a = v[0], b = v[1], q = v[2]; triangle(&a, &b, &q, 12, 34, st); }
    { vtx a = v[0], b = v[2], q = v[1]; triangle(&a, &b, &q, 12, 34, st); }
    { vtx a = v[0], b = v[2], q = v[3]; triangle(&a, &b, &q, 12, 34, st); }
    { vtx a = v[0], b = v[3], q = v[2]; triangle(&a, &b, &q, 12, 34, st); }
}
static void cliff_mist(const camera *c, stats *st) {
    int i, k, terr0 = cur_terr;
    double camx = c->x / 256.0, camz = c->z / 256.0;
    for (i = 0; i < ncliff; i++) {
        const cliff_t *C = &cliffs[i];
        double x0 = 1e9, x1 = -1e9, z0 = 1e9, z1 = -1e9, ox, oz, pb[3] = { 0 }, ph = 0;
        int have = 0, pa = 0, pk = 0;
        if (C->slope > 0 || C->n < 2) continue;                /* (an overhang too: off its lip) */
        for (k = 0; k < C->n; k++) { x0 = fmin(x0, C->x[k]); x1 = fmax(x1, C->x[k]); z0 = fmin(z0, C->z[k]); z1 = fmax(z1, C->z[k]); }
        ox = floor((camx - (x0 + x1) / 2) / GN + 0.5) * GN; oz = floor((camz - (z0 + z1) / 2) / GN + 0.5) * GN;
        if (opt_cull && box_out(c, (int)floor(x0 + ox - 2), (int)ceil(x1 + ox + 2), (int)floor(z0 + oz - 2), (int)ceil(z1 + oz + 2), 0, 255)) continue;
        for (k = 0; k + 1 < C->n; k++) {
            double ax = C->x[k], az = C->z[k], dx = C->x[k + 1] - ax, dz = C->z[k + 1] - az, l = hypot(dx, dz), nx, nz;
            int n, j;
            if (l < 1e-9) continue;
            nx = -dz / l; nz = dx / l;
            n = (int)ceil(l);
            for (j = (k ? 1 : 0); j <= n; j++) {
                double u = (double)j / n, px = ax + u * dx, pz = az + u * dz, cv, cb[3], hh;
                int fk = 0, on, kind = 0, X = (int)floor(px - nx * 1.2), Z = (int)floor(pz - nz * 1.2), wet, al;
                cv = tin_fall_cov(px, pz, nx, nz, &fk);
                wet = (iw_at(X, Z) && CELL(mat, X, Z) >= 1 && CELL(mat, X, Z) <= 2) || CELL(hraw, X, Z) < SEA;   /* (water at its foot) */
                if (fk && cv > 0) kind = (fk & 15) == 2 ? 1 : 0;   /* (a waterfall's only: lava just flows, no steam, no spatter: John, 2026-11-11) */   /* a waterfall's mist; lava into water: steam */
                { double mo = (opt_fallvol ? opt_fvwater + opt_fvreach + 0.25 : 0.45) + C->over;   /* (in front of the sheet's foot; an overhang: under its lip's edge) */
                  cb[0] = px - nx * mo + ox; cb[2] = pz - nz * mo + oz; cb[1] = cliff_h(px - nx * mo, pz - nz * mo, &on); }
                hh = (kind == 2 ? 3.0 : 1.3) * 256.0 / HS * cv;
                al = (int)((kind == 2 ? 6 : 8) * 256 * cv);
                if (have && (kind || pk) && (!kind || !pk || kind == pk)) {
                    cur_terr = 0; cur_land = 0; cur_a = 16;
                    cur_pat = (anim_t >> ((kind | pk) == 2 ? 2 : 1)) & 15;
                    mist_quad(c, pb, cb, pk ? ph : 0, kind ? hh : 0, pk ? pa : 0, kind ? al : 0, st);
                    cur_pat = 0; cur_terr = terr0;
                }
                memcpy(pb, cb, sizeof pb); ph = hh; pa = al; pk = kind;
                have = 1;
            }
        }
    }
}
static double tin_h(double x, double z) { int on; return cliff_h(x, z, &on); }
/* ---- the roofs (see roof_t, r3d_ref.c): drawn as the lips are, an object's triangles made from its line ----
 * A station each ROOF_STEP cells along the passage; across it ROOF_NE pieces, e -1..1 (its right bank to its left):
 *   the top: the banks' heights (taken just past its edges, on the banks) straight across, + the crown x (1 - e^2);
 *            its edges CL_EPS past the banks' (a cliff's top row: no seam, as a lip's);
 *   the underside: its crown (the top's middle - the thickness, or the floor + the clearance), down by an arch to the
 *            banks (round: flat at the middle, steep at the walls; to 0.55 of the way to the floor, a half circle
 *            of its width at most);
 *   its two ends: the section closed, the cliffs' face look (the top's ground over its edge, the rock's strata).
 * A bridge's ends (t: its thickness given) are waisted: drawn in at the middle of the span. Every triangle both
 * ways round. 4 x ROOF_NE triangles a station, 2 x ROOF_NE an end */
#define ROOF_NE 6
#define ROOF_STEP 1.0
#define ROOF_MAXS 256
#define ROOF_CAMLEN 8.0                                  /* a roof this long is a tunnel to the camera (shorter: a bridge, the silhouette) */
#define ROOF_CAMD 5.5                                    /* the camera in a tunnel: cells behind, degrees up */
#define ROOF_CAME 12.0
#define ROOF_CAMEASE 0.14                                /* its ease, a frame */
#define ROOF_CAMAHEAD 5.0                                /* a tunnel's mouth this near ahead: the camera comes down */
typedef struct { double x, z, nx, nz, s; } rstn;
static long roof_tris;
static int roof_stations(const roof_t *Rf, rstn *S, int max) {
    int k, j, n, ns = 0;
    double sacc = 0;
    for (k = 0; k + 1 < Rf->n; k++) {
        double ax = Rf->x[k], az = Rf->z[k], dx = Rf->x[k + 1] - ax, dz = Rf->z[k + 1] - az, l = hypot(dx, dz);
        if (l < 1e-9) continue;
        n = (int)ceil(l / ROOF_STEP);
        for (j = (k ? 1 : 0); j <= n && ns < max; j++) {
            double u = (double)j / n, nx = -dz / l, nz = dx / l, t;
            if (j == n && k + 2 < Rf->n) {              /* a joint: the two segments' normals' mean */
                double ex = Rf->x[k + 2] - Rf->x[k + 1], ez = Rf->z[k + 2] - Rf->z[k + 1], el = hypot(ex, ez);
                if (el > 1e-9) { nx = (nx - ez / el) / 2; nz = (nz + ex / el) / 2; t = hypot(nx, nz); if (t > 1e-9) { nx /= t; nz /= t; } }
            }
            S[ns].x = ax + u * dx; S[ns].z = az + u * dz; S[ns].nx = nx; S[ns].nz = nz; S[ns].s = sacc + u * l; ns++;
        }
        sacc += l;
    }
    return ns;
}
/* the section at a point of the line (x, z; its left normal): the top's and the underside's heights at e across it.
   in: the banks taken this far along the line from the point (an end: inside it, off the face it ends at) */
static void roof_eval(const roof_t *Rf, double x, double z, double nx, double nz, double in, double e, double *top, double *und) {
    double bx = x + nz * in, bz = z - nx * in, w = Rf->half + 0.3;
    double hL = tin_h(bx + nx * w, bz + nz * w), hR = tin_h(bx - nx * w, bz - nz * w), hF = tin_h(bx, bz);
    double tc = (hL + hR) / 2 + Rf->crown, uc = Rf->thick > 0 ? tc - Rf->thick : hF + Rf->clear, drop, a;
    if (uc > tc - 2) uc = tc - 2;
    drop = fmin(0.55 * (uc - hF), 0.8 * Rf->half * 256.0 / HS);
    if (drop < 0) drop = 0;
    a = (1 - sqrt(fmax(0, 1 - 0.96 * e * e))) / 0.8;
    *top = hR + (hL - hR) * (1 + e) / 2 + Rf->crown * (1 - e * e);
    *und = uc - drop * a;
    if (*und > *top - 1) *und = *top - 1;
}
static TLS double roof_sp;                               /* (roof_at's: its stations' spacing there) */
static TLS double roof_pad, roof_end;                        /* (roof_at's: its sides this much wider; the point's distance from its nearer end) */
static int roof_at(double x, double z, double *top, double *und, double *len) {   /* a roof over (x, z): its top and underside there, its length */
    int i, k;
    for (i = 0; i < nroof; i++) {
        const roof_t *Rf = &roofs[i];
        double tot = 0, sacc = 0;
        for (k = 0; k + 1 < Rf->n; k++) tot += hypot(Rf->x[k + 1] - Rf->x[k], Rf->z[k + 1] - Rf->z[k]);
        for (k = 0; k + 1 < Rf->n; k++) {
            double ax = wnear(Rf->x[k], x), az = wnear(Rf->z[k], z), dx = Rf->x[k + 1] - Rf->x[k], dz = Rf->z[k + 1] - Rf->z[k], l = hypot(dx, dz), u, p;
            if (l < 1e-9) continue;
            u = ((x - ax) * dx + (z - az) * dz) / l;
            p = ((x - ax) * -dz + (z - az) * dx) / l;      /* (toward its left) */
            if (u >= 0 && u <= l && fabs(p) <= Rf->half + roof_pad) {
                double s = sacc + u, in = s < 0.2 ? 0.2 - s : s > tot - 0.2 ? tot - 0.2 - s : 0;
                roof_eval(Rf, ax + dx * u / l - (ax - Rf->x[k]), az + dz * u / l - (az - Rf->z[k]), -dz / l, dx / l, in, fmax(-1, fmin(1, p / Rf->half)), top, und);
                *len = tot; roof_end = fmin(s, tot - s); roof_sp = l / ceil(l / ROOF_STEP);
                return 1;
            }
            sacc += l;
        }
    }
    return 0;
}
/* the ground under a roof is in its shade: a triangle of the mesh with its middle under one (and under its top: the
   passage's floor, its walls) is baked darker: by ROOF_DK, and ROOF_DK0 of that in its first station's band from
   an end (the light let in). The passage's floor is flat (a few big triangles), so the mesh gets points under
   the roof: five across at each station along it (level 0; each second one at level 1): their rows are the
   bands' edges (a band's triangles one shade: by the middle's distance the two halves of a band differed, a
   sawtooth) */
#define ROOF_DK 0.62
#define ROOF_DK0 0.5
static int roof_dark(double x, double z, double h, int s) {
    double top, und, len, k;
    int r;
    if (!nroof) return s;
    roof_pad = 0.15; r = roof_at(x, z, &top, &und, &len); roof_pad = 0;
    if (!r || h > top - 1) return s;
    k = roof_end < roof_sp ? ROOF_DK0 : 1;
    return (int)lrint(s * (1 - ROOF_DK * k));
}
static int tp_put(double x, double z);
static void roof_points(int L, int X0, int Z0) {
    static rstn S[ROOF_MAXS];
    int i, j, e, step = L == 0 ? 1 : 2;
    double lo = 0.05;
    if (L > 1) return;
    for (i = 0; i < nroof; i++) {
        const roof_t *Rf = &roofs[i];
        int ns = roof_stations(Rf, S, ROOF_MAXS);
        for (j = 0; j < ns; j += step)
            for (e = -2; e <= 2; e++) {
                double qx = wnear(S[j].x + S[j].nx * e * 0.3 * Rf->half, X0 + tin_ts / 2), qz = wnear(S[j].z + S[j].nz * e * 0.3 * Rf->half, Z0 + tin_ts / 2);
                if (qx <= X0 + lo || qx >= X0 + tin_ts - lo || qz <= Z0 + lo || qz >= Z0 + tin_ts - lo) continue;
                if (cliff_excl(qx, qz)) continue;
                tp_put(qx, qz);
            }
    }
}
/* the camera and a tunnel (a roof ROOF_CAMLEN long or more; a bridge is left to the silhouette: the camera goes
   by it as if it weren't there). The camera is on a boom from what it follows (a cell over its feet), az round, e
   up, as objmock_cam's. roof_boom: how far along the boom is clear, to `want` at most: a point of it under a
   tunnel's roof must be over its top (0.3 cells) or under its underside (0.4): not in the rock.
   The rule (the walk's, FLY_PATH; the game's to be the same):
   - the pose is the open one (18 cells, 36 degrees) when its whole boom is clear, and no tunnel's mouth is just
     ahead (ROOF_CAMAHEAD cells); else the tunnel's (ROOF_CAMD cells, ROOF_CAME degrees: low behind it);
   - the pose eases to it (ROOF_CAMEASE a frame);
   - the boom is never longer than is clear at the angle it has (so on the way out it waits at the mouth until it
     is over the roof, then draws back) */
#define ROOF_CAMMIN 1.5
static double roof_boom(double hx, double hz, double hy, double az, double e, double want) {
    double a = az * 2 * M_PI / 1024, er = e * M_PI / 180, L, ok = 0, top, und, len;
    for (L = 0.25; L <= want + 1e-9; L += 0.25) {
        double px = hx + L * cos(er) * cos(a), pz = hz - L * cos(er) * sin(a), py = hy * HS / 256.0 + 1.0 + L * sin(er);
        if (roof_at(px, pz, &top, &und, &len) && len >= ROOF_CAMLEN && py >= und * HS / 256.0 - 0.4 && py <= top * HS / 256.0 + 0.3) break;
        ok = L;
    }
    return ok;
}
static int roof_topmat(double x, double z) {
    int cl = CELL(ncl[0], (int)floor(x), (int)floor(z)), m = cl <= 2 ? 4 : cl;
    return m == 7 ? 7 | 8 << 4 | 4 << 8 : m;
}
static void roofs_draw(const camera *c, stats *st) {
    static rstn S[ROOF_MAXS];
    int i, j, e, k;
    double camx = c->x / 256.0, camz = c->z / 256.0;
    for (i = 0; i < nroof; i++) {
        const roof_t *Rf = &roofs[i];
        int ns = roof_stations(Rf, S, ROOF_MAXS), mL, mR, pG[ROOF_NE + 1] = { 0 };
        double x0 = 1e9, x1 = -1e9, z0 = 1e9, z1 = -1e9, ox, oz, len, waist, pT[ROOF_NE + 1][3] = { { 0 } }, pU[ROOF_NE + 1][3] = { { 0 } };
        if (ns < 2) continue;
        len = S[ns - 1].s;
        for (k = 0; k < Rf->n; k++) { x0 = fmin(x0, Rf->x[k]); x1 = fmax(x1, Rf->x[k]); z0 = fmin(z0, Rf->z[k]); z1 = fmax(z1, Rf->z[k]); }
        ox = floor((camx - (x0 + x1) / 2) / GN + 0.5) * GN; oz = floor((camz - (z0 + z1) / 2) / GN + 0.5) * GN;
        st->blocks++; st->sram += 2;
        if (opt_cull && box_out(c, (int)floor(x0 + ox - Rf->half - 1), (int)ceil(x1 + ox + Rf->half + 1), (int)floor(z0 + oz - Rf->half - 1), (int)ceil(z1 + oz + Rf->half + 1), 0, 255)) continue;
        mL = roof_topmat(S[ns / 2].x + S[ns / 2].nx * (Rf->half + 1), S[ns / 2].z + S[ns / 2].nz * (Rf->half + 1));
        mR = roof_topmat(S[ns / 2].x - S[ns / 2].nx * (Rf->half + 1), S[ns / 2].z - S[ns / 2].nz * (Rf->half + 1));
        waist = Rf->thick > 0 ? fmin(0.2 * len, 0.7) : 0;
        for (j = 0; j < ns; j++) {
            const rstn *q = &S[j];
            double cT[ROOF_NE + 1][3], cU[ROOF_NE + 1][3], in = j == 0 ? 0.2 : j == ns - 1 ? -0.2 : 0;
            double gL = tin_gsh(q->x + q->nx * (Rf->half + 0.5), q->z + q->nz * (Rf->half + 0.5)), gR = tin_gsh(q->x - q->nx * (Rf->half + 0.5), q->z - q->nz * (Rf->half + 0.5));
            int cG[ROOF_NE + 1];
            for (e = 0; e <= ROOF_NE; e++) {
                double ee = -1 + 2.0 * e / ROOF_NE, off = ee * (Rf->half + (e == 0 || e == ROOF_NE ? CL_EPS : 0));
                double sh = j == 0 ? waist * (1 - ee * ee) : j == ns - 1 ? -waist * (1 - ee * ee) : 0, top, und;
                roof_eval(Rf, q->x, q->z, q->nx, q->nz, in, ee, &top, &und);
                cT[e][0] = cU[e][0] = q->x + q->nx * off + q->nz * sh + ox;
                cT[e][2] = cU[e][2] = q->z + q->nz * off - q->nx * sh + oz;
                cT[e][1] = top; cU[e][1] = und;
                cG[e] = (int)lrint((gR + (gL - gR) * e / ROOF_NE) * 256);
            }
            if (j) {
                /* (the top is flat across with no crown: one piece, or two where its banks' grounds differ; all of them at a waisted end) */
                int ts = Rf->crown == 0 && !(waist > 0 && (j == 1 || j == ns - 1)) ? (mL == mR ? ROOF_NE : ROOF_NE / 2) : 1;
                for (e = 0; e < ROOF_NE; e += ts) {
                    int m = e >= ROOF_NE / 2 ? mL : mR;
                    if ((m & 15) == 4 && opt_grassbake) {  /* (the grass: the banks' baked shade, across; as the mesh's) */
                        double P[4][3];
                        int g4[4] = { pG[e], cG[e], cG[e + ts], pG[e + ts] };
                        memcpy(P[0], pT[e], sizeof P[0]); memcpy(P[1], cT[e], sizeof P[0]); memcpy(P[2], cT[e + ts], sizeof P[0]); memcpy(P[3], pT[e + ts], sizeof P[0]);
                        fv_quad(c, P, g4, 4 | 5 << 4 | 8 << 8, lip_light(0, 1, 0, 4), st);
                    } else
                        lip_quad(c, pT[e], cT[e], cT[e + ts], pT[e + ts], m, lip_light(0, 1, 0, m & 15), st);
                    roof_tris += 4;
                }
                for (e = 0; e < ROOF_NE; e++) {
                    lip_quad(c, pU[e], cU[e], cU[e + 1], pU[e + 1], Rf->mat, AMB + 2, st);
                    roof_tris += 4;
                }
            }
            if (j == 0 || j == ns - 1)                    /* an end: the face's look */
                for (e = 0; e < ROOF_NE; e++) {
                    double P[4][3], tx = j == 0 ? -q->nz : q->nz, tz = j == 0 ? q->nx : -q->nx, ht = (cT[e][1] + cT[e + 1][1]) / 2;
                    int mwq[4], v, m = e >= ROOF_NE / 2 ? mL : mR;
                    memcpy(P[0], cT[e], sizeof P[0]); memcpy(P[1], cT[e + 1], sizeof P[0]); memcpy(P[2], cU[e + 1], sizeof P[0]); memcpy(P[3], cU[e], sizeof P[0]);
                    for (v = 0; v < 4; v++) mwq[v] = (int)lrint((P[v][1] < 0 ? 0 : P[v][1] > 250 ? 250 : P[v][1]) * 64);
                    cur_flow = 5; cur_fsp = (int)lrint(ht < 0 ? 0 : ht > 250 ? 250 : ht); cur_fdx = 0; cur_fdy = 0;
                    fv_quad(c, P, mwq, (Rf->mat & 15) | (m & 15) << 4, lip_light(tx, 0.05, tz, Rf->mat), st);
                    cur_flow = 0;
                    roof_tris += 4;
                }
            memcpy(pT, cT, sizeof pT); memcpy(pU, cU, sizeof pU); memcpy(pG, cG, sizeof pG);
            st->sram += 3 * 2 * (ROOF_NE + 1);
        }
    }
}
/* -lavadither (John, 2026-11-11: "measure the dither option on the volcano"): the lava's two (the crust 13, the hot
   glow 11) one class to the mesh, so their borders (the core's edge, every crack) make no edges; a vertex's hot
   share (the hot cells' part of the lava within a cell, smoothed) drawn as a dither of the two across the
   triangle, as the grass's and the sand's blend. Its cost: the hot core's edge and the cracks blurred to the
   vertices' spacing */
static int opt_lavadither = 0;
static float *tin_hotf;
static void tin_hblur(int x0, int z0, int x1, int z1) {
    int x, z, i, j;
    if (!tin_hotf) tin_hotf = malloc(sizeof *tin_hotf * GN * GN);
    for (z = z0; z <= z1; z++)
        for (x = x0; x <= x1; x++) {
            int nh = 0, nl = 0;
            for (j = -1; j <= 1; j++)
                for (i = -1; i <= 1; i++) { int k = CELL(ncl[0], x + i, z + j); nh += k == 11; nl += k == 11 || k == 13; }
            CELL(tin_hotf, x, z) = nl ? (float)nh / nl : 0.0f;
        }
}
/* -lavafringe (John, 2026-11-11: the emulator's volcano on the mesh "nerfed": the grid's flow had a scorched,
   dithered fringe fading into the grass; the mesh's a hard edge). The ground by the lava is scorched: a field, the
   lava's part of the 5 x 5 cells round a cell; a ground triangle with a corner in it is the crust dithered over its
   own material by the corners' shares, thinning out over ~2 cells. The mesh gets points in the band (the ground
   there is a few big triangles: the fringe would be as wide as they are) */
static int opt_lavafringe = 0;
static float *tin_lvf;
static int tin_lfringe(void) { return opt_lavafringe && opt_volcano; }
static void tin_lblur(int x0, int z0, int x1, int z1) {
    int x, z, i, j;
    if (!tin_lvf) tin_lvf = calloc((size_t)GN * GN, sizeof *tin_lvf);
    for (z = z0; z <= z1; z++)
        for (x = x0; x <= x1; x++) {
            int nl = 0;
            for (j = -2; j <= 2; j++)
                for (i = -2; i <= 2; i++) { int k = CELL(ncl[0], x + i, z + j); nl += k == 11 || k == 13; }
            CELL(tin_lvf, x, z) = nl / 25.0f;
        }
}
static void fringe_points(int L, int X0, int Z0) {       /* the lava's fringe: a point each second cell of its band (level 0), each fourth (1) */
    int x, z, step = L == 0 ? 1 : 2;
    if (L > 1 || !tin_lvf) return;
    for (z = Z0 + 1; z < Z0 + tin_ts - 1; z += step)
        for (x = X0 + 1; x < X0 + tin_ts - 1; x += step) {
            double f = CELL(tin_lvf, x, z);
            int k = CELL(ncl[0], x, z);
            if (f < 0.03 || f > 0.7 || k == 11 || k == 13 || ((x / step + z / step) & 1)) continue;
            if (ncliff && cliff_excl(x + 0.5, z + 0.5)) continue;
            tp_put(x + 0.5, z + 0.5);
        }
}
static int tin_lmerge(void) { return opt_lavadither && opt_volcano; }
static int tin_cls(int x, int z) { int k = CELL(ncl[0], x, z); return tin_lmerge() && k == 11 ? 13 : k; }
static int tin_vote(int x, int z, int A) { return nu_vote(0, x, z, A) + (tin_lmerge() && A == 13 ? nu_vote(0, x, z, 11) : 0); }
static double tin_v(double px, double pz, int A) { return nu_v(0, px, pz, A) + (tin_lmerge() && A == 13 ? nu_v(0, px, pz, 11) : 0); }
/* -tinlowmerge (John, 2026-11-11: "add the low ground merge option"): the borders between the grass (its shades),
   the sand and the forest floor make no edges (their blend's bands soften them on the screen already: a quarter
   to a half of the world's border triangles), but for the beach: sand within TIN_SHORE cells of the water stays
   its own, so the sea's edge and the beach's solid band keep their lines. Only the edges: a triangle's material
   is still its own (the votes of the true classes) */
static int opt_lowmerge = 0;
#define TIN_SHORE 2
static uint8_t *tin_shore;
static void tin_shorefill(int x0, int z0, int x1, int z1) {
    int x, z, i, j;
    if (!tin_shore) tin_shore = calloc((size_t)GN * GN, 1);
    for (z = z0; z <= z1; z++)
        for (x = x0; x <= x1; x++) {
            int sh = 0;
            if (CELL(ncl[0], x, z) == 3)
                for (j = -TIN_SHORE; j <= TIN_SHORE && !sh; j++)
                    for (i = -TIN_SHORE; i <= TIN_SHORE && !sh; i++) { int k = CELL(ncl[0], x + i, z + j); sh = k == 1 || k == 2; }
            CELL(tin_shore, x, z) = (uint8_t)sh;
        }
}
static int tin_low_shore(int x, int z) { return tin_shore && CELL(tin_shore, x, z); }
static int tin_bcls(int x, int z) {                      /* the class the edges follow */
    int k = tin_cls(x, z);
    if (opt_lowmerge && k >= 3 && k <= 8) return k == 3 && tin_low_shore(x, z) ? 3 : 4;
    return k;
}
static int tin_bvote(int x, int z, int A) {              /* (its votes: the merged low ground's, its classes' together) */
    int k, v = 0;
    if (!opt_lowmerge || A < 3 || A > 8) return tin_vote(x, z, A);
    if (A == 3) return tin_vote(x, z, 3);
    for (k = 4; k <= 8; k++) v += tin_vote(x, z, k);
    return v + (tin_low_shore(x, z) ? 0 : tin_vote(x, z, 3));
}

/* a border's crossing on the grid line from (x0, z0) to (x1, z1) (one level step): its t, or -1 */
static double tin_cross(int x0, int z0, int x1, int z1) {
    int A = tin_bcls(x0, z0), B = tin_bcls(x1, z1), ga, gb;
    if (A == B) return -1;
    ga = tin_bvote(x0, z0, A) - tin_bvote(x0, z0, B);
    gb = tin_bvote(x1, z1, A) - tin_bvote(x1, z1, B);
    if (ga > 0 && gb < 0) return (double)ga / (ga - gb);
    return 0.5;
}

/* ---- a Delaunay triangulation by insertion, in a convex domain (the tile) ----
   Triangles counter-clockwise (orient > 0), each edge in a hash to its triangle, so a point's cavity (the
   triangles whose circle holds it) is found by walking from one triangle that holds it; the triangles'
   worst points wait in a heap */
typedef struct { int a, b, c; double cx, cz, r2; int alive, lab, stamp; double be; int bx, bz; } dtri;   /* lab: its class (-1 not yet); be, bx, bz: its worst point */
static tinv tp[TIN_MAXP + 8];
static int ntp;
static dtri *dt; static int ndt, cdt, dt_stamp;
#define EH_N (1 << 16)
static uint32_t eh_k[EH_N]; static int32_t eh_v[EH_N];   /* key (a << 16 | b) + 1 (0 empty, ~0 deleted) */
static void eh_clear(void) { memset(eh_k, 0, sizeof eh_k); }
static uint32_t eh_h(uint32_t k) { k *= 2654435761u; return k >> 16; }
static void eh_put(int a, int b, int t) {
    uint32_t k = ((uint32_t)a << 16 | (uint32_t)b) + 1, i = eh_h(k) & (EH_N - 1);
    while (eh_k[i] && eh_k[i] != ~0u && eh_k[i] != k) i = (i + 1) & (EH_N - 1);
    eh_k[i] = k; eh_v[i] = t;
}
static int eh_get(int a, int b) {
    uint32_t k = ((uint32_t)a << 16 | (uint32_t)b) + 1, i = eh_h(k) & (EH_N - 1);
    while (eh_k[i]) { if (eh_k[i] == k) return eh_v[i]; i = (i + 1) & (EH_N - 1); }
    return -1;
}
static void eh_del(int a, int b) {
    uint32_t k = ((uint32_t)a << 16 | (uint32_t)b) + 1, i = eh_h(k) & (EH_N - 1);
    while (eh_k[i]) { if (eh_k[i] == k) { eh_k[i] = ~0u; return; } i = (i + 1) & (EH_N - 1); }
}
static double orient(int a, int b, int c) {
    return (tp[b].x - tp[a].x) * (tp[c].z - tp[a].z) - (tp[b].z - tp[a].z) * (tp[c].x - tp[a].x);
}
static int dt_add(int a, int b, int c) {                 /* (a, b, c counter-clockwise) */
    double ax = tp[a].x, az = tp[a].z, bx = tp[b].x, bz = tp[b].z, qx = tp[c].x, qz = tp[c].z;
    double d = 2 * (ax * (bz - qz) + bx * (qz - az) + qx * (az - bz)), ux, uz;
    if (ndt == cdt) { cdt = cdt ? cdt * 2 : 4096; dt = realloc(dt, sizeof *dt * cdt); }
    if (fabs(d) < 1e-12) d = d < 0 ? -1e-12 : 1e-12;
    ux = ((ax * ax + az * az) * (bz - qz) + (bx * bx + bz * bz) * (qz - az) + (qx * qx + qz * qz) * (az - bz)) / d;
    uz = ((ax * ax + az * az) * (qx - bx) + (bx * bx + bz * bz) * (ax - qx) + (qx * qx + qz * qz) * (bx - ax)) / d;
    dt[ndt].a = a; dt[ndt].b = b; dt[ndt].c = c; dt[ndt].cx = ux; dt[ndt].cz = uz;
    dt[ndt].r2 = (ax - ux) * (ax - ux) + (az - uz) * (az - uz); dt[ndt].alive = 1; dt[ndt].lab = -1; dt[ndt].stamp = 0;
    dt[ndt].be = -1;
    eh_put(a, b, ndt); eh_put(b, c, ndt); eh_put(c, a, ndt);
    return ndt++;
}
static void dt_kill(int t) { dt[t].alive = 0; eh_del(dt[t].a, dt[t].b); eh_del(dt[t].b, dt[t].c); eh_del(dt[t].c, dt[t].a); }
static int dt_inc(int t, int p) {                        /* t's circle holds p */
    double dx = tp[p].x - dt[t].cx, dz = tp[p].z - dt[t].cz;
    return dx * dx + dz * dz < dt[t].r2 * (1 - 1e-9);
}
static int dt_holds(int t, int p) {                      /* t holds p (its edges too) */
    return orient(dt[t].a, dt[t].b, p) >= -1e-9 && orient(dt[t].b, dt[t].c, p) >= -1e-9 && orient(dt[t].c, dt[t].a, p) >= -1e-9;
}
static int dt_locate(int p) {
    int i;
    for (i = ndt - 1; i >= 0; i--) if (dt[i].alive && dt_holds(i, p)) return i;
    return -1;
}
static int dt_new0, dt_new1;                             /* the triangles the last insertion made */
/* insert p, t0 a triangle holding it: its cavity walked from t0, the rim fanned to p (a rim edge p lies on
   left out: p on an edge splits it) */
static void dt_insert(int p, int t0) {
    static int bad[8192], rim[8192][2];
    int nb = 0, nr = 0, i, k;
    dt_stamp++;
    dt_new0 = dt_new1 = ndt;
    if (t0 < 0) return;
    bad[nb++] = t0; dt[t0].stamp = dt_stamp;
    for (i = 0; i < nb; i++) {                           /* the cavity: neighbours whose circles hold p too */
        int t = bad[i], e[3][2] = { { dt[t].a, dt[t].b }, { dt[t].b, dt[t].c }, { dt[t].c, dt[t].a } };
        for (k = 0; k < 3; k++) {
            int n = eh_get(e[k][1], e[k][0]);
            if (n >= 0 && dt[n].alive && dt[n].stamp != dt_stamp && dt_inc(n, p) && nb < 8192) { dt[n].stamp = dt_stamp; bad[nb++] = n; }
        }
    }
    for (i = 0; i < nb; i++) {                           /* its rim: an edge whose other side isn't in it */
        int t = bad[i], e[3][2] = { { dt[t].a, dt[t].b }, { dt[t].b, dt[t].c }, { dt[t].c, dt[t].a } };
        for (k = 0; k < 3; k++) {
            int n = eh_get(e[k][1], e[k][0]);
            if ((n < 0 || !dt[n].alive || dt[n].stamp != dt_stamp) && nr < 8192) { rim[nr][0] = e[k][0]; rim[nr][1] = e[k][1]; nr++; }
        }
    }
    for (i = 0; i < nb; i++) dt_kill(bad[i]);
    dt_new0 = ndt;
    for (i = 0; i < nr; i++)
        if (orient(rim[i][0], rim[i][1], p) > 1e-9) dt_add(rim[i][0], rim[i][1], p);
    dt_new1 = ndt;
}
static int tp_add(double x, double z, int dedupe) {
    int i;
    if (dedupe) for (i = 0; i < ntp; i++) if (fabs(tp[i].x - x) < 1e-6 && fabs(tp[i].z - z) < 1e-6) return i;
    if (ntp >= TIN_MAXP) return -1;
    tp[ntp].x = (float)x; tp[ntp].z = (float)z; tp[ntp].h = (float)tin_h(x, z); tp[ntp].hm = tp[ntp].h;
    {   /* (a cliff's pair point: its side and line, for its slide's end) */
        double d, nx = 0, nz = 0;
        int side = 0;
        tp[ntp].cside = 0; tp[ntp].cid = 0;
        if (ncliff && cliff_near(x, z, 3 * CL_EPS, &d, &side, &nx, &nz)) { tp[ntp].cside = (int8_t)side; tp[ntp].cnx = (float)nx; tp[ntp].cnz = (float)nz; tp[ntp].cid = (int16_t)(cl_last + 1); }
    }
    tp[ntp].g = tp[ntp].gm = (float)tin_gsh(x, z);
    tp[ntp].sd = tp[ntp].sdm = (float)tin_bil(tin_sdf, x, z);
    tp[ntp].fo = tp[ntp].fom = (float)tin_bil(tin_fof, x, z);
    tp[ntp].ht = tp[ntp].htm = tin_lmerge() ? (float)tin_bil(tin_hotf, x, z) : 0.0f;
    return ntp++;
}
static int tp_put(double x, double z) {                  /* added (once) and inserted where it lies */
    int n0 = ntp, p = tp_add(x, z, 1);
    if (p >= 0 && p == n0) dt_insert(p, dt_locate(p));
    return p;
}
/* the heap of the triangles' worst points */
typedef struct { double e; int t; } hent;
static hent *hp; static int nhp, chp;
static void hp_push(double e, int t) {
    int i;
    if (nhp == chp) { chp = chp ? chp * 2 : 4096; hp = realloc(hp, sizeof *hp * chp); }
    i = nhp++;
    while (i && hp[(i - 1) / 2].e < e) { hp[i] = hp[(i - 1) / 2]; i = (i - 1) / 2; }
    hp[i].e = e; hp[i].t = t;
}
static hent hp_pop(void) {
    hent top = hp[0], last = hp[--nhp];
    int i = 0;
    for (;;) {
        int c = 2 * i + 1;
        if (c >= nhp) break;
        if (c + 1 < nhp && hp[c + 1].e > hp[c].e) c++;
        if (hp[c].e <= last.e) break;
        hp[i] = hp[c]; i = c;
    }
    if (nhp) hp[i] = last;
    return top;
}

/* ---- an edge's points: the same for the two tiles that share it ---- */
static int tin_edge(int L, int x0, int z0, int dx, int dz, double *pt) {   /* pt: positions along (cells from x0, z0) */
    int s = 1 << L, n = tin_ts / s, keep[TIN_TMAX + 1], i, k, np = 0, changed = 1;
    double h[TIN_TMAX + 1];
    for (i = 0; i <= n; i++) { h[i] = CELL(hgt, x0 + dx * i * s, z0 + dz * i * s); keep[i] = i == 0 || i == n; }
    while (changed) {                                    /* 1D: the worst point in, until none misses by more than the error */
        int best = -1, a = 0, b;
        double be = TIN_E[L];
        changed = 0;
        for (b = 1; b <= n; b++) {
            if (!keep[b]) continue;
            for (k = a + 1; k < b; k++) {
                double e = fabs(h[k] - (h[a] + (h[b] - h[a]) * (k - a) / (double)(b - a)));
                if (e > be) { be = e; best = k; }
            }
            a = b;
        }
        if (best >= 0) { keep[best] = 1; changed = 1; }
    }
    for (i = 0; i <= n; i++) if (keep[i] && (i == 0 || i == n || !cliff_excl(x0 + dx * i * s, z0 + dz * i * s))) pt[np++] = i * s;
    for (i = 0; i < n; i++) {                            /* the borders crossing it */
        double t = tin_cross(x0 + dx * i * s, z0 + dz * i * s, x0 + dx * (i + 1) * s, z0 + dz * (i + 1) * s);
        if (t > 0.02 && t < 0.98 && !cliff_excl(x0 + dx * (i + t) * s, z0 + dz * (i + t) * s)) pt[np++] = (i + t) * s;
    }
    if (ncliff) np += cliff_edge(L, x0, z0, dx, dz, pt + np);   /* the cliffs crossing it: their rows' points */
    return np;
}

/* a triangle's class (the votes at its centroid) and material, light */
static int tin_label(const tinv *a, const tinv *b, const tinv *c, int *cls) {
    double px = (a->x + b->x + c->x) / 3, pz = (a->z + b->z + c->z) / 3, bv = -1;
    int X = (int)floor(px), Z = (int)floor(pz), cand[8], nc = 0, k, j, best = 0, i;
    for (j = 0; j <= 1; j++) for (i = 0; i <= 1; i++) cand[nc++] = tin_cls(X + i, Z + j);
    for (k = 0; k < nc; k++) {
        double v;
        for (j = 0; j < k; j++) if (cand[j] == cand[k]) break;
        if (j < k) continue;
        v = tin_v(px, pz, cand[k]);
        if (v > bv) { bv = v; best = cand[k]; }
    }
    *cls = best;
    if (best == 4 && opt_grassbake) return 4;          /* the grass: its baked shade per vertex, when it's drawn */
    if (best == 7) return 7 | 8 << 4 | 4 << 8;           /* the forest floor: its two shades as a quarter's dither, the same at every
                                                            level (a triangle's own shade by the cell at its centroid was blotches,
                                                            reshuffled at each level's switch) */
    return best;
}
/* a triangle's light at the draw: the baked one is lit; -flatground (the game's switch, any frame: the emulator's
   mesh was baked before the ROM set it, and drew lit facets) is the flat level on all but the dull materials */
static int tin_s(int m, int s, int dk) {
    int m1 = m & 15, v = s;
    if (opt_flatground && m1 > 2 && !(opt_volcano && opt_merge && (m1 == 11 || m1 == 13)) && !FG_DULL(m1)) v = opt_flatlevel;
    return v * dk / 255;
}
static int tin_light(const tinv *a, const tinv *b, const tinv *c, int m) {
    int m1 = m & 15;
    double sl = sqrt(0.55 * 0.55 + 0.75 * 0.75 + 0.35 * 0.35), sun[3] = { -0.55 / sl, 0.75 / sl, -0.35 / sl };
    double e1[3] = { b->x - a->x, (b->h - a->h) * HS / 256.0, b->z - a->z }, e2[3] = { c->x - a->x, (c->h - a->h) * HS / 256.0, c->z - a->z };
    double n[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] }, nl, l;
    if (m1 <= 2) return 22;                              /* the sea: flat */
    if (opt_volcano && opt_merge && (m1 == 11 || m1 == 13)) return 0;   /* lava: no light */
    nl = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) + 1e-12;
    if (n[1] < 0) nl = -nl;
    l = (n[0] * sun[0] + n[1] * sun[1] + n[2] * sun[2]) / nl;
    return (int)lrint((l < 0 ? 0 : l) * 40);
}

/* a triangle's worst point inside the tile (not its edges: theirs are their own): the height it misses by
   most, or (the near levels) a point of another class than its own */
static void tin_worst(int L, int X0, int Z0, int k) {
    dtri *t = &dt[k];
    const tinv *a = &tp[t->a], *b = &tp[t->b], *c = &tp[t->c];
    int s = 1 << L, gx, gz;
    double x0 = fmin(a->x, fmin(b->x, c->x)), x1 = fmax(a->x, fmax(b->x, c->x));
    double z0 = fmin(a->z, fmin(b->z, c->z)), z1 = fmax(a->z, fmax(b->z, c->z));
    double D = (b->z - c->z) * (a->x - c->x) + (c->x - b->x) * (a->z - c->z);
    t->be = -1; t->bx = t->bz = 0;
    if (fabs(D) < 1e-12) return;
    for (gz = (int)ceil((z0 - Z0) / s) * s + Z0; gz <= z1; gz += s)
        for (gx = (int)ceil((x0 - X0) / s) * s + X0; gx <= x1; gx += s) {
            double w0, w1, w2, hh, err;
            if (gx <= X0 || gx >= X0 + tin_ts || gz <= Z0 || gz >= Z0 + tin_ts) continue;
            w0 = ((b->z - c->z) * (gx - c->x) + (c->x - b->x) * (gz - c->z)) / D;
            w1 = ((c->z - a->z) * (gx - c->x) + (a->x - c->x) * (gz - c->z)) / D;
            w2 = 1 - w0 - w1;
            if (w0 < -1e-9 || w1 < -1e-9 || w2 < -1e-9) continue;
            if (w0 > 1 - 1e-6 || w1 > 1 - 1e-6 || w2 > 1 - 1e-6) continue;   /* (a vertex already) */
            if (ncliff && cliff_excl(gx, gz)) continue;   /* (by a cliff: its pairs only) */
            hh = w0 * a->h + w1 * b->h + w2 * c->h;
            err = fabs(CELL(hgt, gx, gz) - hh);
            if (L <= 1) {
                if (t->lab < 0) tin_label(a, b, c, &t->lab);
                {   /* (a point of another class than its triangle's: its edges' classes, -tinlowmerge's) */
                    int lb = t->lab;
                    if (opt_lowmerge && lb >= 3 && lb <= 8) lb = tin_bcls((int)floor((a->x + b->x + c->x) / 3), (int)floor((a->z + b->z + c->z) / 3)) == 3 && lb == 3 ? 3 : 4;
                    if (tin_bcls(gx, gz) != lb && err < TIN_E[L] + 0.5) err = TIN_E[L] + 0.5;
                }
            }
            if (err > t->be) { t->be = err; t->bx = gx; t->bz = gz; }
        }
}

/* ---- a tile's level ---- */
static void tin_tile(int L, int tx, int tz) {
    int s = 1 << L, X0 = tx * (tin_ts = TIN_TS(L)), Z0 = tz * tin_ts, i, j, k, e;
    double pt[2 * TIN_TMAX + 72];
    tintile *T = &tin[L][tz * TIN_NTS(L) + tx];
    ntp = 0; ndt = 0; nhp = 0; eh_clear();
    {   /* the square: two triangles */
        int a = tp_add(X0, Z0, 0), b = tp_add(X0 + tin_ts, Z0, 0), c = tp_add(X0 + tin_ts, Z0 + tin_ts, 0), d = tp_add(X0, Z0 + tin_ts, 0);
        dt_add(a, b, c); dt_add(a, c, d);
    }
    /* the edges' points (south, north: along x; west, east: along z) */
    for (e = 0; e < 4; e++) {
        int ex = e < 2 ? X0 : (e == 2 ? X0 : X0 + tin_ts), ez = e < 2 ? (e == 0 ? Z0 : Z0 + tin_ts) : Z0, dx = e < 2, dz = e >= 2, n = tin_edge(L, ex, ez, dx, dz, pt);
        for (k = 0; k < n; k++) tp_put(ex + dx * pt[k], ez + dz * pt[k]);
    }
    /* the borders inside: crossings on the level's grid lines */
    for (j = s; j < tin_ts; j += s)
        for (i = 0; i < tin_ts; i += s) {
            double t = tin_cross(X0 + i, Z0 + j, X0 + i + s, Z0 + j);
            if (t > 0.02 && t < 0.98 && !cliff_excl(X0 + i + t * s, Z0 + j)) tp_put(X0 + i + t * s, Z0 + j);
            t = tin_cross(X0 + j, Z0 + i, X0 + j, Z0 + i + s);
            if (t > 0.02 && t < 0.98 && !cliff_excl(X0 + j, Z0 + i + t * s)) tp_put(X0 + j, Z0 + i + t * s);
        }
    if (ncliff) cliff_pairs(L, X0, Z0);                  /* the cliffs inside: their pairs */
    if (nroof) roof_points(L, X0, Z0);                   /* under the roofs: their shade's */
    if (tin_lfringe()) fringe_points(L, X0, Z0);         /* by the lava: its fringe's */
    /* the worst grid point in, until the surface misses none by more than the level's error: a triangle's
       worst point found when it's made, the worst of all from the heap */
    for (k = 0; k < ndt; k++) if (dt[k].alive) { tin_worst(L, X0, Z0, k); if (dt[k].be > TIN_E[L]) hp_push(dt[k].be, k); }
    while (nhp && ntp < TIN_MAXP - 1) {
        hent h = hp_pop();
        int t = h.t, p, q;
        if (!dt[t].alive || dt[t].be != h.e) continue;  /* (gone, or its worst changed) */
        p = tp_add(dt[t].bx, dt[t].bz, 0);
        if (p < 0) break;
        dt_insert(p, t);
        for (q = dt_new0; q < dt_new1; q++) { tin_worst(L, X0, Z0, q); if (dt[q].be > TIN_E[L]) hp_push(dt[q].be, q); }
    }
    {   /* (the live triangles together) */
        int n = 0;
        for (k = 0; k < ndt; k++) if (dt[k].alive) dt[n++] = dt[k];
        ndt = n;
    }
    /* stored: by block, each its own vertices and triangles (face up, as grid_tri), their materials and light */
    {
        static int map[TIN_MAXP + 8], bk[1 << 14];
        int bi;
        T->hmin = 255; T->hmax = 0;
        for (k = 0; k < ndt; k++) {
            double cx = (tp[dt[k].a].x + tp[dt[k].b].x + tp[dt[k].c].x) / 3 - X0, cz = (tp[dt[k].a].z + tp[dt[k].b].z + tp[dt[k].c].z) / 3 - Z0;
            int bx = (int)(cx / (tin_ts / TIN_NB)), bz = (int)(cz / (tin_ts / TIN_NB));
            bx = bx < 0 ? 0 : bx >= TIN_NB ? TIN_NB - 1 : bx; bz = bz < 0 ? 0 : bz >= TIN_NB ? TIN_NB - 1 : bz;
            bk[k] = bz * TIN_NB + bx;
        }
        for (bi = 0; bi < TIN_NB * TIN_NB; bi++) {
            tinblk *B = &T->b[bi];
            int nt = 0, nv = 0;
            for (i = 0; i < ntp; i++) map[i] = -1;
            for (k = 0; k < ndt; k++) if (bk[k] == bi) { nt++; if (map[dt[k].a] < 0) map[dt[k].a] = nv++; if (map[dt[k].b] < 0) map[dt[k].b] = nv++; if (map[dt[k].c] < 0) map[dt[k].c] = nv++; }
            B->nv = nv; B->nt = nt;
            B->v = malloc(sizeof *B->v * (nv ? nv : 1)); B->t = malloc(sizeof *B->t * (nt ? nt : 1));
            B->x0 = B->z0 = 1e9; B->x1 = B->z1 = -1e9; B->hmin = 255; B->hmax = 0;
            for (i = 0; i < ntp; i++)
                if (map[i] >= 0) {
                    tinv *v = &B->v[map[i]];
                    *v = tp[i];
                    if (v->x < B->x0) B->x0 = v->x;
                    if (v->x > B->x1) B->x1 = v->x;
                    if (v->z < B->z0) B->z0 = v->z;
                    if (v->z > B->z1) B->z1 = v->z;
                    if (v->h < B->hmin) B->hmin = (uint8_t)floor(v->h);
                    if (v->h > B->hmax) B->hmax = (uint8_t)ceil(v->h);
                }
            if (B->hmin < T->hmin) T->hmin = B->hmin;
            if (B->hmax > T->hmax) T->hmax = B->hmax;
            nt = 0;
            for (k = 0; k < ndt; k++) {
                int a, bb, c, cls, m;
                if (bk[k] != bi) continue;
                a = dt[k].a; bb = dt[k].c; c = dt[k].b;  /* (grid_tri's winding, (b - a) x (c - a) <= 0: ours are the other way) */
                B->t[nt].a = (uint16_t)map[a]; B->t[nt].b = (uint16_t)map[bb]; B->t[nt].c = (uint16_t)map[c];
                m = tin_label(&tp[a], &tp[bb], &tp[c], &cls);
                B->t[nt].fl = 0;
                if (ncliff && tp[a].cid && tp[a].cid == tp[bb].cid && tp[a].cid == tp[c].cid) {   /* a cliff's face: its material */
                    const cliff_t *C = &cliffs[tp[a].cid - 1];
                    if (C->slope > 0 || tp[a].cside != tp[bb].cside || tp[a].cside != tp[c].cside) {
                        int fm = 0, fk[3], q4;
                        double cv[3] = { 0, 0, 0 }, cmin = 1, cmax = 0;
                        m = C->mat; cls = C->mat;
                        if (C->over <= 0 && !opt_fallvol) {     /* a fall: its corners' cover (a cell either way along the line); (-fallvol: the sheet in its place) */
                            const tinv *vv4[3] = { &tp[a], &tp[bb], &tp[c] };
                            for (q4 = 0; q4 < 3; q4++) {
                                cv[q4] = tin_fall_cov(vv4[q4]->x, vv4[q4]->z, vv4[q4]->cnx, vv4[q4]->cnz, &fk[q4]);
                                if (fk[q4]) fm = fk[q4];
                                cmin = fmin(cmin, cv[q4]); cmax = fmax(cmax, cv[q4]);
                            }
                        }
                        if (fm && cmin >= 0.999) {             /* a fall, down the face: bluer (the lava: hotter) at its lip, whiter (more crust) toward its foot */
                            const tinv *vv5[3] = { &tp[a], &tp[bb], &tp[c] };
                            int lv = (fm & 15) != 2;
                            m = lv ? 13 | 11 << 4 | 8 << 8 : 2 | 12 << 4 | 8 << 8; cls = 14; B->t[nt].fl = 1;
                            for (q4 = 0; q4 < 3; q4++) B->t[nt].fv[q4] = (uint8_t)(vv5[q4]->cside > 0 ? (lv ? 13 : FALL_TOP) : (lv ? 8 : FALL_FOOT));
                        }
                        else if (fm && cmax > 0) {              /* its edge: the stream and the rock, by the cover, streaked: frayed, not a line */
                            m = C->mat | (fm & 15) << 4 | 8 << 8; cls = 14; B->t[nt].fl = 4;   /* (the rock first: its light; the stream's unlit) */
                            for (q4 = 0; q4 < 3; q4++) B->t[nt].fv[q4] = (uint8_t)lrint(cv[q4] * 16);
                        }
                    }
                    if (!B->t[nt].fl && C->slope <= 0 && (tp[a].cside != tp[bb].cside || tp[a].cside != tp[c].cside)) {
                        /* its face (r3d_ref.c, flow 5): its corners' heights the blend's plane; its second material the top's ground */
                        const tinv *vv6[3] = { &tp[a], &tp[bb], &tp[c] };
                        int q6, tm = C->mat & 15;
                        for (q6 = 0; q6 < 3; q6++) {
                            double hq = vv6[q6]->h < 0 ? 0 : vv6[q6]->h > 250 ? 250 : vv6[q6]->h;
                            B->t[nt].fv[q6] = (uint8_t)lrint(hq);
                            if (vv6[q6]->cside > 0) {       /* (a top corner: the ground's class a cell in from the edge) */
                                int cl6 = CELL(ncl[0], (int)floor(vv6[q6]->x + vv6[q6]->cnx * 1.0), (int)floor(vv6[q6]->z + vv6[q6]->cnz * 1.0));
                                if (cl6 > 2 && cl6 != 11 && cl6 != 13) tm = cl6;
                            }
                        }
                        m = (C->mat & 15) | tm << 4;
                        B->t[nt].fl = 6;
                    }
                } else if (ncliff && (cls <= 2 || cls == 11 || cls == 13)) {
                    /* a pool at a fall's foot: an apron round the foot (a corner's share: the stream above it, less with its
                       distance from the face, none past FOAM_R; it was the whole of any triangle near: two spikes): foam on
                       water under water, hotter glow on lava under lava, a rim of dark rock on water under lava */
                    const tinv *vv5[3] = { &tp[a], &tp[bb], &tp[c] };
                    double sh5[3] = { 0, 0, 0 }, smax = 0;
                    int q5, fk5 = 0;
                    for (q5 = 0; q5 < 3; q5++) {
                        double dd, nx, nz;
                        int sd, fk1 = 0;
                        if (cliff_near(vv5[q5]->x, vv5[q5]->z, FOAM_R + 7, &dd, &sd, &nx, &nz) && sd < 0 && cliffs[cl_last].slope <= 0 && fabs(dd - APRON_C(&cliffs[cl_last])) < APRON_R(&cliffs[cl_last])) {
                            /* (round where it lands: the face's foot; an overhang's: under its lip's edge) */
                            sh5[q5] = tin_fall_cov(vv5[q5]->x + nx * dd, vv5[q5]->z + nz * dd, nx, nz, &fk1) * (1 - fabs(dd - APRON_C(&cliffs[cl_last])) / APRON_R(&cliffs[cl_last]));
                            if (fk1) fk5 = fk1;
                            if (sh5[q5] > smax) smax = sh5[q5];
                        }
                    }
                    if (fk5 && smax > 0.02 && (fk5 & 15) == 2) {       /* (a waterfall's only: "The lava should just flow without splatter": John, 2026-11-11) */
                        int lf = (fk5 & 15) != 2, lp = cls > 2;   /* a lava fall; a lava pool */
                        if (!lf && !lp) { m = 2 | 12 << 4 | 8 << 8; B->t[nt].fl = 3; for (q5 = 0; q5 < 3; q5++) B->t[nt].fv[q5] = (uint8_t)lrint(sh5[q5] * 11); }
                        else if (lf && lp) { m = 13 | 11 << 4 | 8 << 8; B->t[nt].fl = 3; for (q5 = 0; q5 < 3; q5++) B->t[nt].fv[q5] = (uint8_t)lrint(4 + sh5[q5] * 10); }
                        else if (lf && !lp) { m = (m & 15) | 13 << 4 | 8 << 8;   /* (the rim: the crust, cooled) */ B->t[nt].fl = 5; for (q5 = 0; q5 < 3; q5++) B->t[nt].fv[q5] = (uint8_t)lrint(sh5[q5] * 15); }
                    }
                }
                B->t[nt].m = (uint16_t)m;
                B->t[nt].sea = (uint8_t)(cls <= 2);
                B->t[nt].s = (uint8_t)tin_light(&tp[a], &tp[bb], &tp[c], m);
                B->t[nt].dk = (uint8_t)roof_dark((tp[a].x + tp[bb].x + tp[c].x) / 3, (tp[a].z + tp[bb].z + tp[c].z) / 3, (tp[a].h + tp[bb].h + tp[c].h) / 3, 255);
                nt++;
            }
            tin_nvb[L] += nv;
        }
    }
    {   /* the edge segments: a triangle's edge along a side of the tile */
        int ns = 0, cap = 64;
        T->seg = malloc(sizeof *T->seg * cap);
        for (k = 0; k < ndt; k++) {
            int e[3][2] = { { dt[k].a, dt[k].b }, { dt[k].b, dt[k].c }, { dt[k].c, dt[k].a } }, q;
            for (q = 0; q < 3; q++) {
                const tinv *a = &tp[e[q][0]], *b = &tp[e[q][1]];
                int side = -1, cls, m;
                if (a->z == Z0 && b->z == Z0) side = 0;
                else if (a->z == Z0 + tin_ts && b->z == Z0 + tin_ts) side = 1;
                else if (a->x == X0 && b->x == X0) side = 2;
                else if (a->x == X0 + tin_ts && b->x == X0 + tin_ts) side = 3;
                if (side < 0) continue;
                if (ns == cap) { cap *= 2; T->seg = realloc(T->seg, sizeof *T->seg * cap); }
                m = tin_label(&tp[dt[k].a], &tp[dt[k].b], &tp[dt[k].c], &cls);
                T->seg[ns].a = *a; T->seg[ns].b = *b; T->seg[ns].m = (uint16_t)m; T->seg[ns].sea = (uint8_t)(cls <= 2);
                T->seg[ns].s = (uint8_t)tin_light(&tp[dt[k].a], &tp[dt[k].b], &tp[dt[k].c], m); T->seg[ns].side = (uint8_t)side;
                ns++;
            }
        }
        T->nseg = ns;
    }
    tin_nv[L] += ntp; tin_ntri[L] += ndt; tin_ts = TIN_T;
}
/* the next level's surface at (x, z) in a tile (its triangles, all its blocks), or -1 */
static double tin_gat, tin_sat, tin_fat, tin_hat;                          /* (tin_surf's: the grass shade and the sand share there too) */
static double tin_surf(const tintile *T, double x, double z) {
    int bi, k;
    for (bi = 0; bi < TIN_NB * TIN_NB; bi++) {
        const tinblk *B = &T->b[bi];
        if (x < B->x0 - 1e-6 || x > B->x1 + 1e-6 || z < B->z0 - 1e-6 || z > B->z1 + 1e-6) continue;
        for (k = 0; k < B->nt; k++) {
            const tinv *a = &B->v[B->t[k].a], *b = &B->v[B->t[k].b], *c = &B->v[B->t[k].c];
            double D = (b->z - c->z) * (a->x - c->x) + (c->x - b->x) * (a->z - c->z), w0, w1, w2;
            if (fabs(D) < 1e-12) continue;
            w0 = ((b->z - c->z) * (x - c->x) + (c->x - b->x) * (z - c->z)) / D;
            w1 = ((c->z - a->z) * (x - c->x) + (a->x - c->x) * (z - c->z)) / D;
            w2 = 1 - w0 - w1;
            if (w0 < -1e-6 || w1 < -1e-6 || w2 < -1e-6) continue;
            tin_gat = w0 * a->g + w1 * b->g + w2 * c->g;
            tin_sat = w0 * a->sd + w1 * b->sd + w2 * c->sd;
            tin_fat = w0 * a->fo + w1 * b->fo + w2 * c->fo;
            tin_hat = w0 * a->ht + w1 * b->ht + w2 * c->ht;
            return w0 * a->h + w1 * b->h + w2 * c->h;
        }
    }
    return -1;
}
static int tin_mat_at(const tintile *T, double x, double z) {   /* the next level's material at (x, z), or -1 */
    int bi, k;
    for (bi = 0; bi < TIN_NB * TIN_NB; bi++) {
        const tinblk *B = &T->b[bi];
        if (x < B->x0 - 1e-6 || x > B->x1 + 1e-6 || z < B->z0 - 1e-6 || z > B->z1 + 1e-6) continue;
        for (k = 0; k < B->nt; k++) {
            const tinv *a = &B->v[B->t[k].a], *b = &B->v[B->t[k].b], *c = &B->v[B->t[k].c];
            double D = (b->z - c->z) * (a->x - c->x) + (c->x - b->x) * (a->z - c->z), w0, w1, w2;
            if (fabs(D) < 1e-12) continue;
            w0 = ((b->z - c->z) * (x - c->x) + (c->x - b->x) * (z - c->z)) / D;
            w1 = ((c->z - a->z) * (x - c->x) + (a->x - c->x) * (z - c->z)) / D;
            w2 = 1 - w0 - w1;
            if (w0 < -1e-6 || w1 < -1e-6 || w2 < -1e-6) continue;
            return B->t[k].m & 15;
        }
    }
    return -1;
}
/* a tile's slide ends (level L < the last): the next level's surface, grass shade and materials under it */
static long tin_miss;
static void tin_target_tile(int L, int i) {
    int bi, k;
    tintile *T = &tin[L][i];
    const tintile *U = &tin[L + 1][tin_up(L, i)];
    for (bi = 0; bi < TIN_NB * TIN_NB; bi++) {
        tinblk *B = &T->b[bi];
        for (k = 0; k < B->nv; k++) {
            double h = tin_surf(U, B->v[k].x, B->v[k].z);   /* (a cliff's pair point: the next level has it too, at the same place: its own height) */
            if (h < 0) { tin_miss++; h = B->v[k].h; tin_gat = B->v[k].g; tin_sat = B->v[k].sd; tin_fat = B->v[k].fo; tin_hat = B->v[k].ht; }
            B->v[k].hm = (float)h;
            B->v[k].gm = (float)tin_gat;
            B->v[k].sdm = (float)tin_sat;
            B->v[k].fom = (float)tin_fat;
            B->v[k].htm = (float)tin_hat;
            if (h < B->hmin) B->hmin = (uint8_t)floor(h);   /* (the box holds both ends of the slide) */
            if (h > B->hmax) B->hmax = (uint8_t)ceil(h);
        }
        if (B->hmin < T->hmin) T->hmin = B->hmin;
        if (B->hmax > T->hmax) T->hmax = B->hmax;
        for (k = 0; k < B->nt; k++) {                   /* the next level's material at each corner, a quarter of the way in */
            tintri *t = &B->t[k];
            const tinv *v[3] = { &B->v[t->a], &B->v[t->b], &B->v[t->c] };
            double cx = (v[0]->x + v[1]->x + v[2]->x) / 3, cz = (v[0]->z + v[1]->z + v[2]->z) / 3;
            int q;
            for (q = 0; q < 3; q++) {
                int m = tin_mat_at(U, v[q]->x + (cx - v[q]->x) * 0.25, v[q]->z + (cz - v[q]->z) * 0.25);
                t->mc[q] = (uint8_t)(m < 0 ? (t->m & 15) : m);
            }
        }
    }
    for (k = 0; k < T->nseg; k++) {
        double ha = tin_surf(U, T->seg[k].a.x, T->seg[k].a.z), hb = tin_surf(U, T->seg[k].b.x, T->seg[k].b.z);
        T->seg[k].a.hm = (float)(ha < 0 ? T->seg[k].a.h : ha);
        T->seg[k].b.hm = (float)(hb < 0 ? T->seg[k].b.h : hb);
    }
}
static void tin_last_tile(int i) {                       /* (the last level: no next) */
    int bi, k, q;
    for (bi = 0; bi < TIN_NB * TIN_NB; bi++)
        for (k = 0; k < tin[TIN_L - 1][i].b[bi].nt; k++)
            for (q = 0; q < 3; q++) tin[TIN_L - 1][i].b[bi].t[k].mc[q] = (uint8_t)(tin[TIN_L - 1][i].b[bi].t[k].m & 15);
}
static void tin_targets(void) {
    int L, i;
    tin_miss = 0;
    for (L = 0; L < TIN_L - 1; L++)
        for (i = 0; i < TIN_NTS(L) * TIN_NTS(L); i++) tin_target_tile(L, i);
    if (tin_miss) fprintf(stderr, "tin: %ld vertices without the next level under them\n", tin_miss);
}
/* ---- the terrain editor's: the tiles round an edit made again ----
   The ground's truth stays the cells (materials, heights, the grass's shade, the edits file); the mesh is
   made from them. An edit of cells x0..x1, z0..z1 rebuilds the tiles it touches and their neighbours (a
   shared edge's points are the edge's own: both sides made again), every level, then their slides' ends.
   The triangles form round what was painted: a painted patch's border is a border like any other */
static void tin_free(tintile *T) {
    int bi;
    for (bi = 0; bi < TIN_NB * TIN_NB; bi++) { free(T->b[bi].v); free(T->b[bi].t); T->b[bi].v = NULL; T->b[bi].t = NULL; T->b[bi].nv = T->b[bi].nt = 0; }
    free(T->seg); T->seg = NULL; T->nseg = 0;
}
static int tin_built;
static void tree_hc_clear(void);
static void tin_rebuild(int x0, int z0, int x1, int z1) {
    int tx0 = (int)floor((double)x0 / TIN_T) - 1, tx1 = (int)floor((double)x1 / TIN_T) + 1;
    int tz0 = (int)floor((double)z0 / TIN_T) - 1, tz1 = (int)floor((double)z1 / TIN_T) + 1, L, tx, tz;
    if (!tin_built) return;
    tree_hc_clear();                                     /* (the trees' kept heights: the mesh changes) */
    if (tx1 - tx0 >= TIN_NT) { tx0 = 0; tx1 = TIN_NT - 1; }
    if (tz1 - tz0 >= TIN_NT) { tz0 = 0; tz1 = TIN_NT - 1; }
    tin_gblur(tx0 * TIN_T - 1, tz0 * TIN_T - 1, (tx1 + 1) * TIN_T + 1, (tz1 + 1) * TIN_T + 1);
    tin_sblur(tx0 * TIN_T - 1, tz0 * TIN_T - 1, (tx1 + 1) * TIN_T + 1, (tz1 + 1) * TIN_T + 1);
    if (tin_lmerge()) tin_hblur(tx0 * TIN_T - 1, tz0 * TIN_T - 1, (tx1 + 1) * TIN_T + 1, (tz1 + 1) * TIN_T + 1);
    if (tin_lfringe()) tin_lblur(tx0 * TIN_T - 3, tz0 * TIN_T - 3, (tx1 + 1) * TIN_T + 3, (tz1 + 1) * TIN_T + 3);
    if (opt_lowmerge) tin_shorefill(tx0 * TIN_T - 3, tz0 * TIN_T - 3, (tx1 + 1) * TIN_T + 3, (tz1 + 1) * TIN_T + 3);
    for (L = 0; L < TIN_L; L++) {
        int f = TIN_TS(L) / TIN_T, n = TIN_NTS(L);       /* (-tinbig's last level: the large tiles over these) */
        int ax0 = (int)floor((double)tx0 / f), ax1 = (int)floor((double)tx1 / f), az0 = (int)floor((double)tz0 / f), az1 = (int)floor((double)tz1 / f);
        if (ax1 - ax0 >= n) { ax0 = 0; ax1 = n - 1; }
        if (az1 - az0 >= n) { az0 = 0; az1 = n - 1; }
        for (tz = az0; tz <= az1; tz++)
            for (tx = ax0; tx <= ax1; tx++) {
                int ux = tx & (n - 1), uz = tz & (n - 1);
                tin_free(&tin[L][uz * n + ux]);
                tin_tile(L, ux, uz);
            }
        if (L == TIN_L - 1) {
            for (tz = az0; tz <= az1; tz++)
                for (tx = ax0; tx <= ax1; tx++) tin_last_tile((tz & (n - 1)) * n + (tx & (n - 1)));
            if (f > 1) {                                 /* the level before it: every tile under a large one made again slides to it */
                int bx0 = ax0 * f, bx1 = ax1 * f + f - 1, bz0 = az0 * f, bz1 = az1 * f + f - 1;
                if (bx1 - bx0 >= TIN_NT) { bx0 = 0; bx1 = TIN_NT - 1; }
                if (bz1 - bz0 >= TIN_NT) { bz0 = 0; bz1 = TIN_NT - 1; }
                for (tz = bz0; tz <= bz1; tz++)
                    for (tx = bx0; tx <= bx1; tx++) tin_target_tile(L - 1, (tz & (TIN_NT - 1)) * TIN_NT + (tx & (TIN_NT - 1)));
            }
        }
    }
    for (tz = tz0; tz <= tz1; tz++)
        for (tx = tx0; tx <= tx1; tx++) {
            int i = (tz & (TIN_NT - 1)) * TIN_NT + (tx & (TIN_NT - 1));
            for (L = 0; L < TIN_L - 1; L++) tin_target_tile(L, i);
        }
}
#include "tinpack.c"   /* -tinpack: the tiles packed for the cart */
static void tin_build(void) {
    int L, tx, tz;
    cliff_tiles();
    tin_gblur(0, 0, GN - 1, GN - 1);
    tin_sblur(0, 0, GN - 1, GN - 1);
    if (tin_lmerge()) tin_hblur(0, 0, GN - 1, GN - 1);
    if (tin_lfringe()) tin_lblur(0, 0, GN - 1, GN - 1);
    if (opt_lowmerge) tin_shorefill(0, 0, GN - 1, GN - 1);
    for (L = 0; L < TIN_L; L++) {
        tin_nv[L] = tin_ntri[L] = tin_nvb[L] = 0;
        for (tz = 0; tz < TIN_NTS(L); tz++)
            for (tx = 0; tx < TIN_NTS(L); tx++) tin_tile(L, tx, tz);
        fprintf(stderr, "tin: level %d (error %.2f): %ld vertices (%ld stored by block), %ld triangles (the grid's level %d: %ld)\n", L, TIN_E[L],
                tin_nv[L], tin_nvb[L], tin_ntri[L], L, (long)(GN >> L) * (GN >> L) * 2);
    }
    {   /* (the last level: no next) */
        int i;
        for (i = 0; i < TIN_NTS(TIN_L - 1) * TIN_NTS(TIN_L - 1); i++) tin_last_tile(i);
    }
    tin_targets();
    if (opt_tinpack) tin_pack_world();
    tin_built = 1;
}

/* ---- drawn: each tile at its level ---- */
static long tin_drawn_tiles[TIN_L], tin_skirts;
static double tin_ux, tin_uz;                           /* the hero (the rings' centre, unsnapped), cells */
/* -tinalt: the reach and the levels by the camera's height (John, 2026-11-12: "put the two rules into the model").
   Walking, the world's curve hides the ground past ~250 cells (reach 256 and 512: the same picture, 0-2 pixels);
   110 cells up 7% of the picture is past 256. And from high up nothing is near: the levels go by the distance
   with the height in it, so the finest isn't drawn (or held) there. The reach: 256 to 16 cells up, -tinfar's by 96 */
static int opt_tinalt = 0;
/* The rules in whole numbers (step 3a: the core's front end runs them, emu/r3d_front.h has them again): distances in
   256ths of a cell from the rings' centre, the larger of x's and z's. The height comes in once a frame, not at
   every vertex: a level's three distances (where its tiles give way to the next, where its slide starts and where
   it ends) are each the root of its square less the height's (so no vertex needs a root), and the slide runs
   evenly between the two on the ground: k, 256ths, = ((d - lo) * rw) >> 16, rw = 2^24 / (hi - lo), 256 from hi on.
   On the ground (the height 0) these are the distances themselves. A tile changes level with every vertex at 256:
   root(R^2 - a^2) - T/2 >= root((R - T/2)^2 - a^2) */
static double tin_alt;                                   /* the camera over the ground, cells (-tinalt; else 0) */
static i64 tin_alt8;                                     /* (256ths) */
static int tin_far = 256;                                /* this frame's reach */
static int tin_reach8(i64 alt8) {                        /* 256 to 16 cells up, -tinfar's by 96 */
    i64 r = 256 + (alt8 - 16 * 256) * (opt_tinfar - 256) / (80 * 256);
    return !opt_tinalt ? opt_tinfar : r < 256 ? 256 : r > opt_tinfar ? opt_tinfar : (int)r;
}
static i64 tin_rt8[TIN_L], tin_lo8[TIN_L], tin_hi8[TIN_L], tin_rw[TIN_L];
static int tin_frame_ok;
static i64 tin_isqrt(i64 v) {                            /* the whole root, down */
    i64 r;
    if (v <= 0) return 0;
    r = (i64)sqrt((double)v);
    while (r * r > v) r--;
    while ((r + 1) * (r + 1) <= v) r++;
    return r;
}
static void tin_frame(i64 alt8) {                        /* the frame's: the height, and the levels' distances by it */
    int L;
    tin_alt8 = alt8 < 0 ? 0 : alt8; tin_alt = tin_alt8 / 256.0;
    for (L = 0; L < TIN_L - 1; L++) {
        i64 a2 = tin_alt8 * tin_alt8, r8 = (i64)TIN_R[L] * 256, hi = r8 - TIN_T / 2 * 256, lo = hi - (i64)TIN_W[L] * 256;
        tin_rt8[L] = tin_isqrt(r8 * r8 - a2); tin_hi8[L] = tin_isqrt(hi * hi - a2); tin_lo8[L] = lo > 0 ? tin_isqrt(lo * lo - a2) : 0;
        tin_rw[L] = tin_hi8[L] > tin_lo8[L] ? ((i64)1 << 24) / (tin_hi8[L] - tin_lo8[L]) : 0;
    }
    tin_frame_ok = 1;
}
static i64 tin_d8(i64 x8, i64 z8) {
    i64 dx = x8 - (i64)llround(tin_ux * 256), dz = z8 - (i64)llround(tin_uz * 256);
    if (dx < 0) dx = -dx;
    if (dz < 0) dz = -dz;
    return dx > dz ? dx : dz;
}
static int tin_level(int tx, int tz, int cx, int cz) {  /* a 16-cell tile's level by its distance */
    i64 d = tin_d8(((i64)tx * TIN_T + TIN_T / 2) * 256, ((i64)tz * TIN_T + TIN_T / 2) * 256);
    int L;
    (void)cx; (void)cz;
    if (!tin_frame_ok) tin_frame(0);
    for (L = 0; L < TIN_L - 1 && d >= tin_rt8[L]; L++) ;
    return L;
}
/* -tinbig: a large tile is drawn (the last level) when every 16-cell tile under it is that far; till then those are
   drawn at the level before it, slid all the way: on the last level's surface already */
static int tin_bigfar(int tx, int tz) {
    int f = TIN_TS(TIN_L - 1) / TIN_T, bx = (int)floor((double)tx / f) * f, bz = (int)floor((double)tz / f) * f, i, j;
    for (j = 0; j < f; j++)
        for (i = 0; i < f; i++) if (tin_level(bx + i, bz + j, 0, 0) < TIN_L - 1) return 0;
    return 1;
}
static int tin_dlevel(int tx, int tz) {                 /* the level a 16-cell tile's ground is drawn at */
    int L = tin_level(tx, tz, 0, 0);
    if (TIN_TS(TIN_L - 1) == TIN_T) return L;
    return tin_bigfar(tx, tz) ? TIN_L - 1 : L > TIN_L - 2 ? TIN_L - 2 : L;
}
/* a vertex's slide (0..1: x, z where it lies in the world) and its height in it */
static int tin_kq(int L, i64 x8, i64 z8) {              /* in 256ths, by the whole-number rule */
    i64 d = tin_d8(x8, z8);
    if (!tin_frame_ok) tin_frame(0);
    if (d >= tin_hi8[L]) return 256;
    if (d <= tin_lo8[L]) return 0;
    return (int)(((d - tin_lo8[L]) * tin_rw[L]) >> 16);
}
static double tin_k(int L, double x, double z) {
    double d = fmax(fabs(x - tin_ux), fabs(z - tin_uz)), k;
    if (!opt_tinmorph || L >= TIN_L - 1) return 0;
    if (pk_int || tin_alt8) return tin_kq(L, (i64)llround(x * 256), (i64)llround(z * 256)) / 256.0;   /* (the pack's tiles, or a height: the rule) */
    k = (d - (TIN_R[L] - TIN_T / 2 - TIN_W[L])) / TIN_W[L];   /* (the model's own tiles on the ground: as they were) */
    return k < 0 ? 0 : k > 1 ? 1 : k;
}
/* -tinpack's shares, in whole numbers. The hot share: 15ths x 256 slid, to 16ths x 256: x 16 / 15 as x 4369 >> 12.
   The low ground's: sand and forest floor each 15ths x 256 slid, grass the rest; the other kind with the most
   anywhere on the triangle (past 115: 0.03) is blended in, its part of the two at each corner, 4096 = all, by a
   table of 65536 / d, d the two's sum / 16 */
static int tin_qhot(const tinv *v, int kq) { return ((v->qht * 256 + v->qdht * kq) * 4369 + 2048) >> 12; }
static int tin_qlow(const tinv *const *v, const int *kq, int own, int *w) {
    static int rc[512];
    int sh[3][3], i, o, best = -1, bmax = 115;
    if (!rc[1]) for (i = 1; i < 512; i++) rc[i] = (65536 + i / 2) / i;
    for (i = 0; i < 3; i++) {
        int S = v[i]->qsd * 256 + v[i]->qdsd * kq[i], F = v[i]->qfo * 256 + v[i]->qdfo * kq[i], O = 3840 - S - F;
        sh[i][0] = S; sh[i][2] = F; sh[i][1] = O < 0 ? 0 : O;
    }
    for (o = 0; o < 3; o++)
        if (o != own)
            for (i = 0; i < 3; i++) if (sh[i][o] > bmax) { bmax = sh[i][o]; best = o; }
    if (best < 0) return -1;
    for (i = 0; i < 3; i++) {
        int d = (sh[i][own] + sh[i][best]) >> 4, n = sh[i][best] >> 4, x = d ? (n * rc[d] + 8) >> 4 : 0;
        w[i] = x > 4096 ? 4096 : x;
    }
    return best;
}
static double tin_slid(int L, double x, double z, double h, double hm) { return h + (hm - h) * tin_k(L, x, z); }
static int opt_tindither = 0;   /* (-tindither: the corners' dither to the next level's materials in the slide. Measured, the ground
                                   alone, 64 frames: the worst frame no better (158 -> 182 at the volcano, 303 -> 308 at the start,
                                   41 -> 55 at the shore), the changes more: off) */
static int tin_fam(int m) { return m == 5 || m == 6 ? 4 : m == 8 ? 7 : m; }   /* (the grass's shades one, the forest floor's one) */
static void tin_gather(const camera *c, stats *st, int cx, int cz) {
    int tx0 = (int)floor((cx - (double)tin_far - TIN_T) / TIN_T), tx1 = (int)floor((cx + (double)tin_far + TIN_T) / TIN_T);
    int tz0 = (int)floor((cz - (double)tin_far) / TIN_T), tz1 = (int)floor((cz + (double)tin_far) / TIN_T), tx, tz, k;
    int bigf = TIN_TS(TIN_L - 1) / TIN_T;                /* (-tinbig: 16-cell tiles a large one's side) */
    static vtx tv[TIN_MAXP + 8];
    static double kv[TIN_MAXP + 8];
    long g0 = st->gen;
    tin_ux = (ring_on ? ring_x : c->x) / 256.0; tin_uz = (ring_on ? ring_z : c->z) / 256.0;
    if (bigf > 1) {                                      /* (whole large tiles: one is drawn from its first 16-cell tile) */
        tx0 = (int)floor((double)tx0 / bigf) * bigf; tx1 = (int)floor((double)tx1 / bigf) * bigf + bigf - 1;
        tz0 = (int)floor((double)tz0 / bigf) * bigf; tz1 = (int)floor((double)tz1 / bigf) * bigf + bigf - 1;
    }
    for (tz = tz0; tz <= tz1; tz++)
        for (tx = tx0; tx <= tx1; tx++) {
            int X0 = tx * TIN_T, Z0 = tz * TIN_T, L, d, ts = TIN_T;
            const tintile *T;
            L = tin_level(tx, tz, cx, cz); (void)d;
            if (bigf > 1) {
                if (tin_bigfar(tx, tz)) { if ((tx & (bigf - 1)) || (tz & (bigf - 1))) continue; L = TIN_L - 1; ts = TIN_TF; }
                else if (L > TIN_L - 2) L = TIN_L - 2;
            }
            T = &tin[L][TIN_TI(L, X0, Z0)];
            st->blocks += opt_cull; st->sram += 2 * opt_cull;
            if (opt_cull && box_out(c, X0, X0 + ts, Z0, Z0 + ts, T->hmin, T->hmax)) { st->bculled++; continue; }
            tin_drawn_tiles[L]++;
            {
                double ox = (tx - (tx & (TIN_NT - 1))) * TIN_T, oz = (tz - (tz & (TIN_NT - 1))) * TIN_T;   /* (where the tile lies in the wrapping world) */
                int bi;
                for (bi = 0; bi < TIN_NB * TIN_NB; bi++) {
                    const tinblk *B = &T->b[bi];
                    if (!B->nt) continue;
                    st->blocks += opt_cull; st->sram += 2 * opt_cull;   /* (its box, 2 B) */
                    if (opt_cull && box_out(c, (int)floor(B->x0 + ox), (int)ceil(B->x1 + ox), (int)floor(B->z0 + oz), (int)ceil(B->z1 + oz), B->hmin, B->hmax)) { st->bculled++; continue; }
                    st->sram += 3 * B->nv + 4 * B->nt;   /* (the hardware's: 3 B a vertex, 4 B a triangle) */
                    for (k = 0; k < B->nv; k++) {
                        double wx = B->v[k].x + ox, wz = B->v[k].z + oz;
                        kv[k] = tin_k(L, wx, wz);
                        tv[k] = transform_q(c, (i64)llround(wx * 256), (i64)llround(wz * 256), (i64)llround((B->v[k].h + (B->v[k].hm - B->v[k].h) * kv[k]) * 256));
                    }
                    for (k = 0; k < B->nt; k++) {
                        const tintri *t = &B->t[k];
                        vtx a = tv[t->a], b = tv[t->b], q = tv[t->c];
                        int m = t->m, A = t->m & 15, Bm = -1, i2;
                        a.mw = b.mw = q.mw = (int)(t->m >> 8) * 256;   /* (a second material's share, as the blend's plane, flat) */
                        if ((t->m & 15) == 4 && opt_grassbake) {   /* the grass: its shade per vertex (the cells' baked share), slid as the heights */
                            const tinv *va = &B->v[t->a], *vb = &B->v[t->b], *vc = &B->v[t->c];
                            a.mw = (int)lrint((va->g + (va->gm - va->g) * kv[t->a]) * 256);
                            b.mw = (int)lrint((vb->g + (vb->gm - vb->g) * kv[t->b]) * 256);
                            q.mw = (int)lrint((vc->g + (vc->gm - vc->g) * kv[t->c]) * 256);
                            m = 4 | 5 << 4 | 8 << 8;
                        }
                        if (tin_lmerge() && A == 13) {             /* -lavadither: the crust and the glow by the hot shares */
                            const tinv *va = &B->v[t->a], *vb = &B->v[t->b], *vc = &B->v[t->c];
                            a.mw = (int)lrint((va->ht + (va->htm - va->ht) * kv[t->a]) * 16 * 256);
                            b.mw = (int)lrint((vb->ht + (vb->htm - vb->ht) * kv[t->b]) * 16 * 256);
                            q.mw = (int)lrint((vc->ht + (vc->htm - vc->ht) * kv[t->c]) * 16 * 256);
                            m = 13 | 11 << 4 | 8 << 8;
                        }
                        if (pk_int && tin_lmerge() && A == 13) {   /* (the pack's: the hot shares by the whole-number rule) */
                            a.mw = tin_qhot(&B->v[t->a], (int)lrint(kv[t->a] * 256)); b.mw = tin_qhot(&B->v[t->b], (int)lrint(kv[t->b] * 256)); q.mw = tin_qhot(&B->v[t->c], (int)lrint(kv[t->c] * 256));
                        }
                        if (pk_int && TIN_SR > 0 && tin_low(A) >= 0 && !t->sea) {   /* (the pack's: the low ground's band by the whole-number rule) */
                            static const int LOWQ[3] = { 3, 4, 7 };
                            const tinv *v3[3] = { &B->v[t->a], &B->v[t->b], &B->v[t->c] };
                            int kq3[3] = { (int)lrint(kv[t->a] * 256), (int)lrint(kv[t->b] * 256), (int)lrint(kv[t->c] * 256) }, w3[3], own = tin_low(A), best = tin_qlow(v3, kq3, own, w3);
                            if (best >= 0) { a.mw = w3[0]; b.mw = w3[1]; q.mw = w3[2]; m = LOWQ[own] | LOWQ[best] << 4 | 8 << 8; }
                        } else
                        if (TIN_SR > 0 && tin_low(A) >= 0 && !t->sea) {   /* the low ground's three: a band, dithered */
                            static const int LOWM[3] = { 3, 4, 7 };   /* (the forest floor's band: its main shade) */
                            int ci[3] = { t->a, t->b, t->c }, own = tin_low(A), o, best = -1;
                            double sh[3][3], bmax = 0.03;
                            for (i2 = 0; i2 < 3; i2++) {
                                const tinv *v = &B->v[ci[i2]];
                                double kk = kv[ci[i2]], S = v->sd + (v->sdm - v->sd) * kk, F = v->fo + (v->fom - v->fo) * kk;
                                sh[i2][0] = S; sh[i2][2] = F; sh[i2][1] = 1 - S - F < 0 ? 0 : 1 - S - F;
                            }
                            for (o = 0; o < 3; o++)
                                if (o != own)
                                    for (i2 = 0; i2 < 3; i2++) if (sh[i2][o] > bmax) { bmax = sh[i2][o]; best = o; }
                            if (best >= 0) {
                                int w[3];
                                for (i2 = 0; i2 < 3; i2++) {
                                    double so = sh[i2][own], sb = sh[i2][best], f = so + sb > 1e-6 ? sb / (so + sb) : 0;
                                    w[i2] = (int)lrint(f * 16 * 256);
                                }
                                a.mw = w[0]; b.mw = w[1]; q.mw = w[2];
                                m = LOWM[own] | LOWM[best] << 4 | 8 << 8;
                            }
                        }
                        if (t->fl == 7) {                         /* (-tinpack: the scorched fringe as the pack carries it: the crust's share a corner, 16ths x 16) */
                            a.mw = t->fv[0] * 16; b.mw = t->fv[1] * 16; q.mw = t->fv[2] * 16; m = (m & 15) | 13 << 4 | 8 << 8;
                        } else
                        if (!pk_int && tin_lfringe() && tin_lvf && A > 2 && A != 11 && A != 13 && !t->sea && !t->fl) {   /* (the pack's tiles carry it: fl 7, above) */   /* by the lava: scorched (the crust over its own, thinning out) */
                            const tinv *vf[3] = { &B->v[t->a], &B->v[t->b], &B->v[t->c] };
                            int w[3], any = 0;
                            double e0 = hypot(vf[0]->x - vf[1]->x, vf[0]->z - vf[1]->z), e1 = hypot(vf[1]->x - vf[2]->x, vf[1]->z - vf[2]->z), e2 = hypot(vf[2]->x - vf[0]->x, vf[2]->z - vf[0]->z);
                            double el = fmax(e0, fmax(e1, e2)), fk = el > 3 ? 3 / el * 3 / el : 1;   /* (a long triangle carried it out along itself, a streak: less of it there) */
                            for (i2 = 0; i2 < 3; i2++) {
                                double f = (tin_bil(tin_lvf, vf[i2]->x, vf[i2]->z) - 0.04) * 2.2 * fk;
                                w[i2] = (int)lrint((f < 0 ? 0 : f > 0.85 ? 0.85 : f) * 16 * 256);
                                any |= w[i2] > 128;
                            }
                            if (any) { a.mw = w[0]; b.mw = w[1]; q.mw = w[2]; m = (m & 15) | 13 << 4 | 8 << 8; }
                        }
                        if (opt_tindither && (kv[t->a] > 0 || kv[t->b] > 0 || kv[t->c] > 0)) {
                            /* in the slide: the next level's material where a corner's differs, by the corner's slide */
                            for (i2 = 0; i2 < 3; i2++) if (tin_fam(t->mc[i2]) != tin_fam(A)) { if (Bm < 0 || t->mc[i2] == Bm) Bm = t->mc[i2]; }
                            if (Bm >= 0) {
                                int ci[3] = { t->a, t->b, t->c }, w[3];
                                for (i2 = 0; i2 < 3; i2++) w[i2] = tin_fam(t->mc[i2]) == tin_fam(Bm) ? (int)lrint(kv[ci[i2]] * 16 * 256) : 0;
                                a.mw = w[0]; b.mw = w[1]; q.mw = w[2];
                                m = A | Bm << 4 | 8 << 8;
                            }
                        }
                        if (t->fl == 6) {                         /* a cliff's face: its height the blend's plane, its top's and its foot's heights */
                            const tinv *vv7[3] = { &B->v[t->a], &B->v[t->b], &B->v[t->c] };
                            double ht7 = 0, hf7 = 0;
                            int q7, nt7 = 0, nf7 = 0;
                            for (q7 = 0; q7 < 3; q7++) { if (vv7[q7]->cside > 0) { ht7 += t->fv[q7]; nt7++; } else { hf7 += t->fv[q7]; nf7++; } }
                            m = t->m; a.mw = t->fv[0] * 64; b.mw = t->fv[1] * 64; q.mw = t->fv[2] * 64;
                            cur_flow = 5; cur_fsp = nt7 ? (int)lrint(ht7 / nt7) : 255; cur_fdx = (int8_t)(uint8_t)(nf7 ? (int)lrint(hf7 / nf7) : 0); cur_fdy = 0;
                        } else
                        if (t->fl && t->fl != 7) {                /* a fall, its edge, its foot's apron, a rim: the blend's share a corner */
                            int lv = is_lava(t->m & 15) || is_lava((t->m >> 4) & 15);
                            m = t->m; a.mw = t->fv[0] * 256; b.mw = t->fv[1] * 256; q.mw = t->fv[2] * 256;
                            if (t->fl != 5) {                     /* (a rim is still) */
                                cur_fdx = 0; cur_fdy = 1; cur_fsp = t->fl == 3 ? 3 : 10;
                                cur_flow = t->fl == 4 ? 1 : lv ? 3 : t->fl == 1 ? 2 : 1;   /* (an edge: streaks; lava: plates; a waterfall: its crest and ramp) */
                                if (lv) cur_fsp = LAVA_SLOW(cur_fsp);
                            }
                        } else if (pk_int) {
                            /* (the pack's tiles: a running river's material is in the triangle; the flow's way, the patterns', isn't carried) */
                        } else if ((A <= 2 && A && iw_at((int)floor((B->v[t->a].x + B->v[t->b].x + B->v[t->c].x) / 3 + ox), (int)floor((B->v[t->a].z + B->v[t->b].z + B->v[t->c].z) / 3 + oz)))
                                   || (opt_volcano && (A == 11 || A == 13))) {   /* a river, a lava flow: it runs downhill */
                            const tinv *vv3[3] = { &B->v[t->a], &B->v[t->b], &B->v[t->c] };
                            double fx[3], fz[3], fh[3];
                            int q3;
                            for (q3 = 0; q3 < 3; q3++) { fx[q3] = vv3[q3]->x + ox; fz[q3] = vv3[q3]->z + oz; fh[q3] = vv3[q3]->h; }
                            if (flow_runs((fx[0] + fx[1] + fx[2]) / 3, (fz[0] + fz[1] + fz[2]) / 3, (fh[0] + fh[1] + fh[2]) / 3)) {   /* (its cell's flow: a pool's still) */
                                /* (the material by the world alone; the pattern's way by the camera, where it can be told) */
                                if (flow_cell(c, (fx[0] + fx[1] + fx[2]) / 3, (fz[0] + fz[1] + fz[2]) / 3, (fh[0] + fh[1] + fh[2]) / 3) && is_lava(A)) { cur_fsp = LAVA_SLOW(cur_fsp); cur_flow = 3; }
                                if (!(tin_lmerge() && A == 13)) { m = flow_mat(m & 15); a.mw = b.mw = q.mw = (int)(m >> 8) * 256; }   /* (-lavadither: its corners' hot shares stand: the core glows through the plates, the sides crust) */
                            }
                        }
                        cur_land = 1;
                        cur_sea = t->sea;
                        {   /* (the editor's pick: a mesh triangle, its corners in 16ths of a cell where they lie) */
                            const tinv *vv[3] = { &B->v[t->a], &B->v[t->b], &B->v[t->c] };
                            int q2;
                            cur_src.r = TIN_SRC | L;
                            for (q2 = 0; q2 < 3; q2++) { cur_src.x[q2] = (int)lrint((vv[q2]->x + ox) * 16); cur_src.z[q2] = (int)lrint((vv[q2]->z + oz) * 16); }
                        }
                        triangle(&a, &b, &q, t->sea && !t->fl ? waterify(m) : m, tin_s(t->m, t->s, t->dk), st);
                        cur_src.r = -1;
                        cur_flow = 0;
                        cur_sea = 0; cur_land = 0;
                    }
                }
                {   /* the skirts: down from a side whose neighbour is at another level, both ways (seen from either) */
                    int nl[4] = { tin_dlevel(tx, tz - 1), tin_dlevel(tx, tz + 1), tin_dlevel(tx - 1, tz), tin_dlevel(tx + 1, tz) };
                    double drop = (opt_tinmorph ? 0 : TIN_E[L]) + TIN_E[L < TIN_L - 1 ? L + 1 : L] + 1;   /* (slid: the edges meet but for the rounding, a pixel or two deep far off) */
                    for (k = 0; k < T->nseg; k++) {
                        const tinseg *g = &T->seg[k];
                        vtx a, b, a2, b2, p, q, r;
                        double ha, hb;
                        int nls = nl[g->side];
                        if (ts > TIN_T) {                /* (a large tile: the 16-cell tile across this segment) */
                            int nx = (int)floor(((g->a.x + g->b.x) / 2 + ox) / TIN_T), nz = (int)floor(((g->a.z + g->b.z) / 2 + oz) / TIN_T);
                            nls = g->side == 0 ? tin_dlevel(nx, tz - 1) : g->side == 1 ? tin_dlevel(nx, tz + bigf) : g->side == 2 ? tin_dlevel(tx - 1, nz) : tin_dlevel(tx + bigf, nz);
                        }
                        if ((opt_tinmorph ? nls >= L : nls == L) || !opt_tinskirt) continue;   /* (slid: the coarser tile's only) */
                        ha = tin_slid(L, g->a.x + ox, g->a.z + oz, g->a.h, g->a.hm); hb = tin_slid(L, g->b.x + ox, g->b.z + oz, g->b.h, g->b.hm);
                        st->sram += 7;                   /* (a segment: two vertices' indices, its material and light) */
                        a = transform_q(c, (i64)llround((g->a.x + ox) * 256), (i64)llround((g->a.z + oz) * 256), (i64)llround(ha * 256));
                        b = transform_q(c, (i64)llround((g->b.x + ox) * 256), (i64)llround((g->b.z + oz) * 256), (i64)llround(hb * 256));
                        a2 = transform_q(c, (i64)llround((g->a.x + ox) * 256), (i64)llround((g->a.z + oz) * 256), (i64)llround((ha - drop) * 256));
                        b2 = transform_q(c, (i64)llround((g->b.x + ox) * 256), (i64)llround((g->b.z + oz) * 256), (i64)llround((hb - drop) * 256));
                        a.mw = b.mw = a2.mw = b2.mw = (int)(g->m >> 8) * 256;
                        cur_land = 1; cur_sea = g->sea;
                        p = a; q = b; r = b2; triangle(&p, &q, &r, g->sea ? waterify(g->m) : g->m, tin_s(g->m, g->s, 255), st);
                        p = a; q = b2; r = a2; triangle(&p, &q, &r, g->sea ? waterify(g->m) : g->m, tin_s(g->m, g->s, 255), st);
                        p = a; q = b2; r = b; triangle(&p, &q, &r, g->sea ? waterify(g->m) : g->m, tin_s(g->m, g->s, 255), st);
                        p = a; q = a2; r = b2; triangle(&p, &q, &r, g->sea ? waterify(g->m) : g->m, tin_s(g->m, g->s, 255), st);
                        cur_sea = 0; cur_land = 0;
                        tin_skirts++;
                    }
                }
            }
        }
    if (front_cap) return;                               /* (-frontdump: the ground alone) */
    if (pk_props_on) props_draw(c, st, tx0, tx1, tz0, tz1);   /* -tinpack: the same pieces, baked to triangles by tile */
    else {
    if (ncliff) cliff_lips(c, st);                       /* the overhangs */
    if (nroof) roofs_draw(c, st);                        /* the roofs: land bridges, tunnels */
    if (ncliff && opt_fallvol) cliff_fallvol(c, st);     /* the falls' volume */
    if (ncliff) cliff_mist(c, st);                       /* the falls' mist, the steam */
    }
    {   /* (the stats charge each triangle made the grid's vertex fetch, 3 B x 3/4: these have theirs in sram) */
        long n = st->gen - g0;
        st->sram -= 3 * (n / 2 + n / 4);
    }
}

/* ---- -frontdump: a frame for the front end's check (emu/r3d_front.h, r3d_frontcheck) ----
   <frame>.fin: what the front end is given (the camera, the rings' centre, the height, the reach, the world's
   curve, the look's switches), then the ground's calls as the model makes them from the pack, every tile in reach
   (no culling: that is the bands', later), as the .vtx's 41 B records, their band bits 0:
      0 "R3FI"   4 calls   8 the camera x, y, z (8 each)   32 yaw, pitch, their 64ths (4 each)   48 the rings'
      centre x, z, 256ths (8 each)   64 the height, 256ths (8)   72 the reach   76 the curve's k   80 the fall's
      start, its k   88 a height unit (HS)   92 the switches (bit 0 the slide, 1 the skirts, 2 the flat ground,
      3 the merge (12: -split with it), 4 gray mountains, 5 the blend's plane, 6 the grass's bake, 7 the lava's dither, 8 the low
      ground's band, 9 the volcano, 10 large last tiles, 11 the colour families)   96 the flat ground's level
      100 the ground flag and 104 the kind the calls are made in   108 the gather's centre cell x, z   116 the
      levels' reaches (3), 128 their slides' widths (3), 140 the skirts' drops x 256 (4)   156 the baked pieces'
      calls, 160 the low woods' bodies', after the ground's (the head's count is all three)   164 the frame's
      number (the sway, the mist's pattern)   168 the bands (12, of 16 lines)   172 the focal length   176 the
      near plane   180 0 ... 192   192 the pines' calls (after the bodies'; the head's count is all four parts)
      196 the hash's seed   200 the pines' numbers (pine_frame, r3d_ref.c): their reach, the loop's, the dense
      reach, the low woods', their trees', the trunks' at a wood's edge and inside, the trunk's band's half, all
      in 16ths of a cell (8 x 4)   232 the kinds' heights (3 x 4)   244 a low wood's floor   248 a trunk's faces'
      lights (4)   252 a crown's (kind, turn, face: 96)   348 the kinds the calls are made in: a pine's crown, a
      trunk, a low wood's tree (3)   352 -treescale's distance, 16ths of a cell (0: none)   356 0 ... 512
   After those calls: a count for each band (4 each), then each band's calls: the same three parts with the
   culling on, the band's rows the pass's (a tile's box, a block's, a piece's blob's, a body's blob's) */
static int opt_frontdump = 0;
static void tin_front_dump(const camera *c, const char *prefix) {
    uint8_t hd[512], *sb = vd_buf;
    int sn = vd_n, sc = vd_cap, cull0 = opt_cull, L, i, nfull, nband[12];
    int cx = (int)(((ring_on ? ring_x : c->x) >> 8) & ~(i64)3) + opt_snap, cz = (int)(((ring_on ? ring_z : c->z) >> 8) & ~(i64)3) + opt_snap;
    char path[600];
    stats st;
    FILE *f;
    if (!pk_int) { fprintf(stderr, "-frontdump wants -tinpack\n"); exit(1); }
    memset(&st, 0, sizeof st); memset(hd, 0, sizeof hd);
    tin_frame(opt_tinalt ? c->y - (i64)rground8(c->x, c->z) * HS / 256 : 0);
    tin_far = tin_reach8(tin_alt8);
    if (opt_tinalt) FALL_R0 = tin_far - 64;
    vd_buf = NULL; vd_n = vd_cap = 0; opt_cull = 0; front_cap = 1;
    cur_terr = 1; cur_kind = K_GROUND; cur_shadow = 0; cur_fine = 0; cur_a = 16; cur_pat = 0;
    tin_gather(c, &st, cx, cz);
    {   /* the baked pieces, then the low woods' bodies, as the gather and the forest's draw them */
        int ng = vd_n, np2, bigf = TIN_TS(TIN_L - 1) / TIN_T;
        int tx0 = (int)floor((cx - (double)tin_far - TIN_T) / TIN_T), tx1 = (int)floor((cx + (double)tin_far + TIN_T) / TIN_T);
        int tz0 = (int)floor((cz - (double)tin_far) / TIN_T), tz1 = (int)floor((cz + (double)tin_far) / TIN_T);
        if (bigf > 1) {
            tx0 = (int)floor((double)tx0 / bigf) * bigf; tx1 = (int)floor((double)tx1 / bigf) * bigf + bigf - 1;
            tz0 = (int)floor((double)tz0 / bigf) * bigf; tz1 = (int)floor((double)tz1 / bigf) * bigf + bigf - 1;
        }
        if (pk_props_on) props_draw(c, &st, tx0, tx1, tz0, tz1);
        np2 = vd_n;
        if (pk_domes_on) domes_draw(c, &st);
        vd_put(hd + 156, np2 - ng, 4); vd_put(hd + 160, vd_n - np2, 4); vd_put(hd + 164, anim_t, 4);
        np2 = vd_n;
        if (pk_pines_on && opt_trees) { cur_terr = 1; pines_draw(c, &st); }
        vd_put(hd + 192, vd_n - np2, 4);
        {
            int a2, b2, c2;
            vd_put(hd + 196, opt_seed, 4);
            vd_put(hd + 200, pinep.R16, 4); vd_put(hd + 204, pinep.LOOP16, 4); vd_put(hd + 208, pinep.D16, 4); vd_put(hd + 212, pinep.FR16, 4);
            vd_put(hd + 216, pinep.TREE16, 4); vd_put(hd + 220, pinep.TRE16, 4); vd_put(hd + 224, pinep.TRI16, 4); vd_put(hd + 228, pinep.HB16, 4);
            for (a2 = 0; a2 < 3; a2++) vd_put(hd + 232 + 4 * a2, pinep.H[a2], 4);
            vd_put(hd + 244, pinep.FFL, 4);
            for (a2 = 0; a2 < 4; a2++) hd[248 + a2] = (uint8_t)pinep.lt[a2];
            for (a2 = 0; a2 < 3; a2++) for (b2 = 0; b2 < 8; b2++) for (c2 = 0; c2 < 4; c2++) hd[252 + a2 * 32 + b2 * 4 + c2] = (uint8_t)pinep.lc[a2][b2][c2];
            hd[348] = K_PINE; hd[349] = K_TRUNK; hd[350] = K_BROAD;
            vd_put(hd + 352, pinep.SC16, 4);
        }
        cur_terr = 1; cur_kind = K_GROUND; cur_shadow = 0; cur_fine = 0; cur_a = 16; cur_pat = 0;
    }
    nfull = vd_n;
    {   /* the bands: the same with the culling on, a band's rows at a time */
        int b, y0s = band_y0, y1s = band_y1, bigf = TIN_TS(TIN_L - 1) / TIN_T;
        int tx0 = (int)floor((cx - (double)tin_far - TIN_T) / TIN_T), tx1 = (int)floor((cx + (double)tin_far + TIN_T) / TIN_T);
        int tz0 = (int)floor((cz - (double)tin_far) / TIN_T), tz1 = (int)floor((cz + (double)tin_far) / TIN_T);
        if (bigf > 1) {
            tx0 = (int)floor((double)tx0 / bigf) * bigf; tx1 = (int)floor((double)tx1 / bigf) * bigf + bigf - 1;
            tz0 = (int)floor((double)tz0 / bigf) * bigf; tz1 = (int)floor((double)tz1 / bigf) * bigf + bigf - 1;
        }
        opt_cull = 1;
        for (b = 0; b < 12; b++) {
            int n0 = vd_n;
            band_y0 = b * 16; band_y1 = b * 16 + 16;
            tin_gather(c, &st, cx, cz);
            if (pk_props_on) props_draw(c, &st, tx0, tx1, tz0, tz1);
            if (pk_domes_on) domes_draw(c, &st);
            if (pk_pines_on && opt_trees) { cur_terr = 1; pines_draw(c, &st); }
            cur_terr = 1; cur_kind = K_GROUND; cur_shadow = 0; cur_fine = 0; cur_a = 16; cur_pat = 0;
            nband[b] = vd_n - n0;
        }
        band_y0 = y0s; band_y1 = y1s;
        vd_put(hd + 168, 12, 4); vd_put(hd + 172, opt_focal, 4); vd_put(hd + 176, ZNEAR, 4);
    }
    front_cap = 0; opt_cull = cull0;
    memcpy(hd, "R3FI", 4);
    vd_put(hd + 4, nfull, 4);
    vd_put(hd + 8, c->x, 8); vd_put(hd + 16, c->y, 8); vd_put(hd + 24, c->z, 8);
    vd_put(hd + 32, c->yaw, 4); vd_put(hd + 36, c->pitch, 4); vd_put(hd + 40, cam_yf, 4); vd_put(hd + 44, cam_pf, 4);
    vd_put(hd + 48, (i64)llround(tin_ux * 256), 8); vd_put(hd + 56, (i64)llround(tin_uz * 256), 8); vd_put(hd + 64, tin_alt8, 8);
    vd_put(hd + 72, tin_far, 4); vd_put(hd + 76, opt_curv, 4); vd_put(hd + 80, FALL_R0, 4); vd_put(hd + 84, opt_fall, 4); vd_put(hd + 88, HS, 4);
    vd_put(hd + 92, (opt_tinmorph != 0) | (opt_tinskirt != 0) << 1 | (opt_flatground != 0) << 2 | (opt_merge != 0) << 3 | (opt_graymtn != 0) << 4 | (opt_matblend != 0) << 5
                    | (opt_grassbake != 0) << 6 | (tin_lmerge() != 0) << 7 | (TIN_SR > 0) << 8 | (opt_volcano != 0) << 9 | (TIN_TS(TIN_L - 1) > TIN_T) << 10 | (opt_fam != 0) << 11 | (opt_split != 0) << 12, 4);
    vd_put(hd + 96, opt_flatlevel, 4); vd_put(hd + 100, 1, 4); vd_put(hd + 104, K_GROUND, 4); vd_put(hd + 108, cx, 4); vd_put(hd + 112, cz, 4);
    for (L = 0; L < TIN_L - 1; L++) { vd_put(hd + 116 + 4 * L, TIN_R[L], 4); vd_put(hd + 128 + 4 * L, TIN_W[L], 4); }
    for (L = 0; L < TIN_L; L++) vd_put(hd + 140 + 4 * L, (i64)llround(((opt_tinmorph ? 0 : TIN_E[L]) + TIN_E[L < TIN_L - 1 ? L + 1 : L] + 1) * 256), 4);
    snprintf(path, sizeof path, "%s.fin", prefix);
    f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "can't write %s\n", path); exit(1); }
    fwrite(hd, 1, sizeof hd, f);
    fwrite(vd_buf, 1, (size_t)nfull * VTX_B, f);
    for (i = 0; i < 12; i++) { uint8_t q4[4]; vd_put(q4, nband[i], 4); fwrite(q4, 1, 4, f); }
    fwrite(vd_buf + (size_t)nfull * VTX_B, 1, (size_t)(vd_n - nfull) * VTX_B, f);
    fclose(f);
    free(vd_buf);
    vd_buf = sb; vd_n = sn; vd_cap = sc;
}

/* ---- the flow's bake (see flowmap, r3d_ref.c): each body of liquid toward its mouth ----
 * A river painted over rolling ground ran down each rise's own slope: its way turning about along its course. A
 * river runs one way. So, a connected body of one liquid (8 ways) at a time: its mouth is where it comes to a
 * cliff's top edge (a fall), else its lowest cells; every cell's distance to the mouth through the liquid (a
 * flood); a channel's cell flows toward the less distance (the distances' slope over 2 cells round it), so along
 * its course whatever the ground does. A pool's cell (round or wide) is still; a steep one runs straight
 * downhill (a cascade). An edit makes the bodies it touches again */
static uint32_t *fl_seen, fl_stamp;
static int32_t *fl_dist, *fl_q;
#define FL_ID(x, z) ((((z) & (GN - 1)) * GN) + ((x) & (GN - 1)))
static void flow_body(int sx, int sz, int k) {
    int n = 0, head, i, j, q, nm = 0, hmin = 256, hmax = -1;
    uint32_t me = ++fl_stamp;
    fl_q[n++] = FL_ID(sx, sz); fl_seen[FL_ID(sx, sz)] = me;
    for (head = 0; head < n; head++) {                   /* the body */
        int x = fl_q[head] % GN, z = fl_q[head] / GN;
        for (j = -1; j <= 1; j++)
            for (i = -1; i <= 1; i++) {
                int id = FL_ID(x + i, z + j);
                if (fl_seen[id] != me && liq_kind(x + i, z + j) == k) {
                    if (ncliff) {                             /* (not across a cliff: the stream above a fall and the water under it are two bodies) */
                        double d0, d1, nx, nz;
                        int s0 = 0, s1 = 0, c0, c1;
                        c0 = cliff_near(x, z, 1.5, &d0, &s0, &nx, &nz) ? cl_last : -1;
                        c1 = cliff_near(x + i, z + j, 1.5, &d1, &s1, &nx, &nz) ? cl_last : -1;
                        if (c0 >= 0 && c0 == c1 && s0 != s1) continue;
                    }
                    fl_seen[id] = me; fl_q[n++] = id;
                }
            }
    }
    for (q = 0; q < n; q++) { fl_dist[fl_q[q]] = -1; if (hgt[fl_q[q]] < hmin) hmin = hgt[fl_q[q]]; if (hgt[fl_q[q]] > hmax) hmax = hgt[fl_q[q]]; }
    {   /* its mouth: at a cliff's top edge (a fall); else its lowest */
        static int32_t *bq; static int cbq;
        int nb = 0, hb;
        if (cbq < n) { cbq = n + 1024; bq = realloc(bq, sizeof *bq * cbq); }
        if (k == 2) { for (q = 0; q < n; q++) if (hgt[fl_q[q]] >= hmax) { fl_dist[fl_q[q]] = 0; bq[nb++] = fl_q[q]; nm++; } }   /* (lava: from its source, its highest: below) */
        for (q = 0; q < n && ncliff && k != 2; q++) {
            double d, nx, nz;
            int sd, x = fl_q[q] % GN, z = fl_q[q] / GN;
            if (cliff_near(x, z, 1.5, &d, &sd, &nx, &nz) && sd > 0 && cliffs[cl_last].slope <= 0) { fl_dist[fl_q[q]] = 0; bq[nb++] = fl_q[q]; nm++; }
        }
        if (!nm) for (q = 0; q < n; q++) if (hgt[fl_q[q]] <= hmin) { fl_dist[fl_q[q]] = 0; bq[nb++] = fl_q[q]; nm++; }
        for (hb = 0; hb < nb; hb++) {                    /* each cell's distance to it, through the liquid */
            int x = bq[hb] % GN, z = bq[hb] / GN;
            for (j = -1; j <= 1; j++)
                for (i = -1; i <= 1; i++) {
                    int id = FL_ID(x + i, z + j);
                    if (fl_seen[id] == me && fl_dist[id] < 0) { fl_dist[id] = fl_dist[bq[hb]] + 1; bq[nb++] = id; }
                }
        }
    }
    for (q = 0; q < n; q++) {                            /* each cell: a cascade, a channel toward the mouth, or a pool */
        int x = fl_q[q] % GN, z = fl_q[q] / GN, c = 0, out = 0;
        double sxx = 0, szz = 0, sxz = 0, sx2 = 0, sz2 = 0, sh = 0, sxh = 0, szh = 0;
        double mx, mz, mh, cxx, czz, cxz, chx, chz, det, gx = 0, gz = 0, d, l1, l2, g, ux = 0, uz = 0;
        for (j = -FLW_R; j <= FLW_R; j++)
            for (i = -FLW_R; i <= FLW_R; i++)
                if (fl_seen[FL_ID(x + i, z + j)] == me) {
                    double hh = hgt[FL_ID(x + i, z + j)];
                    c++; sx2 += i; sz2 += j; sh += hh; sxx += i * i; szz += j * j; sxz += i * j; sxh += i * hh; szh += j * hh;
                }
        if (c >= 3) {
            mx = sx2 / c; mz = sz2 / c; mh = sh / c;
            cxx = sxx / c - mx * mx; czz = szz / c - mz * mz; cxz = sxz / c - mx * mz;
            chx = sxh / c - mx * mh; chz = szh / c - mz * mh;
            det = cxx * czz - cxz * cxz;
            if (det > 1e-6) { gx = (chx * czz - chz * cxz) / det; gz = (chz * cxx - chx * cxz) / det; }
            g = hypot(gx, gz) * HS / 256.0;
            d = sqrt((cxx - czz) * (cxx - czz) / 4 + cxz * cxz);
            l1 = (cxx + czz) / 2 + d; l2 = (cxx + czz) / 2 - d;
            if (k == 2) {   /* lava runs along its course: away from its source (the body's highest cells), by each cell's distance from it
                               through the lava (the distances' slope over 2 cells round it), whatever the ground does under it. It ran
                               down the ground's own slope: at a flow's foot the ground dips back toward the cone, and the lava there ran
                               back up its course (John: "some of it flows upwards"). Its speed by the ground's slope (a plane through
                               the 7 x 7 cells), 3 at least: it creeps on the flat. Its source's own cells are still (a crater's lake) */
                double sxh2 = 0, szh2 = 0, g2;
                for (j = -3; j <= 3; j++) for (i = -3; i <= 3; i++) { double hh = hgt[FL_ID(x + i, z + j)]; sxh2 += i * hh; szh2 += j * hh; }
                g2 = hypot(sxh2, szh2) / 196 * HS / 256.0;
                for (j = -2; j <= 2; j++)
                    for (i = -2; i <= 2; i++) {
                        int id = FL_ID(x + i, z + j);
                        if (fl_seen[id] == me && fl_dist[id] >= 0) { ux += i * (double)(fl_dist[id] - fl_dist[fl_q[q]]); uz += j * (double)(fl_dist[id] - fl_dist[fl_q[q]]); }
                    }
                if (fl_dist[fl_q[q]] > 0 && hypot(ux, uz) > 1e-9) out = 3 + (int)fmin(12, g2 * 14);
                if (out && g2 >= 0.3 && ux * -sxh2 + uz * -szh2 < 0) out = 0;   /* (its course up steep ground, by a crater's rim: still, a crust; not run uphill) */
            }
            if (out) ;
            else if (g > FLW_STEEP) { ux = -gx; uz = -gz; out = 4 + (int)fmin(11, g * 8); }   /* a cascade: straight down */
            else if (sqrt(l1 / (l2 < 0.08 ? 0.08 : l2)) >= FLW_LONG && c < 0.6 * (2 * FLW_R + 1) * (2 * FLW_R + 1)) {   /* a channel */
                double along;
                for (j = -2; j <= 2; j++)                /* toward the less distance to the mouth */
                    for (i = -2; i <= 2; i++) {
                        int id = FL_ID(x + i, z + j);
                        if (fl_seen[id] == me && fl_dist[id] >= 0) { ux -= i * (double)(fl_dist[id] - fl_dist[fl_q[q]]); uz -= j * (double)(fl_dist[id] - fl_dist[fl_q[q]]); }
                    }
                along = hypot(ux, uz) > 1e-9 ? -(gx * ux + gz * uz) / hypot(ux, uz) * HS / 256.0 : 0;   /* (how steeply down its way) */
                out = 3 + (int)fmin(9, fmax(0, along) * 14);
            }
        }
        if (out && hypot(ux, uz) > 1e-9) flowmap[fl_q[q]] = (uint8_t)(((int)lrint(atan2(uz, ux) / (M_PI / 8)) & 15) | out << 4);
        else flowmap[fl_q[q]] = 0;
    }
}
static void flow_bake(int x0, int z0, int x1, int z1) {
    int x, z;
    uint32_t first;
    if (!flowmap) flowmap = calloc((size_t)GN * GN, 1);
    if (!fl_seen) { fl_seen = calloc((size_t)GN * GN, sizeof *fl_seen); fl_dist = malloc(sizeof *fl_dist * GN * GN); fl_q = malloc(sizeof *fl_q * GN * GN); }
    first = fl_stamp + 1;
    for (z = z0; z <= z1; z++)
        for (x = x0; x <= x1; x++) {
            int k = liq_kind(x, z), id = FL_ID(x, z);
            if (!k) { flowmap[id] = 0; continue; }
            if (fl_seen[id] >= first) continue;           /* (a body made this time already) */
            flow_body(x, z, k);
        }
}
/* (FLOWDBG: each liquid's flowing cells against the ground's own way down there (a plane through the 7 x 7 cells
   round it, every cell): still, within 45 degrees of it, 45 to 90, against it; on ground sloping 0.05 or more) */
static void flow_check(void) {
    long n[3][5] = { { 0 } };
    int x, z, i, j;
    for (z = 0; z < GN; z++)
        for (x = 0; x < GN; x++) {
            int k = liq_kind(x, z), f = flowmap[FL_ID(x, z)];
            double sxh = 0, szh = 0, gx, gz, g, a, d;
            if (!k) continue;
            for (j = -3; j <= 3; j++) for (i = -3; i <= 3; i++) { double hh = hgt[FL_ID(x + i, z + j)]; sxh += i * hh; szh += j * hh; }
            gx = sxh / 196; gz = szh / 196; g = hypot(gx, gz) * HS / 256.0;
            if (g < 0.05) { n[k][4]++; continue; }
            if (!(f >> 4)) { n[k][0]++; continue; }
            a = (f & 15) * M_PI / 8;
            d = (cos(a) * -gx + sin(a) * -gz) / hypot(gx, gz);
            n[k][d > 0.707 ? 1 : d > 0 ? 2 : 3]++;
        }
    for (i = 1; i <= 2; i++)
        fprintf(stderr, "flow, %s: on a slope: still %ld, down it %ld, across (45-90) %ld, against %ld; on the flat %ld%c", i == 1 ? "water" : "lava", n[i][0], n[i][1], n[i][2], n[i][3], n[i][4], 10);
}
static void flow_bake_all(void) { flow_bake(0, 0, GN - 1, GN - 1); if (getenv("FLOWDBG")) flow_check(); }
