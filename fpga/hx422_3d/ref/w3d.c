/* ============================================================
 *  w3d.c: the 3D core's world engine, the reference model
 *  (docs/3d-core.md, "The 65816 interface").
 *
 *  The live tables the 65816 writes (mesh sprites, presets, shapes,
 *  lights, the register page), byte for byte as the spec lays them out;
 *  the core's 60 Hz step (the pad, motion, the pass map's walk and fly
 *  rules, solid shapes, sliding, the results and contacts); and the 20 Hz
 *  snapshot the renderer draws (sprite poses resolved, children, the
 *  follow camera, the lights).
 *
 *  Included by r3d_ref.c: it uses the renderer's terrain (hgt, hraw,
 *  CELL, ground8), its meshes, sine table, sprite list and point lights.
 *
 *  r3d_ref [opts] world          the checks (walls, passes, solids,
 *                                contacts against sampling, the layout)
 *  r3d_ref [opts] wfly <dir> <n> a pad-driven flight, stepped at 60 Hz,
 *                                rendered from snapshots at 20
 *  -worldbreak K                 1 walkers ignore WALK, 2 flyers ignore
 *                                the block height, 3 boxes turned the
 *                                wrong way in the narrow test: each must
 *                                fail `world`; 4 a frame held a tick
 *                                too long: must fail `animcheck`
 *  r3d_ref [opts] animcheck      the animations (frames, modes, spins,
 *                                swings, the clock by motion)
 *  wfly env: WFFOLLOW=slot (the camera close behind it), WNOANIM
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

/* ---- the live tables ---- */
typedef struct {
    int32_t x, z, y;                     /* Q8 cells; height x 256 (above the ground with SITS); a child's: offsets */
    uint16_t yaw, pitch, roll;           /* 1024ths */
    uint8_t scale, mesh, flags, preset, parent;
    int16_t vx, vz, vy, fwd;             /* a TV frame */
    int8_t vyaw;
    uint8_t layer, mask, spare;
} wsprite;
#define WF_SHOWN    0x01
#define WF_SHADOW   0x02
#define WF_SITS     0x04
#define WF_COLLIDES 0x08
#define WF_SOLID    0x10
#define WF_CHILD    0x20
#define WF_MOVES    0x40
#define WF_PAD      0x80

typedef struct { uint8_t mode, top, accel, turn, climb, clear, shape0, nshape, boost; } wpreset;
#define WM_FREE   0
#define WM_WALK   1
#define WM_FLY    2
#define WM_STATIC 3

typedef struct { uint8_t kind, hx, hz, y0, y1; int8_t ox, oz; } wshape;   /* 1/16 cells */
typedef struct { int32_t x, z; int16_t y; uint8_t radius, level, parent, flags; } wlight;
typedef struct { uint8_t status, zone; uint16_t ground; } wresult;
#define WR_BUMPED   1
#define WR_ONGROUND 2
#define WR_CANLAND  4
#define WR_BLOCKED  8

/* the pad word as $4218/$4219 read it */
#define PAD_B     0x8000
#define PAD_Y     0x4000
#define PAD_UP    0x0800
#define PAD_DOWN  0x0400
#define PAD_LEFT  0x0200
#define PAD_RIGHT 0x0100
#define PAD_X     0x0040
#define PAD_L     0x0020
#define PAD_R     0x0010

/* ---- ground fog zones: the live table (16 B each, 8 of them) ----
 * 0-2 x, 3-5 z (Q8 cells), 6 radius (cells), 7 density (16ths), 8-9 the
 * fog's top (height units x 16), 10 flags (bit 0 on), 11-15 spare. The
 * snapshot copies them to the renderer with the rest. */
typedef struct { int32_t x, z; uint8_t radius, density; int16_t top; uint8_t flags; } wfog;
static wfog wfz[8];

static void w_fog_snapshot(void) {
    int i;
    nfsnap = 0;
    for (i = 0; i < 8; i++) {
        const wfog *F = &wfz[i];
        if (!(F->flags & 1) || !F->radius || !F->density) continue;
        fsnap[nfsnap].x = F->x; fsnap[nfsnap].z = F->z; fsnap[nfsnap].top8 = (i64)F->top * 16;
        fsnap[nfsnap].radius = F->radius; fsnap[nfsnap].density = F->density; fsnap[nfsnap].on = 1;
        nfsnap++;
    }
}

/* ---- animation: 16 animations x 16 B ($32:6400-64FF), each slot's 4 B ($32:6500-65FF) ----
 * An animation (shared, like a preset; one byte in a slot's state picks it): 0 first (added to the
 * slot's mesh: the frames are meshes mesh + first .. + frames - 1, so one walk serves every walker
 * laid out alike), 1 frames (1: no swap), 2 ticks a frame, 3 mode (0 loop, 1 ping-pong, 2 once: holds
 * the last and reports FINISHED), 4 pitch spin, 5 roll spin (signed 1024ths a TV frame: the core adds
 * them to the live pitch and roll, as vyaw to the yaw: a windmill, a tumbling rock), 6 pitch swing,
 * 7 roll swing (1024ths: pitch sin, roll cos of the swing's phase, at the snapshot only: rocking,
 * swaying), 8 bob (height units: up twice a swing, never below), 9 the swing's period (ticks), 10-15
 * spare. A slot's state: 0 animation ($FF none), 1 control (bit 0 RUN, bit 1 RESTART: from frame 0,
 * the core clears it, bit 2 BY MOTION: the clock runs by distance moved, a tick a 1/16 cell, so feet
 * keep pace with any speed and stop when it stops), 2 speed (Q4, 16 = 1x), 3 spare. The clock: a tick
 * a TV frame at 1x, or by motion (the distance max + min / 2 of |dx|, |dz|: no root). The results
 * report each slot's frame (bit 7 FINISHED). */
typedef struct { uint8_t first, frames, ticks, mode; int8_t vpitch, vroll; uint8_t pswing, rswing, bob, period; } wanim;
#define WA_LOOP     0
#define WA_PINGPONG 1
#define WA_ONCE     2
#define WAC_RUN     1
#define WAC_RESTART 2
#define WAC_MOTION  4
typedef struct { uint8_t anim, ctrl, speed, spare; } wastate;
static wanim wan[16];
static wastate wst[64];
static uint32_t wclk[64];                                 /* the core's: the clock, 1/256 ticks */
static uint16_t wsph[64];                                 /* the swing's phase, 1/65536 of a turn */
static uint8_t wfrm[64];                                  /* reported: the frame, bit 7 FINISHED */

static wsprite wlive[64];
static wpreset wpre[16];
static wshape wsh[64];
static wlight wlt[8];
static wresult wres[64];
static uint8_t wcontact[64][2];
static int nwcontact;
static struct {
    uint8_t cam_mode, follow, padslot;
    int32_t cx, cz, cy;                  /* free camera, Q8 cells */
    int16_t back, up;                    /* follow: Q8 cells */
    uint16_t yaw, pitch, pad;
} wreg;
static int opt_worldbreak = 0;

/* ---- the spec's byte layout (a sprite is 32 B) ---- */
static void put24(uint8_t *p, int32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); }
static int32_t get24(const uint8_t *p) { int32_t v = p[0] | p[1] << 8 | p[2] << 16; return v & 0x800000 ? v - 0x1000000 : v; }
static void put16w(uint8_t *p, int v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static int16_t get16w(const uint8_t *p) { return (int16_t)(p[0] | p[1] << 8); }
static void ws_pack(const wsprite *s, uint8_t *b) {
    put24(b + 0, s->x); put24(b + 3, s->z); put24(b + 6, s->y);
    put16w(b + 9, s->yaw); put16w(b + 11, s->pitch); put16w(b + 13, s->roll);
    b[15] = s->scale; b[16] = s->mesh; b[17] = s->flags; b[18] = s->preset; b[19] = s->parent;
    put16w(b + 20, s->vx); put16w(b + 22, s->vz); put16w(b + 24, s->vy); put16w(b + 26, s->fwd);
    b[28] = (uint8_t)s->vyaw; b[29] = s->layer; b[30] = s->mask; b[31] = s->spare;
}
static void ws_unpack(const uint8_t *b, wsprite *s) {
    s->x = get24(b + 0); s->z = get24(b + 3); s->y = get24(b + 6);
    s->yaw = (uint16_t)get16w(b + 9); s->pitch = (uint16_t)get16w(b + 11); s->roll = (uint16_t)get16w(b + 13);
    s->scale = b[15]; s->mesh = b[16]; s->flags = b[17]; s->preset = b[18]; s->parent = b[19];
    s->vx = get16w(b + 20); s->vz = get16w(b + 22); s->vy = get16w(b + 24); s->fwd = get16w(b + 26);
    s->vyaw = (int8_t)b[28]; s->layer = b[29]; s->mask = b[30]; s->spare = b[31];
}

/* ---- the pass map: 2 B per 2 x 2 cells of the 256-cell window ---- */
#define PN (GN / 2)                                       /* the pass map's side, 2 x 2-cell blocks (128 for the 256-cell window) */
static uint8_t pblock[PN * PN], pflag[PN * PN], pdry[PN * PN];   /* pdry: dry ground under 170 (WALK without the slope: the rule with boundaries) */
#define PIDX(x, z) (((((z) >> 1)) & (PN - 1)) * PN + ((((x) >> 1)) & (PN - 1)))   /* x, z: cells (arithmetic shift: floor) */
#define PF_WALK 0x80
#define PF_LAND 0x40
typedef struct { double x0, z0, x1, z1, w; } corridor;
static corridor wpass[4];
static int nwpass;

static double seg_dist(double px, double pz, const corridor *c) {
    double dx = c->x1 - c->x0, dz = c->z1 - c->z0, t = ((px - c->x0) * dx + (pz - c->z0) * dz) / (dx * dx + dz * dz);
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    return hypot(px - (c->x0 + t * dx), pz - (c->z0 + t * dz));
}

/* the tool's job, done here: walk where it's dry, gentle and below the
 * mountains; land where it's flat; walls on the high ground except along
 * the cut passes, where the block height is the ground's own */
static void pass_build(void) {
    int bx, bz, i, j, k;
    for (bz = 0; bz < PN; bz++)
        for (bx = 0; bx < PN; bx++) {
            int hmax = 0, hmin = 255, water = 0, idx = bz * PN + bx, wall, inpass = 0;
            for (j = 0; j <= 2; j++)
                for (i = 0; i <= 2; i++) {
                    int h = CELL(hgtg, bx * 2 + i, bz * 2 + j);
                    if (h > hmax) hmax = h;
                    if (h < hmin) hmin = h;
                    if (i < 2 && j < 2 && CELL(hraw, bx * 2 + i, bz * 2 + j) < SEA) water = 1;
                }
            for (k = 0; k < nwpass; k++) if (seg_dist(bx * 2 + 1, bz * 2 + 1, &wpass[k]) < wpass[k].w) inpass = 1;
            wall = hmax >= 185 && !inpass;
            pblock[idx] = (uint8_t)(wall ? 255 : hmax > 254 ? 254 : hmax);
            for (j = 0; j < 2; j++)                      /* lava is no footing (-volcano) */
                for (i = 0; i < 2; i++) if (vo_lava(bx * 2 + i, bz * 2 + j)) water = 1;
            pflag[idx] = (uint8_t)((!water && hmax - hmin <= 12 && hmax < 170 ? PF_WALK : 0) | (!water && hmax - hmin <= 5 ? PF_LAND : 0));
            pdry[idx] = (uint8_t)(!water && hmax < 170);
        }
}
static void w_choose_pass(void);
static void bound_index(void);
static float *bseg; static uint8_t *bseg_ow; static int nbseg, *bt_off, *bt_id, nbt_id;
/* the walking data as the image carries it (tinpack.c: after the blobs), for the core's world engine:
     0  the pass map's side, blocks (2)      2  a boundary tile's cells      3  0
     4  the boundaries' segments (4)         8  their tiles' list entries (4)     12  0 (4)
    16  the pass map, a 2 x 2-cell block 2 B, row by row: the block's height (255 a wall); its flags: $80 walk
        (gentle, dry, low), $40 land (flat), $20 dry ground under 170 (the walk's rule where boundaries are drawn)
        then, if there are boundaries: a tile's list's start, 3 B each of (the world / 8)^2 tiles and one more;
        the lists, 2 B a segment's number; the segments, 8 B: x0, z0, x1, z1 in 16ths of a cell (x0's bit 15: the
        line is one-way)
   The zones (a place's ring, written by the game) aren't the image's */
static uint8_t *w3d_pack_walk(long *n) {
    long np = (long)PN * PN, nt = (long)(GN / 8) * (GN / 8), sz, at, i;
    uint8_t *b;
    w_choose_pass(); pass_build();
    if (nbound) bound_index(); else nbseg = 0;
    if (nbseg > 65535) { fprintf(stderr, "walk: %d boundary segments: past the lists' 2 B\n", nbseg); exit(1); }
    sz = 16 + 2 * np + (nbseg ? 3 * (nt + 1) + 2L * nbt_id + 8L * nbseg : 0);
    b = calloc(1, sz);
    b[0] = (uint8_t)PN; b[1] = (uint8_t)(PN >> 8); b[2] = 8;
    b[4] = (uint8_t)nbseg; b[5] = (uint8_t)(nbseg >> 8);
    if (nbseg) { b[8] = (uint8_t)nbt_id; b[9] = (uint8_t)(nbt_id >> 8); b[10] = (uint8_t)(nbt_id >> 16); }
    for (i = 0; i < np; i++) { b[16 + 2 * i] = pblock[i]; b[17 + 2 * i] = (uint8_t)((pflag[i] & 0xC0) | (pdry[i] ? 0x20 : 0)); }
    at = 16 + 2 * np;
    if (nbseg) {
        for (i = 0; i <= nt; i++, at += 3) { b[at] = (uint8_t)bt_off[i]; b[at + 1] = (uint8_t)(bt_off[i] >> 8); b[at + 2] = (uint8_t)(bt_off[i] >> 16); }
        for (i = 0; i < nbt_id; i++, at += 2) { b[at] = (uint8_t)bt_id[i]; b[at + 1] = (uint8_t)(bt_id[i] >> 8); }
        for (i = 0; i < nbseg; i++, at += 8) {
            int k;
            for (k = 0; k < 4; k++) {
                int v = (int)lrint(bseg[4 * i + k] * 16) & 0x7FFF;
                if (k == 0 && bseg_ow[i]) v |= 0x8000;
                b[at + 2 * k] = (uint8_t)v; b[at + 2 * k + 1] = (uint8_t)(v >> 8);
            }
        }
    }
    fprintf(stderr, "walk: the pass map %ld blocks, %.2f MB; %d boundary segments in %d lists' entries, %.0f KB\n", np, 2 * np / 1e6, nbseg, nbseg ? nbt_id : 0, (sz - 16 - 2 * np) / 1024.0);
    *n = sz;
    return b;
}
/* the 2 x 2-cell blocks any part of which is within radius of (x, z) Q8. (It tested the distance from one
   cell's corner, stepping from the centre's cell, not the block: on one side of a place a block 3 cells
   off was judged 4.5 and left out; walking up to a place's walls, 21% of the touches showed no zone.) */
static void pass_zone(int32_t x, int32_t z, double radius, int zone) {
    int bx, bz, b0x = (int)floor((x / 256.0 - radius) / 2), b1x = (int)floor((x / 256.0 + radius) / 2);
    int b0z = (int)floor((z / 256.0 - radius) / 2), b1z = (int)floor((z / 256.0 + radius) / 2);
    for (bz = b0z; bz <= b1z; bz++)
        for (bx = b0x; bx <= b1x; bx++) {
            double px = x / 256.0, pz = z / 256.0;
            double nx = px < bx * 2 ? bx * 2 : px > bx * 2 + 2 ? bx * 2 + 2 : px;   /* the block's nearest point */
            double nz = pz < bz * 2 ? bz * 2 : pz > bz * 2 + 2 ? bz * 2 + 2 : pz;
            if (hypot(nx - px, nz - pz) <= radius) pflag[PIDX(bx * 2, bz * 2)] = (uint8_t)((pflag[PIDX(bx * 2, bz * 2)] & 0xC0) | (zone & 63));
        }
}

/* ---- poses: where each slot is, children resolved ---- */
typedef struct { i64 x, z, h8; int yaw, pitch, roll, ok; } wpose;   /* x, z Q8 cells; h8 the absolute height x 256 */
static wpose wp[64];

/* ---- the boundaries (bound_t, r3d_ref.c): their index and the walker's rule ----
 * The segments by BT-cell tile (each tile's list: those within a cell of it), made again when the lines change.
 * The rule, a walker as a circle of its shape's radius: a move is refused if it crosses a segment, or ends within
 * the radius of one and nearer it than it began (so standing by a line, moving along it or away is free: it
 * never sticks). Refused, the step tries the move's part along that segment first (it slides), then x alone, z
 * alone as before.
 * The core: a tile's directory word (the list's start, its count) and 8 B a segment (its ends, 12.4 each) in SRAM
 * by the pass map; a walker's move reads its tile's list (the tiles its circle touches: 4 at most): a segment 6
 * multiplies. 64 slots x ~12 segments a frame */
#define BT 8
#define BNT (GN / BT)
/* (bseg: x0, z0, x1, z1 a segment; bseg_ow: its line one-way: declared above, by the image's walking data) */
static int cbseg;
static void bound_index(void) {
    int i, k, pass, tx, tz;
    static int *cnt;
    nbseg = 0;
    for (i = 0; i < nbound; i++)
        for (k = 0; k + 1 < bounds[i].n; k++) {
            if (nbseg == cbseg) { cbseg = cbseg ? cbseg * 2 : 4096; bseg = realloc(bseg, sizeof *bseg * 4 * cbseg); bseg_ow = realloc(bseg_ow, cbseg); }
            bseg_ow[nbseg] = (uint8_t)bounds[i].oneway;
            bseg[4 * nbseg] = bounds[i].x[k]; bseg[4 * nbseg + 1] = bounds[i].z[k]; bseg[4 * nbseg + 2] = bounds[i].x[k + 1]; bseg[4 * nbseg + 3] = bounds[i].z[k + 1];
            nbseg++;
        }
    if (!bt_off) { bt_off = malloc(sizeof *bt_off * (BNT * BNT + 1)); cnt = malloc(sizeof *cnt * BNT * BNT); }
    for (pass = 0; pass < 2; pass++) {
        memset(cnt, 0, sizeof *cnt * BNT * BNT);
        for (i = 0; i < nbseg; i++) {
            const float *g = &bseg[4 * i];
            int x0 = (int)floor((fmin(g[0], g[2]) - 1) / BT), x1 = (int)floor((fmax(g[0], g[2]) + 1) / BT);
            int z0 = (int)floor((fmin(g[1], g[3]) - 1) / BT), z1 = (int)floor((fmax(g[1], g[3]) + 1) / BT);
            for (tz = z0; tz <= z1; tz++)
                for (tx = x0; tx <= x1; tx++) {
                    int t = (tz & (BNT - 1)) * BNT + (tx & (BNT - 1));
                    if (pass) bt_id[bt_off[t] + cnt[t]] = i;
                    cnt[t]++;
                }
        }
        if (!pass) {
            int at = 0;
            for (i = 0; i < BNT * BNT; i++) { bt_off[i] = at; at += cnt[i]; }
            bt_off[BNT * BNT] = at; nbt_id = at;
            bt_id = realloc(bt_id, sizeof *bt_id * (at ? at : 1));
        }
    }
    bound_stale = 0;
}
static double bseg_dist(const float *g, double x, double z, double *tx, double *tz) {   /* (x, z) to a segment (brought near it in the wrapping world); its direction */
    double ax = g[0], az = g[1], dx = g[2] - g[0], dz = g[3] - g[1], l2 = dx * dx + dz * dz, u, l = sqrt(l2);
    ax += GN * floor((x - ax) / GN + 0.5); az += GN * floor((z - az) / GN + 0.5);
    u = l2 > 1e-12 ? ((x - ax) * dx + (z - az) * dz) / l2 : 0;
    u = u < 0 ? 0 : u > 1 ? 1 : u;
    if (tx) { *tx = l > 1e-9 ? dx / l : 1; *tz = l > 1e-9 ? dz / l : 0; }
    return hypot(x - ax - u * dx, z - az - u * dz);
}
static int bseg_cross(const float *g, double ox, double oz, double x, double z) {       /* the move (o -> x) crosses it */
    double ax = g[0], az = g[1], bx, bz, d1, d2, d3, d4;
    ax += GN * floor((x - ax) / GN + 0.5); az += GN * floor((z - az) / GN + 0.5);
    bx = ax + g[2] - g[0]; bz = az + g[3] - g[1];
    d1 = (bx - ax) * (oz - az) - (bz - az) * (ox - ax); d2 = (bx - ax) * (z - az) - (bz - az) * (x - ax);
    d3 = (x - ox) * (az - oz) - (z - oz) * (ax - ox); d4 = (x - ox) * (bz - oz) - (z - oz) * (bx - ox);
    return ((d1 > 0 && d2 < 0) || (d1 < 0 && d2 > 0)) && ((d3 > 0 && d4 < 0) || (d3 < 0 && d4 > 0));
}
static double bseg_near(double x, double z) {            /* the nearest segment's distance (the tiles round it), 99 none */
    int tx, tz, k;
    double best = 99;
    if (bound_stale) bound_index();
    for (tz = (int)floor((z - 3) / BT); tz <= (int)floor((z + 3) / BT); tz++)
        for (tx = (int)floor((x - 3) / BT); tx <= (int)floor((x + 3) / BT); tx++) {
            int t = (tz & (BNT - 1)) * BNT + (tx & (BNT - 1));
            for (k = bt_off[t]; k < bt_off[t + 1]; k++) { double d = bseg_dist(&bseg[4 * bt_id[k]], x, z, NULL, NULL); if (d < best) best = d; }
        }
    return best;
}
static double w_btx, w_btz;                              /* (the segment that refused the last move: its direction) */
static int w_bhit, w_bdrop;                              /* (w_bdrop: the move goes over a one-way line its way: the step down's rule is off for it) */
/* a one-way line (John, 2026-11-11: "commit and add": a ledge you can drop off): from its left (a cliff's top side,
   walking along it) it is no boundary: come up to it, cross it. From its right it is one. Crossing it its way, the
   walker may step down any height (a cliff's top: the drop's rule would hold it) */
static int bseg_left(const float *g, double x, double z) {
    double ax = g[0], az = g[1];
    ax += GN * floor((x - ax) / GN + 0.5); az += GN * floor((z - az) / GN + 0.5);
    return (x - ax) * -(g[3] - g[1]) + (z - az) * (g[2] - g[0]) > 0;
}
static int bound_hit(double ox, double oz, double x, double z, double Rr) {
    int tx, tz, k;
    if (bound_stale) bound_index();
    if (!nbseg) return 0;
    for (tz = (int)floor((z - Rr) / BT); tz <= (int)floor((z + Rr) / BT); tz++)
        for (tx = (int)floor((x - Rr) / BT); tx <= (int)floor((x + Rr) / BT); tx++) {
            int t = (tz & (BNT - 1)) * BNT + (tx & (BNT - 1));
            for (k = bt_off[t]; k < bt_off[t + 1]; k++) {
                const float *g = &bseg[4 * bt_id[k]];
                double ux, uz, d1;
                if (bseg_ow[bt_id[k]] && bseg_left(g, ox, oz)) { if (bseg_cross(g, ox, oz, x, z)) w_bdrop = 1; continue; }
                d1 = bseg_dist(g, x, z, &ux, &uz);
                if ((d1 < Rr && d1 < bseg_dist(g, ox, oz, NULL, NULL) - 1e-7) || bseg_cross(g, ox, oz, x, z)) { w_btx = ux; w_btz = uz; w_bhit = 1; return 1; }
            }
        }
    return 0;
}

/* ---- the boundaries guessed (the editor's, and the test's): round what the slope's rule refused ----
 * In a box of cells: a cell is refused if it is dry and the ground's range over its 3 x 3 vertices is over thr
 * (12: the pass map's own) or it is 170 or higher. Cleaned: twice a 3 x 3 majority (the ragged edge), then a
 * refused patch under BG_MIN cells is dropped and a free hole under BG_MIN filled. Its outline: the edges between
 * a refused and a free cell, joined into lines corner to corner, each thinned to BG_TOL cells (Douglas-Peucker:
 * the stair of unit edges becomes straight runs at any angle). Lines wholly inside the box are replaced; a line
 * that leaves the box is left (the box's own edge isn't an outline). Returns the lines made */
#define BG_MIN 48
#define BG_TOL 0.9
static uint8_t *bg_m, *bg_e;
static int bg_w, bg_h, bg_x0, bg_z0;
#define BGM(x, z) bg_m[(z) * bg_w + (x)]
static void bg_dp(const int *px, const int *pz, int a, int b, uint8_t *keep) {   /* (iterative Douglas-Peucker a..b) */
    static int *stk; static int cstk;
    int sp = 0;
    if (cstk < 2 * (b - a + 4)) { cstk = 2 * (b - a + 4) + 1024; stk = realloc(stk, sizeof *stk * cstk); }
    stk[sp++] = a; stk[sp++] = b;
    while (sp) {
        int e = stk[--sp], s0 = stk[--sp], i, bi = -1;
        double dx = px[e] - px[s0], dz = pz[e] - pz[s0], l = hypot(dx, dz), best = BG_TOL;
        for (i = s0 + 1; i < e; i++) {
            double d = l > 1e-9 ? fabs((px[i] - px[s0]) * dz - (pz[i] - pz[s0]) * dx) / l : hypot(px[i] - px[s0], pz[i] - pz[s0]);
            if (d > best) { best = d; bi = i; }
        }
        if (bi >= 0) { keep[bi] = 1; stk[sp++] = s0; stk[sp++] = bi; stk[sp++] = bi; stk[sp++] = e; }
    }
}
static int bound_guess(int x0, int z0, int x1, int z1, int thr, unsigned mats) {   /* mats: a bit a material refused whatever its slope (12 the snow, 10 and 14 the rocks) */
    static const int DX[4] = { 1, 0, -1, 0 }, DZ[4] = { 0, 1, 0, -1 };
    int w = x1 - x0 + 1, h = z1 - z0 + 1, x, z, i, j, pass, made = 0, cw = w + 1;
    uint8_t *t2;
    int32_t *q, *lab;
    int *px, *pz;
    uint8_t *keep;
    if (w < 4 || h < 4) return 0;
    bg_w = w; bg_h = h; bg_x0 = x0; bg_z0 = z0;
    bg_m = realloc(bg_m, (size_t)w * h); t2 = malloc((size_t)w * h);
    for (z = 0; z < h; z++)
        for (x = 0; x < w; x++) {
            int hmax = 0, hmin = 255, wx = x0 + x, wz = z0 + z, water = CELL(hraw, wx, wz) < SEA || vo_lava(wx, wz);
            for (j = 0; j <= 2; j++) for (i = 0; i <= 2; i++) { int hh = CELL(hgtg, wx + i - 1, wz + j - 1 + 0); if (hh > hmax) hmax = hh; if (hh < hmin) hmin = hh; }
            BGM(x, z) = (uint8_t)(!water && (hmax - hmin > thr || hmax >= 170 || ((mats >> (CELL(mat, wx, wz) & 15)) & 1)));
        }
    for (pass = 0; pass < 2; pass++) {                    /* the majority, twice */
        for (z = 0; z < h; z++)
            for (x = 0; x < w; x++) {
                int n = 0, c = 0;
                for (j = -1; j <= 1; j++) for (i = -1; i <= 1; i++) if (x + i >= 0 && x + i < w && z + j >= 0 && z + j < h) { n += BGM(x + i, z + j); c++; }
                t2[z * w + x] = (uint8_t)(2 * n > c);
            }
        memcpy(bg_m, t2, (size_t)w * h);
    }
    q = malloc(sizeof *q * (size_t)w * h); lab = calloc((size_t)w * h, sizeof *lab);
    for (z = 0; z < h; z++)                              /* small patches, small holes: the other kind */
        for (x = 0; x < w; x++) {
            int n = 0, head, v = BGM(x, z), edge = 0;
            if (lab[z * w + x]) continue;
            q[n++] = z * w + x; lab[z * w + x] = 1;
            for (head = 0; head < n; head++) {
                int cx = q[head] % w, cz = q[head] / w, d;
                if (cx == 0 || cz == 0 || cx == w - 1 || cz == h - 1) edge = 1;
                for (d = 0; d < 4; d++) {
                    int ex = cx + DX[d], ez = cz + DZ[d];
                    if (ex < 0 || ez < 0 || ex >= w || ez >= h || lab[ez * w + ex] || BGM(ex, ez) != v) continue;
                    lab[ez * w + ex] = 1; q[n++] = ez * w + ex;
                }
            }
            if (n < BG_MIN && !edge) for (i = 0; i < n; i++) bg_m[q[i]] = (uint8_t)!v;
        }
    free(lab); free(t2);
    /* the outline's edges: a bit a corner a way (0 +x, 1 +z, 2 -x, 3 -z) */
    bg_e = realloc(bg_e, (size_t)cw * (h + 1)); memset(bg_e, 0, (size_t)cw * (h + 1));
    for (z = 0; z < h; z++)
        for (x = 0; x < w; x++) {
            if (x + 1 < w && BGM(x, z) != BGM(x + 1, z)) { bg_e[z * cw + x + 1] |= 2; bg_e[(z + 1) * cw + x + 1] |= 8; }   /* (the edge between them: corners (x+1, z) - (x+1, z+1)) */
            if (z + 1 < h && BGM(x, z) != BGM(x, z + 1)) { bg_e[(z + 1) * cw + x] |= 1; bg_e[(z + 1) * cw + x + 1] |= 4; }
        }
    {   /* the lines wholly inside the box go */
        int k, o = 0;
        for (i = 0; i < nbound; i++) {
            int in = 1;
            for (k = 0; k < bounds[i].n; k++) {
                double bx = bounds[i].x[k] - x0, bz = bounds[i].z[k] - z0;
                bx -= GN * floor(bx / GN); bz -= GN * floor(bz / GN);
                if (bx > w || bz > h) in = 0;
            }
            if (!in) bounds[o++] = bounds[i];
        }
        nbound = o;
    }
    px = malloc(sizeof *px * ((size_t)cw * (h + 1) + 2)); pz = malloc(sizeof *pz * ((size_t)cw * (h + 1) + 2)); keep = malloc((size_t)cw * (h + 1) + 2);
    for (pass = 0; pass < 2; pass++)                      /* the open lines first (from a corner with one edge), then the loops */
        for (z = 0; z <= h; z++)
            for (x = 0; x <= w; x++) {
                int e = bg_e[z * cw + x], deg = (e & 1) + ((e >> 1) & 1) + ((e >> 2) & 1) + ((e >> 3) & 1), n = 0, cx = x, cz = z, d = -1, k, first, closed;
                if (!e || (!pass && deg != 1)) continue;
                px[n] = cx; pz[n] = cz; n++;
                for (;;) {
                    int ee = bg_e[cz * cw + cx], nd = -1;
                    if (d >= 0 && (ee >> d) & 1) nd = d;                       /* straight on, else a turn */
                    else for (k = 0; k < 4; k++) if ((ee >> k) & 1) { nd = k; break; }
                    if (nd < 0) break;
                    bg_e[cz * cw + cx] &= (uint8_t)~(1 << nd);
                    cx += DX[nd]; cz += DZ[nd];
                    bg_e[cz * cw + cx] &= (uint8_t)~(1 << ((nd + 2) & 3));
                    px[n] = cx; pz[n] = cz; n++;
                    d = nd;
                }
                if (n < 6) continue;                                           /* (a speck) */
                closed = px[0] == px[n - 1] && pz[0] == pz[n - 1];
                memset(keep, 0, (size_t)n);
                keep[0] = keep[n - 1] = 1;
                if (closed) { keep[n / 2] = 1; bg_dp(px, pz, 0, n / 2, keep); bg_dp(px, pz, n / 2, n - 1, keep); }
                else bg_dp(px, pz, 0, n - 1, keep);
                first = 1;
                {
                    bound_t *B = NULL;
                    for (k = 0; k < n; k++) {
                        if (!keep[k]) continue;
                        if (!B || B->n == BOUND_MAXP) {                            /* (a long one: the next begins on this one's last point) */
                            bound_t *N = bound_new();
                            if (B) { N->x[0] = B->x[B->n - 1]; N->z[0] = B->z[B->n - 1]; N->n = 1; }
                            B = N; made++;
                        }
                        B->x[B->n] = (float)(x0 + px[k]); B->z[B->n] = (float)(z0 + pz[k]); B->n++;
                    }
                    (void)first;
                }
            }
    {   int o = 0; for (i = 0; i < nbound; i++) if (bounds[i].n >= 2) bounds[o++] = bounds[i]; nbound = o; }
    free(px); free(pz); free(keep); free(q);
    bound_stale = 1;
    return made;
}

/* ---- the ground under what sits or walks (John, 2026-11-11: "do the game side" of the roofs) ----
 * It was ground8: the height map's one surface, blended across a cliff. With the mesh (-tin):
 *   - by a cliff (CL_NEAR), its own side's height (cliff_h): a step at the line, as it is drawn;
 *   - where a roof is over the ground (a land bridge, a tunnel: roof_t), the roof's top or the ground, the one
 *     nearer the height it has (ref8; W_NOREF: the ground). No stored layer: along the top it stays on the top,
 *     along the floor it stays under.
 * A slot's reference is its last pose's height (wref_ok; dropped when it is moved 2 cells at once: the game put
 * it somewhere else). */
#define W_NOREF ((i64)1 << 40)
#define W_DROP 6                                         /* a walker doesn't step down more than this (or its clearance) at once, units: a cliff's top, a deck's side */
static uint8_t wref_ok[64];
static i64 wref_x[64], wref_z[64];
static i64 w_ground(i64 x, i64 z, i64 ref8, int *roof) {
    double xc = x / 256.0, zc = z / 256.0, d, nx, nz, top, und, len;
    int side, on;
    i64 g = ground8(x, z);
    if (roof) *roof = 0;
    if (!opt_tin) return g;
    if (ncliff && cliff_near(xc, zc, CL_NEAR, &d, &side, &nx, &nz)) g = (i64)llround(cliff_h(xc, zc, &on) * 256);
    if (nroof && ref8 != W_NOREF && roof_at(xc, zc, &top, &und, &len)) {
        i64 t8 = (i64)llround(top * 256);
        if (llabs(t8 - ref8) < llabs(g - ref8)) { g = t8; if (roof) *roof = 1; }
    }
    return g;
}
/* a point by a cliff (CL_NEAR + 1.5), on dry ground at the walker's own level (its side of the line): walkable whatever
   the pass grid says. The grid's 2-cell blocks are flat or not by the height map, which blends across a cliff:
   a block with a cliff through it was no footing either side (a 4-cell ravine's floor: 2 cells of it). The step
   rules stop the crossing */
static int w_by_cliff(double x, double z, i64 base8, int clear) {
    double d, nx, nz;
    int side, on, cx = (int)floor(x), cz = (int)floor(z);
    if (!opt_tin || !ncliff || !cliff_near(x, z, CL_NEAR + 1.5, &d, &side, &nx, &nz)) return 0;   /* (+ 1.5: a block reaches that far from a line through its corner) */
    if (CELL(hraw, cx, cz) < SEA || vo_lava(cx, cz)) return 0;
    return fabs(cliff_h(x, z, &on) * 256 - base8) <= clear * 256.0;
}
/* a point at a roof's top's level, on it or on its bank within 2 cells of its side: walkable whatever the pass
   grid says (the grid's 2-cell blocks along a ravine's edge aren't: the way onto a bridge) */
static int w_on_roof(double x, double z, i64 base8, int clear) {
    double top, und, len;
    int r;
    if (!opt_tin || !nroof) return 0;
    roof_pad = 2.0; r = roof_at(x, z, &top, &und, &len); roof_pad = 0;
    return r && fabs(top * 256 - base8) <= (clear + 2) * 256.0;
}

static void pose_one(int s, int depth) {
    const wsprite *w = &wlive[s];
    wpose *p = &wp[s];
    if (p->ok || depth > 8) return;
    if ((w->flags & WF_CHILD) && w->parent < 64 && w->parent != s) {
        const wpose *q;
        i64 cy, sy;
        pose_one(w->parent, depth + 1);
        q = &wp[w->parent];
        cy = SIN[(q->yaw + 256) & 1023]; sy = SIN[q->yaw & 1023];
        p->x = q->x + ((w->x * cy + w->z * sy) >> 14);  /* the parent's yaw, as the renderer's: x' = c x + s z, z' = -s x + c z */
        p->z = q->z + ((-w->x * sy + w->z * cy) >> 14);
        p->h8 = q->h8 + w->y;
        p->yaw = (q->yaw + w->yaw) & 1023; p->pitch = (q->pitch + w->pitch) & 1023; p->roll = (q->roll + w->roll) & 1023;
    } else {
        p->x = w->x; p->z = w->z;
        if (w->flags & WF_SITS) {
            if (wref_ok[s] && (llabs(w->x - wref_x[s]) > 512 || llabs(w->z - wref_z[s]) > 512)) wref_ok[s] = 0;
            p->h8 = w_ground(w->x, w->z, wref_ok[s] ? p->h8 - w->y : W_NOREF, NULL) + w->y;
            wref_ok[s] = 1; wref_x[s] = w->x; wref_z[s] = w->z;
        } else { p->h8 = w->y; wref_ok[s] = 0; }
        p->yaw = w->yaw & 1023; p->pitch = w->pitch & 1023; p->roll = w->roll & 1023;
    }
    p->ok = 1;
}
static void pose_all(void) {
    int s;
    for (s = 0; s < 64; s++) wp[s].ok = 0;
    for (s = 0; s < 64; s++) pose_one(s, 0);
}

/* ---- shapes in the world ---- */
typedef struct { int kind; double cx, cz, ux, uz, hx, hz, y0, y1; } wshapew;   /* cells; y in cells too */

/* a slot's shapes at (x, z Q8, yaw, base h8): the preset's, scaled */
static int shapes_at(int s, i64 x, i64 z, int yaw, i64 h8, wshapew *out) {
    const wsprite *w = &wlive[s];
    const wpreset *p = &wpre[w->preset & 15];
    double c = SIN[(yaw + 256) & 1023] / 16384.0, sn = SIN[yaw & 1023] / 16384.0, k = w->scale / 16.0, base = h8 * HS / 65536.0;
    int i, n = 0;
    for (i = 0; i < p->nshape && i < 8; i++) {
        const wshape *h = &wsh[(p->shape0 + i) & 63];
        double ox = h->ox / 16.0 * k, oz = h->oz / 16.0 * k;
        double ang = opt_worldbreak == 3 ? -1 : 1;     /* -worldbreak 3: the boxes turned the wrong way */
        out[n].kind = h->kind;
        out[n].cx = x / 256.0 + c * ox + sn * oz;       /* local +x -> (c, -s), +z -> (s, c) */
        out[n].cz = z / 256.0 - sn * ox + c * oz;
        out[n].ux = c; out[n].uz = -sn * ang;
        out[n].hx = h->hx / 16.0 * k; out[n].hz = (h->kind ? h->hx : h->hz) / 16.0 * k;
        out[n].y0 = base + h->y0 / 16.0 * k; out[n].y1 = base + h->y1 / 16.0 * k;
        n++;
    }
    return n;
}

static int box_circle(const wshapew *b, double px, double pz, double r) {
    double dx = px - b->cx, dz = pz - b->cz;
    double lx = dx * b->ux + dz * b->uz, lz = -dx * b->uz + dz * b->ux;   /* into the box's frame: +x (ux, uz), +z (-uz, ux) */
    double qx = lx < -b->hx ? -b->hx : lx > b->hx ? b->hx : lx, qz = lz < -b->hz ? -b->hz : lz > b->hz ? b->hz : lz;
    return (lx - qx) * (lx - qx) + (lz - qz) * (lz - qz) <= r * r;
}
static int box_box(const wshapew *a, const wshapew *b) {
    const wshapew *s[2] = { a, b };
    int i, k;
    for (i = 0; i < 2; i++)
        for (k = 0; k < 2; k++) {                       /* the 4 axes: each box's two */
            double ax = k ? -s[i]->uz : s[i]->ux, az = k ? s[i]->ux : s[i]->uz;
            double ca = a->cx * ax + a->cz * az, cb = b->cx * ax + b->cz * az;
            double ra = a->hx * fabs(a->ux * ax + a->uz * az) + a->hz * fabs(-a->uz * ax + a->ux * az);
            double rb = b->hx * fabs(b->ux * ax + b->uz * az) + b->hz * fabs(-b->uz * ax + b->ux * az);
            if (fabs(ca - cb) > ra + rb) return 0;
        }
    return 1;
}
static int shape_overlap(const wshapew *a, const wshapew *b) {
    if (a->y1 < b->y0 || b->y1 < a->y0) return 0;
    if (a->kind && b->kind) return hypot(a->cx - b->cx, a->cz - b->cz) <= a->hx + b->hx;
    if (a->kind) return box_circle(b, a->cx, a->cz, a->hx);
    if (b->kind) return box_circle(a, b->cx, b->cz, b->hx);
    return box_box(a, b);
}
static double shapes_radius(const wshapew *s, int n, double cx, double cz) {
    double r = 0;
    int i;
    for (i = 0; i < n; i++) {
        double d = hypot(s[i].cx - cx, s[i].cz - cz) + hypot(s[i].hx, s[i].hz);
        if (d > r) r = d;
    }
    return r;
}

/* ---- the rules for a move ---- */
static int slot_related(int a, int b) {
    return ((wlive[a].flags & WF_CHILD) && wlive[a].parent == b) || ((wlive[b].flags & WF_CHILD) && wlive[b].parent == a);
}

/* may slot s stand at (x, z Q8) with base h8, yaw, coming from (ox, oz)? */
static int move_ok(int s, i64 x, i64 z, i64 h8, int yaw, i64 ox, i64 oz) {
    const wsprite *w = &wlive[s];
    const wpreset *p = &wpre[w->preset & 15];
    wshapew me[8], them[8];
    int n = shapes_at(s, x, z, yaw, h8, me), i, j, k;
    double px[40], pz[40];
    int np = 0;
    /* the points the terrain rules look at: the centre, a box's corners (turned with
     * it), a cylinder's four extreme points along the world's axes (so turning a
     * round walker never matters) */
    px[np] = x / 256.0; pz[np] = z / 256.0; np++;
    for (i = 0; i < n; i++)
        for (k = 0; k < 4; k++) {
            if (me[i].kind) {
                px[np] = me[i].cx + (k == 0 ? me[i].hx : k == 1 ? -me[i].hx : 0);
                pz[np] = me[i].cz + (k == 2 ? me[i].hx : k == 3 ? -me[i].hx : 0);
            } else {
                double sx = (k & 1) ? 1 : -1, sz = (k & 2) ? 1 : -1;
                px[np] = me[i].cx + sx * me[i].hx * me[i].ux - sz * me[i].hz * me[i].uz;
                pz[np] = me[i].cz + sx * me[i].hx * me[i].uz + sz * me[i].hz * me[i].ux;
            }
            np++;
        }
    if (p->mode == WM_WALK) {
        for (i = 0; i < np; i++) {
            int cx = (int)floor(px[i]), cz = (int)floor(pz[i]);
            if (!(nbound ? pdry[PIDX(cx, cz)] : pflag[PIDX(cx, cz)] & PF_WALK) && opt_worldbreak != 1 && !w_on_roof(px[i], pz[i], h8 - ((w->flags & WF_SITS) ? w->y : 0), p->clear)
                && !w_by_cliff(px[i], pz[i], h8 - ((w->flags & WF_SITS) ? w->y : 0), p->clear)) return 0;
        }
        w_bdrop = 0;
        if (nbound && opt_worldbreak != 1 && (x != ox || z != oz)) {   /* the boundaries: the walker a circle of its shape's radius */
            double Rr = n ? me[0].hx : 0.3;
            if (bound_hit(ox / 256.0, oz / 256.0, x / 256.0, z / 256.0, Rr < 0.2 ? 0.2 : Rr)) return 0;
        }
        {
            i64 ref = wref_ok[s] ? wp[s].h8 - ((w->flags & WF_SITS) ? w->y : 0) : W_NOREF, gn = w_ground(x, z, ref, NULL), go = w_ground(ox, oz, ref, NULL);
            if (gn - go > (i64)p->clear * 256 && opt_worldbreak != 1) return 0;   /* the step-up */
            if (opt_tin && (ncliff || nroof) && !w_bdrop && go - gn > (i64)(p->clear > W_DROP ? p->clear : W_DROP) * 256 && opt_worldbreak != 1) return 0;   /* the step down: a cliff's top, a deck's side */
        }
    } else if (p->mode == WM_FLY) {
        for (i = 0; i < np; i++) {
            int cx = (int)floor(px[i]), cz = (int)floor(pz[i]), b = pblock[PIDX(cx, cz)];
            if (opt_worldbreak == 2) continue;
            /* a wall (255) is as high as the land goes: a flyer clears it over 255 + its clearance (it was
               endless: on the 256-cell window that was the pass's test; over a whole world every range was a
               wall the airship could never cross, John 2026-11-07) */
            if (h8 < (i64)(b + p->clear) * 256) return 0;
        }
    }
    for (j = 0; j < 64; j++) {                           /* the solid shapes */
        int m;
        if (j == s || !(wlive[j].flags & WF_SOLID) || slot_related(s, j)) continue;
        m = shapes_at(j, wp[j].x, wp[j].z, wp[j].yaw, wp[j].h8, them);
        for (i = 0; i < n; i++)
            for (k = 0; k < m; k++) if (shape_overlap(&me[i], &them[k])) return 0;
    }
    return 1;
}

static void w_anim_frame(int s) {
    const wanim *a = &wan[wst[s].anim & 15];
    uint32_t n = a->frames ? a->frames : 1, per = a->ticks ? a->ticks : 1, step = (wclk[s] >> 8) / per, cyc;
    if (opt_worldbreak == 4) step = (wclk[s] >> 8) / (per + 1);   /* (a planted fault: a frame held a tick too long) */
    if (a->mode == WA_ONCE) { wfrm[s] = (uint8_t)(step >= n ? (n - 1) | 0x80 : step); return; }
    if (a->mode == WA_PINGPONG && n > 1) { cyc = 2 * n - 2; step %= cyc; wfrm[s] = (uint8_t)(step < n ? step : cyc - step); return; }
    wfrm[s] = (uint8_t)(step % n);
}
static void w_anim_step(const i64 *px, const i64 *pz) {
    int s;
    for (s = 0; s < 64; s++) {
        wastate *t = &wst[s];
        const wanim *a;
        uint32_t inc, n, per, wrap;
        if (t->anim == 0xFF) continue;
        a = &wan[t->anim & 15];
        if (t->ctrl & WAC_RESTART) { wclk[s] = 0; wsph[s] = 0; t->ctrl &= (uint8_t)~WAC_RESTART; }
        if (t->ctrl & WAC_RUN) {
            if (t->ctrl & WAC_MOTION) {
                i64 dx = llabs(wp[s].x - px[s]), dz = llabs(wp[s].z - pz[s]);
                inc = (uint32_t)((dx > dz ? dx + dz / 2 : dz + dx / 2) * t->speed);   /* Q8 cells x Q4: 1/16 cell a tick at 1x */
            } else inc = (uint32_t)t->speed * 16;
            n = a->frames ? a->frames : 1; per = a->ticks ? a->ticks : 1;
            wrap = (a->mode == WA_PINGPONG && n > 1 ? 2 * n - 2 : n) * per * 256;
            wclk[s] += inc;
            if (a->mode == WA_ONCE) { if (wclk[s] > wrap) wclk[s] = wrap; }
            else if (wrap) wclk[s] %= wrap;
            if (a->period) wsph[s] = (uint16_t)(wsph[s] + inc * 256 / a->period);
            wlive[s].pitch = (uint16_t)((wlive[s].pitch + a->vpitch) & 1023);
            wlive[s].roll = (uint16_t)((wlive[s].roll + a->vroll) & 1023);
        }
        w_anim_frame(s);
    }
}

/* ---- the core's TV frame ---- */
static void w_step(void) {
    int s, i, j;
    i64 apx[64], apz[64];                                /* where each slot stood: the animations' distance */
    pose_all();
    for (s = 0; s < 64; s++) { apx[s] = wp[s].x; apz[s] = wp[s].z; }
    for (s = 0; s < 64; s++) {
        wsprite *w = &wlive[s];
        const wpreset *p = &wpre[w->preset & 15];
        int vyaw = w->vyaw, vx = w->vx, vz = w->vz, vy = w->vy, fwd = w->fwd, yaw;
        i64 dx, dz, nx, nz, h8, base_off;
        wres[s].status = 0;
        if (!(w->flags & WF_MOVES) || (w->flags & WF_CHILD) || p->mode == WM_STATIC) continue;
        if ((w->flags & WF_PAD) && s == wreg.padslot) {  /* the pad, through the preset */
            int pad = wreg.pad, target, strafe, lat;
            i64 cy0, sy0;
            vyaw = (pad & PAD_LEFT ? -p->turn : 0) + (pad & PAD_RIGHT ? p->turn : 0);
            target = (pad & PAD_Y) ? p->top : (pad & PAD_X) ? -p->top / 2 : 0;
            if (pad & PAD_B) target = target * p->boost / 16;
            if (fwd < target) fwd = fwd + p->accel > target ? target : fwd + p->accel;
            else if (fwd > target) fwd = fwd - p->accel < target ? target : fwd - p->accel;
            w->fwd = (int16_t)fwd;
            strafe = (pad & PAD_R ? 1 : 0) - (pad & PAD_L ? 1 : 0);
            lat = p->top / 2;
            if (pad & PAD_B) lat = lat * p->boost / 16;   /* boost the side-step too (John, 2026-11-07: the airship's strafe at boost) */
            yaw = (w->yaw + vyaw) & 1023;
            cy0 = SIN[(yaw + 256) & 1023]; sy0 = SIN[yaw & 1023];
            vx += (int)((strafe * lat * -sy0) >> 14);       /* right: (-sin, -cos) */
            vz += (int)((strafe * lat * -cy0) >> 14);
            if (p->mode == WM_FLY) vy = ((pad & PAD_UP ? 1 : 0) - (pad & PAD_DOWN ? 1 : 0)) * p->climb * 16;
        }
        if (vyaw) {                                      /* turning swings the corners: the same rules, or no turn */
            int ny = (w->yaw + vyaw) & 1023;
            if (move_ok(s, w->x, w->z, wp[s].h8, ny, w->x, w->z)) w->yaw = (uint16_t)ny;
            else wres[s].status |= WR_BUMPED;
        }
        yaw = w->yaw;
        dx = vx + ((fwd * (i64)SIN[(yaw + 256) & 1023]) >> 14);
        dz = vz - ((fwd * (i64)SIN[yaw & 1023]) >> 14);
        base_off = (w->flags & WF_SITS) ? w->y : 0;
        /* height first (a flyer climbs or sinks; never below its block height) */
        h8 = wp[s].h8;
        if (p->mode == WM_FLY && vy) {
            i64 ny = h8 + vy;
            if (move_ok(s, w->x, w->z, ny, yaw, w->x, w->z)) { w->y = (int32_t)(w->y + vy); h8 = ny; }
            else if (vy > 0) { w->y = (int32_t)(w->y + vy); h8 = ny; }   /* climbing out is always allowed */
            else wres[s].status |= WR_BUMPED;
        }
        if (dx || dz) {
            int moved = 0;
            i64 tx[4] = { w->x + dx, w->x, w->x + dx, w->x }, tz[4] = { w->z + dz, w->z, w->z, w->z + dz };   /* (1: along the boundary that refused it) */
            w_bhit = 0;
            for (i = 0; i < 4 && !moved; i++) {
                if (i == 1) {
                    double t;
                    if (!w_bhit) continue;
                    t = dx * w_btx + dz * w_btz;
                    tx[1] = w->x + (i64)llround(t * w_btx); tz[1] = w->z + (i64)llround(t * w_btz);
                    if (tx[1] == w->x && tz[1] == w->z) continue;
                }
                if (i > 1 && !(i == 2 ? dx : dz)) continue;
                nx = tx[i]; nz = tz[i];
                if (move_ok(s, nx, nz, (w->flags & WF_SITS) ? w_ground(nx, nz, wref_ok[s] ? wp[s].h8 - base_off : W_NOREF, NULL) + base_off : h8, yaw, w->x, w->z)) {
                    w->x = (int32_t)nx; w->z = (int32_t)nz; moved = 1;
                    if (i) wres[s].status |= WR_BUMPED;   /* slid */
                }
            }
            if (!moved) wres[s].status |= WR_BUMPED | WR_BLOCKED;
        }
        wp[s].ok = 0;                                    /* its pose again, for the slots after it */
        pose_one(s, 0);
    }
    pose_all();
    w_anim_step(apx, apz);
    /* the results: ground, zone, on the ground, can land */
    for (s = 0; s < 64; s++) {
        const wsprite *w = &wlive[s];
        const wpreset *p = &wpre[w->preset & 15];
        int cx = (int)(wp[s].x >> 8), cz = (int)(wp[s].z >> 8), f = pflag[PIDX(cx, cz)], b = pblock[PIDX(cx, cz)];
        i64 g = (w->flags & WF_SITS) ? wp[s].h8 - w->y : w_ground(wp[s].x, wp[s].z, wp[s].h8, NULL);   /* (what it stands on, or is over: a roof's top if nearer) */
        wres[s].ground = (uint16_t)(g >> 8);
        wres[s].zone = (uint8_t)(f & 63);
        if ((w->flags & WF_SITS) || (p->mode == WM_FLY && b != 255 && wp[s].h8 <= (i64)(b + p->clear) * 256 + 256)) wres[s].status |= WR_ONGROUND;
        if ((f & PF_LAND) && (wres[s].status & WR_ONGROUND) && abs(w->fwd) <= p->top / 4) wres[s].status |= WR_CANLAND;
    }
    /* the contacts: bounding circles, then shape against shape */
    nwcontact = 0;
    for (i = 0; i < 64; i++)
        for (j = i + 1; j < 64; j++) {
            wshapew a[8], b2[8];
            int na, nb, x, y, hit = 0;
            const wsprite *A = &wlive[i], *B = &wlive[j];
            if (!(A->flags & WF_COLLIDES) || !(B->flags & WF_COLLIDES)) continue;
            if (!((A->mask >> (B->layer & 7)) & 1) && !((B->mask >> (A->layer & 7)) & 1)) continue;
            na = shapes_at(i, wp[i].x, wp[i].z, wp[i].yaw, wp[i].h8, a);
            nb = shapes_at(j, wp[j].x, wp[j].z, wp[j].yaw, wp[j].h8, b2);
            if (!na || !nb) continue;
            if (hypot((wp[i].x - wp[j].x) / 256.0, (wp[i].z - wp[j].z) / 256.0) >
                shapes_radius(a, na, wp[i].x / 256.0, wp[i].z / 256.0) + shapes_radius(b2, nb, wp[j].x / 256.0, wp[j].z / 256.0)) continue;
            for (x = 0; x < na && !hit; x++) for (y = 0; y < nb && !hit; y++) hit = shape_overlap(&a[x], &b2[y]);
            if (hit && nwcontact < 64) { wcontact[nwcontact][0] = (uint8_t)i; wcontact[nwcontact][1] = (uint8_t)j; nwcontact++; }
        }
}

/* ---- the snapshot: what the renderer draws ---- */
static void w_snapshot(camera *cam) {
    int s, i;
    pose_all();
    nmoam = 0;
    for (s = 0; s < 64; s++) {
        const wsprite *w = &wlive[s];
        msprite *m;
        if (!(w->flags & WF_SHOWN) || nmoam >= 64) continue;
        m = &moam[nmoam++];
        memset(m, 0, sizeof *m);
        m->mesh = w->mesh; m->flags = (uint8_t)(MS_SHOW | (w->flags & WF_SHADOW ? MS_SHADOW : 0));
        m->x = (int32_t)wp[s].x; m->z = (int32_t)wp[s].z; m->y = (int32_t)wp[s].h8;
        m->yaw = (uint16_t)wp[s].yaw; m->pitch = (uint16_t)wp[s].pitch; m->roll = (uint16_t)wp[s].roll; m->scale = w->scale;
        m->opal = wst[s].spare;                          /* -objmock: the animation state's byte 3, the sprite palette (4-7; 0 BG1) */
        if (wst[s].anim != 0xFF) {                       /* the animation: the frame's mesh, the swings, the bob */
            const wanim *a = &wan[wst[s].anim & 15];
            int ph = wsph[s] >> 6;                       /* 1024ths */
            m->mesh = (uint8_t)(w->mesh + a->first + (wfrm[s] & 0x7F));
            m->pitch = (uint16_t)((m->pitch + ((a->pswing * SIN[ph & 1023]) >> 14)) & 1023);
            m->roll = (uint16_t)((m->roll + ((a->rswing * SIN[(ph + 256) & 1023]) >> 14)) & 1023);
            m->y += (int32_t)(((i64)a->bob * 256 * (16384 - SIN[(2 * ph + 256) & 1023])) >> 15);   /* (1 - cos 2 phase) / 2 */
        }
    }
    nlsnap = 0;
    for (i = 0; i < 8; i++) {
        const wlight *L = &wlt[i];
        plight_t *P = &lsnap[nlsnap];
        if (!(L->flags & 1)) continue;
        if (L->parent < 64) {
            const wpose *q = &wp[L->parent];
            i64 cy = SIN[(q->yaw + 256) & 1023], sy = SIN[q->yaw & 1023];
            P->x = q->x + (((i64)L->x * cy + (i64)L->z * sy) >> 14);
            P->z = q->z + ((-(i64)L->x * sy + (i64)L->z * cy) >> 14);
            P->h8 = q->h8 + (i64)L->y * 16;
        } else { P->x = L->x; P->z = L->z; P->h8 = (i64)L->y * 16; }
        P->radius = L->radius; P->level = L->level; P->on = 1;
        nlsnap++;
    }
    w_fog_snapshot();
    if (wreg.cam_mode == 1) {                            /* follow: behind and above the sprite, along its heading */
        const wpose *q = &wp[wreg.follow & 63];
        i64 cy = SIN[(q->yaw + 256) & 1023], sy = SIN[q->yaw & 1023];
        cam->x = q->x - ((wreg.back * cy) >> 14);
        cam->z = q->z + ((wreg.back * sy) >> 14);
        cam->y = q->h8 * HS / 256 + wreg.up;
        cam->yaw = (q->yaw + 256 + wreg.yaw) & 1023;      /* the camera looks along the sprite's +x */
        cam->pitch = wreg.pitch & 1023;
    } else if (wreg.cam_mode == 2) {                     /* orbit (John, 2026-11-09: the pad's directions the camera's, L/R turn it): */
        const wpose *q = &wp[wreg.follow & 63];          /*   behind the sprite along the yaw register's heading, not the sprite's */
        int hd = (wreg.yaw - 256) & 1023;
        i64 cy = SIN[(hd + 256) & 1023], sy = SIN[hd];
        cam->x = q->x - ((wreg.back * cy) >> 14);
        cam->z = q->z + ((wreg.back * sy) >> 14);
        cam->y = q->h8 * HS / 256 + wreg.up;
        cam->yaw = wreg.yaw & 1023;
        cam->pitch = wreg.pitch & 1023;
    } else {
        cam->x = wreg.cx; cam->z = wreg.cz; cam->y = wreg.cy; cam->yaw = wreg.yaw & 1023; cam->pitch = wreg.pitch & 1023;
    }
}

/* ---- the follow camera and a tunnel (after w_snapshot and the core's own floor rule; modes 1 and 2) ----
 * A roof ROOF_CAMLEN long or more is a tunnel to the camera; a shorter one (a bridge) it goes by.
 * The game's pose stands when the line from the followed sprite (W_CAMLOOK cells over its feet) to the camera is
 * clear of tunnel rock, the sprite isn't under a tunnel's roof, and no tunnel's mouth is W_CAMAHEAD cells ahead
 * of it (along its heading). Else the tunnel's pose: W_CAMD cells behind it (the same bearing), W_CAME degrees up,
 * looking at it. wcam_t eases between them (ROOF_CAMEASE a snapshot); the line is never longer than is clear at
 * the pose it has (wcam_k, eased out, cut at once). wcam_low: the camera was moved (the core's floor rule is off) */
#define W_CAMLOOK 1.5
#define W_CAMD 7.0
#define W_CAME 12.0
#define W_CAMAHEAD 6.0
static double wcam_t, wcam_k = 1;
static int wcam_low;
static int w_rock(double px, double pz, double py) {     /* (cells) in a tunnel's rock */
    double top, und, len;
    return roof_at(px, pz, &top, &und, &len) && len >= ROOF_CAMLEN && py >= und * HS / 256.0 - 0.4 && py <= top * HS / 256.0 + 0.3;
}
static double w_boom(double lx, double lz, double ly, double cx, double cz, double cy) {   /* the part of the line l -> c that is clear, 0..1 */
    double L = sqrt((cx - lx) * (cx - lx) + (cz - lz) * (cz - lz) + (cy - ly) * (cy - ly)), ok = 0;
    int n = (int)ceil(L / 0.25), i;
    if (n < 1) return 1;
    for (i = 1; i <= n; i++) {
        double k = (double)i / n;
        if (w_rock(lx + (cx - lx) * k, lz + (cz - lz) * k, ly + (cy - ly) * k)) break;
        ok = k;
    }
    return ok;
}
static void w_cam_roof(camera *cam) {
    const wpose *q = &wp[wreg.follow & 63];
    double hx = q->x / 256.0, hz = q->z / 256.0, hy = q->h8 / 256.0, ly = hy * HS / 256.0 + W_CAMLOOK;
    double gx = cam->x / 256.0, gz = cam->z / 256.0, gy = cam->y / 256.0, bx = gx - hx, bz = gz - hz, bl = hypot(bx, bz);
    double fx = SIN[(q->yaw + 256) & 1023] / 16384.0, fz = -SIN[q->yaw & 1023] / 16384.0, er = W_CAME * M_PI / 180;
    double top, und, len, t, px, pz, py, kmax, dist;
    int tunnel, gp;
    wcam_low = 0;
    if (!(wreg.cam_mode == 1 || wreg.cam_mode == 2) || !opt_tin || !nroof) { wcam_t = 0; wcam_k = 1; return; }
    if (bl < 1e-6) { bx = -fx; bz = -fz; bl = 1; }
    bx /= bl; bz /= bl;
    tunnel = roof_at(hx, hz, &top, &und, &len) && len >= ROOF_CAMLEN && hy < und;
    if (!tunnel) tunnel = w_boom(hx, hz, ly, gx, gz, gy) < 0.999;
    if (!tunnel) {
        double ax = hx + fx * W_CAMAHEAD, az = hz + fz * W_CAMAHEAD;
        tunnel = roof_at(ax, az, &top, &und, &len) && len >= ROOF_CAMLEN && fabs(top - hy) > fabs(w_ground((i64)(ax * 256), (i64)(az * 256), W_NOREF, NULL) / 256.0 - hy);
    }
    wcam_t += ((tunnel ? 1 : 0) - wcam_t) * ROOF_CAMEASE;
    if (!tunnel && wcam_t < 0.003) wcam_t = 0;
    t = wcam_t;
    px = gx + (hx + bx * W_CAMD * cos(er) - gx) * t; pz = gz + (hz + bz * W_CAMD * cos(er) - gz) * t; py = gy + (ly + W_CAMD * sin(er) - gy) * t;
    kmax = w_boom(hx, hz, ly, px, pz, py);
    dist = sqrt((px - hx) * (px - hx) + (pz - hz) * (pz - hz) + (py - ly) * (py - ly));
    if (kmax * dist < ROOF_CAMMIN) kmax = dist > ROOF_CAMMIN ? ROOF_CAMMIN / dist : 1;
    wcam_k += (kmax - wcam_k) * ROOF_CAMEASE;
    if (wcam_k > kmax) wcam_k = kmax;
    if (t == 0 && wcam_k > 0.997) { wcam_k = 1; return; }
    gp = cam->pitch > 512 ? cam->pitch - 1024 : cam->pitch;
    cam->x = (i64)llround((hx + (px - hx) * wcam_k) * 256); cam->z = (i64)llround((hz + (pz - hz) * wcam_k) * 256); cam->y = (i64)llround((ly + (py - ly) * wcam_k) * 256);
    cam->pitch = (int)lrint(gp + (W_CAME * 1024 / 360 - gp) * t) & 1023;
    wcam_low = 1;
}

/* the cut pass (the tool's job, done here): a line through the highest
 * peak, low at both ends (40 cells out), with high ground 10 cells to
 * each side; the first heading that has all that */
static void w_choose_pass(void) {
    int px = 0, pz = 0, top = -1, x, z, a;
    nwpass = 0;
    for (z = 0; z < GN; z++) for (x = 0; x < GN; x++) if (CELL(hgtg, x, z) > top) { top = CELL(hgtg, x, z); px = x; pz = z; }
    for (a = 0; a < 360; a += 5) {
        double c = cos(a * M_PI / 180), sn = sin(a * M_PI / 180);
        double L = 40 + (a % 3) * 10;                    /* 40, 50 or 60 cells out each way */
        double x0 = px - L * c, z0 = pz - L * sn, x1 = px + L * c, z1 = pz + L * sn;
        int side, k, highs = 0, low = 1, u, v;
        for (v = -6; v <= 6; v++)                        /* both ends on low ground, 6 cells round */
            for (u = -6; u <= 6; u++)
                if (CELL(hgtg, (int)x0 + u, (int)z0 + v) >= 170 || CELL(hgtg, (int)x1 + u, (int)z1 + v) >= 170) low = 0;
        if (!low) continue;
        for (side = -1; side <= 1; side += 2) {
            int high = 0;
            for (k = 0; k <= (int)(2 * L); k++) if (CELL(hgtg, (int)(x0 + c * k - sn * 10 * side), (int)(z0 + sn * k + c * 10 * side)) >= 185) high = 1;
            highs += high;
        }
        if (highs < 2) continue;
        wpass[0] = (corridor){ x0, z0, x1, z1, 3.0 };
        nwpass = 1;
        return;
    }
}

/* ---- the presets, shapes and lights the demo and the checks use ---- */
static void w_reset(void) {
    memset(wref_ok, 0, sizeof wref_ok); wcam_t = 0; wcam_k = 1; wcam_low = 0;
    memset(wlive, 0, sizeof wlive); memset(wpre, 0, sizeof wpre); memset(wsh, 0, sizeof wsh);
    memset(wlt, 0, sizeof wlt); memset(wres, 0, sizeof wres); memset(&wreg, 0, sizeof wreg);
    memset(wfz, 0, sizeof wfz);
    memset(wan, 0, sizeof wan); memset(wst, 0xFF, sizeof wst); memset(wclk, 0, sizeof wclk); memset(wsph, 0, sizeof wsph); memset(wfrm, 0, sizeof wfrm);
    {   int s; for (s = 0; s < 64; s++) { wst[s].ctrl = 0; wst[s].speed = 16; wst[s].spare = 0; } }
    /* animations: 0 a walk (the walker's meshes + 2: four stride frames, by motion; a sway and a bob
       twice a stride), 1 the airship's rock (no swap; pitch and roll swings, a slow bob),
       2 a spin (a windmill: roll 4 a frame) */
    wan[0] = (wanim){ 2, 4, 4, WA_LOOP, 0, 0, 0, 6, 1, 16 };
    wan[1] = (wanim){ 0, 1, 1, WA_LOOP, 0, 0, 5, 8, 4, 240 };
    wan[2] = (wanim){ 0, 1, 1, WA_LOOP, 0, 4, 0, 0, 0, 0 };
    nwcontact = 0;
    /* shapes, 1/16 cells: 0 a walker (cylinder r 0.3, 1.4 high); 1 the airship's hull and
       2 its envelope (boxes); 3 a town's footprint (a box 4.6 x 4.6, 3 high) */
    wsh[0] = (wshape){ 1, 5, 5, 0, 22, 0, 0 };
    wsh[1] = (wshape){ 0, 26, 10, 0, 10, 0, 0 };
    wsh[2] = (wshape){ 0, 45, 16, 21, 43, 0, 0 };
    wsh[3] = (wshape){ 0, 37, 37, 0, 52, 0, 0 };
    /* presets: 0 a walker, 1 the airship, 2 a town (static), 3 a free mover */
    wpre[0] = (wpreset){ WM_WALK, 20, 4, 6, 0, 6, 0, 1, 16 };
    wpre[1] = (wpreset){ WM_FLY, 64, 2, 4, 6, 20, 1, 2, 32 };
    wpre[2] = (wpreset){ WM_STATIC, 0, 0, 0, 0, 0, 3, 1, 16 };
    wpre[3] = (wpreset){ WM_FREE, 64, 8, 8, 8, 0, 0, 1, 16 };
}

static uint32_t wrs = 99;
static int wrand(int n) { wrs = wrs * 1103515245u + 12345u; return (int)((wrs >> 8) % (uint32_t)n); }
/* boundtest dir: the boundaries guessed for the whole world; their count; then 60 walkers put on free ground walk
   for 3,000 frames, turning now and then: none may end on ground the guess refused (its cleaned map), nor cross a
   line (each step's move against every segment near). A map of 512 x 512 cells round the volcano: dir/bounds.ppm
   (free green, refused gray, water blue, the lines red) */
static int bound_test(const char *dir) {
    int made, i, s, f, fails = 0, maxt = 0, onref = 0, crossed = 0, stuck = 0;
    uint8_t *mask;
    long moved = 0;
    w_reset(); w_choose_pass(); pass_build();
    nbound = 0;
    made = bound_guess(0, 0, GN - 1, GN - 1, 12, getenv("BOUNDMATS") ? (unsigned)strtoul(getenv("BOUNDMATS"), NULL, 0) : 0);
    bound_index();
    mask = malloc((size_t)GN * GN); memcpy(mask, bg_m, (size_t)GN * GN);
    for (i = 0; i < BNT * BNT; i++) if (bt_off[i + 1] - bt_off[i] > maxt) maxt = bt_off[i + 1] - bt_off[i];
    printf("boundtest: %d lines, %d segments (%d B at 8 B each); a tile's list %d at most, %.1f mean of the %d tiles with any\n", made, nbseg, nbseg * 8, maxt,
           (double)nbt_id / (double)({ int c2 = 0; for (i = 0; i < BNT * BNT; i++) c2 += bt_off[i + 1] > bt_off[i]; c2 ? c2 : 1; }), ({ int c2 = 0; for (i = 0; i < BNT * BNT; i++) c2 += bt_off[i + 1] > bt_off[i]; c2; }));
    wrs = 12345;
    for (s = 0; s < 60; s++) {
        int x, z, tries = 0;
        do { x = wrand(GN); z = wrand(GN); } while (++tries < 100000 && (mask[z * GN + x] || !(pdry[PIDX(x, z)]) || !(pflag[PIDX(x, z)] & PF_WALK) || bseg_near(x + 0.5, z + 0.5) < 2));
        wlive[s] = (wsprite){ (int32_t)((x + 0.5) * 256), (int32_t)((z + 0.5) * 256), 0, (uint16_t)wrand(1024), 0, 0, 16, 1, WF_SHOWN | WF_SITS | WF_MOVES, 0, 0, 0, 0, 0, 20, 0, 1, 0, 0 };
    }
    for (f = 0; f < 3000; f++) {
        i64 ox[60], oz[60];
        for (s = 0; s < 60; s++) { ox[s] = wlive[s].x; oz[s] = wlive[s].z; if (wrand(90) == 0) wlive[s].vyaw = (int8_t)(wrand(9) - 4); }
        w_step();
        for (s = 0; s < 60; s++) {
            if (wlive[s].x == ox[s] && wlive[s].z == oz[s]) { stuck++; if (wrand(8) == 0) wlive[s].yaw = (uint16_t)wrand(1024); continue; }
            moved++;
            {   /* (the tiles round it: a step is a fraction of a cell) */
                int tx, tz, k;
                double qx = wlive[s].x / 256.0, qz = wlive[s].z / 256.0;
                for (tz = (int)floor((qz - 1) / BT); tz <= (int)floor((qz + 1) / BT); tz++)
                    for (tx = (int)floor((qx - 1) / BT); tx <= (int)floor((qx + 1) / BT); tx++) {
                        int t = (tz & (BNT - 1)) * BNT + (tx & (BNT - 1));
                        for (k = bt_off[t]; k < bt_off[t + 1]; k++) if (bseg_cross(&bseg[4 * bt_id[k]], ox[s] / 256.0, oz[s] / 256.0, qx, qz)) { crossed++; k = bt_off[t + 1]; tx = 1 << 28; tz = 1 << 28; }
                    }
            }
        }
    }
    for (s = 0; s < 60; s++) onref += mask[(((wlive[s].z >> 8) & (GN - 1)) * GN) + ((wlive[s].x >> 8) & (GN - 1))];
    fails = crossed + onref;
    printf("boundtest: 60 walkers, 3,000 frames: %ld moves, %d steps refused; crossed a line %d, ended on refused ground %d: %s\n", moved, stuck, crossed, onref, fails ? "FAIL" : "PASS");
    {
        char p[600];
        FILE *o;
        int x, z, X0 = vo_x - 256, Z0 = vo_z - 256;
        static uint8_t img[512 * 512 * 3];
        for (z = 0; z < 512; z++)
            for (x = 0; x < 512; x++) {
                int wx = (X0 + x) & (GN - 1), wz = (Z0 + z) & (GN - 1), wat = CELL(hraw, wx, wz) < SEA, lv = vo_lava(wx, wz), m = mask[wz * GN + wx];
                uint8_t *q = &img[((511 - z) * 512 + x) * 3];
                q[0] = wat ? 30 : lv ? 230 : m ? 120 : 60; q[1] = wat ? 80 : lv ? 120 : m ? 120 : 150; q[2] = wat ? 190 : lv ? 30 : m ? 120 : 50;
            }
        for (i = 0; i < nbseg; i++) {
            const float *g = &bseg[4 * i];
            int k, n = (int)ceil(hypot(g[2] - g[0], g[3] - g[1]) * 2) + 1;
            for (k = 0; k <= n; k++) {
                double bx = g[0] + (g[2] - g[0]) * k / n - X0, bz = g[1] + (g[3] - g[1]) * k / n - Z0;
                bx -= GN * floor(bx / GN); bz -= GN * floor(bz / GN);
                if (bx >= 0 && bx < 512 && bz >= 0 && bz < 512) { uint8_t *q = &img[((511 - (int)bz) * 512 + (int)bx) * 3]; q[0] = 255; q[1] = 30; q[2] = 30; }
            }
        }
        snprintf(p, sizeof p, "%s/bounds.ppm", dir);
        if ((o = fopen(p, "wb"))) { fprintf(o, "P6 512 512 255%c", 10); fwrite(img, 1, sizeof img, o); fclose(o); }
    }
    {   /* a one-way line across flat ground: a walker goes over it from its left, and is stopped coming back */
        int x, z, ok1 = 0, ok2 = 0, tries = 0;
        bound_t *B;
        wrs = 777;
        do {                                               /* (20 cells of free ground along +x, clear of every line) */
            int k;
            x = wrand(GN); z = wrand(GN);
            for (k = 0; k <= 20 && !mask[z * GN + ((x + k) & (GN - 1))] && (pflag[PIDX(x + k, z)] & PF_WALK) && bseg_near(x + k + 0.5, z + 0.5) > 4; k++) ;
            if (k > 20) break;
        } while (++tries < 200000);
        B = bound_new(); B->n = 2; B->oneway = 1;
        B->x[0] = (float)(x + 10); B->z[0] = (float)(z - 6); B->x[1] = (float)(x + 10); B->z[1] = (float)(z + 6);   /* (heading +z: its left is -x) */
        bound_index();
        memset(wlive, 0, sizeof wlive);
        wlive[0] = (wsprite){ (int32_t)((x + 2.5) * 256), (int32_t)((z + 0.5) * 256), 0, 0, 0, 0, 16, 1, WF_SHOWN | WF_SITS | WF_MOVES, 0, 0, 0, 0, 0, 20, 0, 1, 0, 0 };
        for (f = 0; f < 200; f++) w_step();
        ok1 = wlive[0].x > (x + 12) * 256;
        wlive[0].yaw = 512;                                /* back the way it came */
        for (f = 0; f < 400; f++) w_step();
        ok2 = wlive[0].x > (x + 10) * 256;
        printf("boundtest: a one-way line: over it from its left %s, back over it %s: %s\n", ok1 ? "yes" : "NO", ok2 ? "stopped" : "NOT STOPPED", ok1 && ok2 ? "PASS" : "FAIL");
        if (!(ok1 && ok2)) fails++;
    }
    free(mask);
    return fails ? 1 : 0;
}

/* ---- the checks ---- */

/* is (x, z) inside a shape, by the definition (an independent test for the narrow phase) */
/* the reference, from the definition alone: a sprite (centre, yaw) and its one shape's sizes,
 * grown by m cells (shrunk if m < 0); not the engine's turned shapes */
static int in_shape_ref(int s, double x, double z, double m) {
    const wshape *h = &wsh[wpre[wlive[s].preset & 15].shape0 & 63];
    double k = wlive[s].scale / 16.0, hx = h->hx / 16.0 * k, hz = (h->kind ? h->hx : h->hz) / 16.0 * k;
    double dx = x - wlive[s].x / 256.0, dz = z - wlive[s].z / 256.0, a = (wlive[s].yaw & 1023) * 2 * M_PI / 1024;
    double c = cos(a), sn = sin(a), lx = dx * c - dz * sn, lz = dx * sn + dz * c;   /* local +x is (cos, -sin) in the world */
    if (h->kind) return dx * dx + dz * dz <= (hx + m) * (hx + m);
    return fabs(lx) <= hx + m && fabs(lz) <= hz + m;
}

/* the animations against a reference built tick by tick: each mode's frame sequence written out
   whole (loop: 0..n-1 each held `ticks`; ping-pong: up and back; once: up, then the last held,
   FINISHED), indexed by the ticks run; random lengths, holds and speeds; then the clock by motion
   (a free mover at a known speed: a tick a 1/16 cell x speed; standing still: no change), RESTART,
   the spins against frames x rate, the swings and bob only in the snapshot (the live table's pitch
   and roll only the spin's), the bob in 0..bob. -worldbreak 4 (a frame held a tick too long) fails. */
static int anim_ref(const wanim *a, long tick) {
    static int seq[1024];
    int n = a->frames ? a->frames : 1, per = a->ticks ? a->ticks : 1, len = 0, k, j;
    for (k = 0; k < n; k++) for (j = 0; j < per; j++) seq[len++] = k;
    if (a->mode == WA_PINGPONG) for (k = n - 2; k >= 1; k--) for (j = 0; j < per; j++) seq[len++] = k;
    if (a->mode == WA_ONCE) return tick >= len ? (n - 1) | 0x80 : seq[tick];
    return seq[tick % len];
}
static int anim_test(void) {
    int fails = 0, trial, bad = 0, runs = 0, mbad = 0, mruns = 0, spinbad = 0, swingbad = 0, restartbad = 0, f;
    uint32_t r = 777;
#define ARND(n) ((int)(((r = r * 1103515245u + 12345u) >> 8) % (uint32_t)(n)))
    for (trial = 0; trial < 300; trial++) {
        int frames = 1 + ARND(8), ticks = 1 + ARND(6), mode = ARND(3), speed = 4 + ARND(40), T = 1 + ARND(200);
        camera cam;
        w_reset();
        wan[5] = (wanim){ (uint8_t)ARND(3), (uint8_t)frames, (uint8_t)ticks, (uint8_t)mode, (int8_t)(ARND(21) - 10), (int8_t)(ARND(21) - 10),
                          (uint8_t)ARND(30), (uint8_t)ARND(30), (uint8_t)ARND(8), (uint8_t)(1 + ARND(200)) };
        wlive[9] = (wsprite){ 100 * 256, 100 * 256, 60 * 256, 0, 10, 20, 16, 1, WF_SHOWN, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
        wst[9] = (wastate){ 5, WAC_RUN, (uint8_t)speed, 0 };
        for (f = 0; f < T; f++) w_step();
        {   /* the ticks run: speed/16 a frame, whole ticks only */
            long tick = (long)T * speed * 16 / 256;
            int want = anim_ref(&wan[5], tick), m = -1, i;
            runs++;
            if (wfrm[9] != want) { bad++; if (getenv("ADBG") && bad < 5) fprintf(stderr, "  mode %d n %d per %d speed %d T %d: frame %02X, want %02X\n", mode, frames, ticks, speed, T, wfrm[9], want); }
            if (wlive[9].pitch != ((10 + T * wan[5].vpitch) & 1023) || wlive[9].roll != ((20 + T * wan[5].vroll) & 1023)) spinbad++;
            w_snapshot(&cam);
            for (i = 0; i < nmoam; i++) if (moam[i].x == 100 * 256 && moam[i].z == 100 * 256) m = i;
            if (m < 0 || moam[m].mesh != 1 + wan[5].first + (want & 0x7F)) bad++;
            else {
                int dp = ((moam[m].pitch - wlive[9].pitch + 512) & 1023) - 512, dr = ((moam[m].roll - wlive[9].roll + 512) & 1023) - 512;
                i64 dy = moam[m].y - wlive[9].y;
                if (abs(dp) > wan[5].pswing || abs(dr) > wan[5].rswing || dy < 0 || dy > (i64)wan[5].bob * 256) swingbad++;
            }
        }
        /* RESTART: back to the first frame, the bit cleared */
        wst[9].ctrl |= WAC_RESTART;
        w_step();
        if ((wst[9].ctrl & WAC_RESTART) || wfrm[9] != anim_ref(&wan[5], (long)speed * 16 / 256)) restartbad++;
    }
    /* by motion: a free mover going straight at fwd Q8 a frame; ticks = distance x speed / 16 / 16 */
    for (trial = 0; trial < 100; trial++) {
        int fwd = 4 + ARND(40), speed = 8 + ARND(32), T = 1 + ARND(120), yaw = ARND(4) * 256, want;
        long dist = 0;
        w_reset();
        wan[6] = (wanim){ 0, 4, 4, WA_LOOP, 0, 0, 0, 0, 0, 16 };
        wlive[9] = (wsprite){ 128 * 256, 128 * 256, 200 * 256, (uint16_t)yaw, 0, 0, 16, 1, WF_SHOWN | WF_MOVES, 3, 0, 0, 0, 0, (int16_t)fwd, 0, 0, 0, 0 };
        wst[9] = (wastate){ 6, WAC_RUN | WAC_MOTION, (uint8_t)speed, 0 };
        for (f = 0; f < T; f++) { i64 x0 = wlive[9].x, z0 = wlive[9].z; w_step(); dist += (long)(llabs(wlive[9].x - x0) + llabs(wlive[9].z - z0)); }
        want = anim_ref(&wan[6], dist * speed / 256);    /* (straight along an axis: the distance is |dx| + |dz|) */
        mruns++;
        if (wfrm[9] != want) mbad++;
        wlive[9].fwd = 0;                                /* standing: the frame holds */
        for (f = 0; f < 30; f++) w_step();
        if (wfrm[9] != want) mbad++;
    }
#undef ARND
    printf("anim: %d timed runs (loop, ping-pong, once; random lengths, holds, speeds): %d frames or meshes wrong; spins wrong %d; swings or bob outside their range %d; restart wrong %d\n",
           runs, bad, spinbad, swingbad, restartbad);
    printf("anim: %d runs by motion (a tick a 1/16 cell x speed): %d wrong, standing still included\n", mruns, mbad);
    if (bad || spinbad || swingbad || restartbad || mbad) fails++;
    printf("%s anim\n", fails ? "FAIL" : "PASS");
    w_reset();
    return fails ? 1 : 0;
}

static int world_test(void) {
    int fails = 0, s, t, i;
    long walk_stuck = 0, walk_steps = 0, walk_bumps = 0, walk_bad = 0, fly_steps = 0, fly_bumps = 0, fly_bad = 0, solid_bad = 0;
    long cont_pairs = 0, cont_agree = 0, cont_hits = 0, cont_edge = 0;
    w_choose_pass();
    pass_build();
    {
        int nw = 0, nl = 0, nwall = 0;
        for (i = 0; i < PN * PN; i++) { nw += (pflag[i] & PF_WALK) != 0; nl += (pflag[i] & PF_LAND) != 0; nwall += pblock[i] == 255; }
        printf("pass map: %.0f%% walkable, %.0f%% landing, %.0f%% wall", 100.0 * nw / 16384, 100.0 * nl / 16384, 100.0 * nwall / 16384);
        if (nwpass) printf("; a cut pass from (%.0f, %.0f) to (%.0f, %.0f)\n", wpass[0].x0, wpass[0].z0, wpass[0].x1, wpass[0].z1);
        else printf("; no cut pass found on this terrain\n");
    }
    if (!nwpass) { printf("FAIL the pass: none to test\n"); fails++; }

    /* the layout: every field to its offset and back */
    {
        wsprite a, b;
        uint8_t raw[32];
        a = (wsprite){ -123456, 654321, -4242, 1000, 515, 7, 17, 2, 0xA5, 3, 9, -300, 301, -302, 303, -5, 6, 0x81, 0x7E };
        ws_pack(&a, raw); ws_unpack(raw, &b);
#define SAME(f) (a.f == b.f)
        if (!(SAME(x) && SAME(z) && SAME(y) && SAME(yaw) && SAME(pitch) && SAME(roll) && SAME(scale) && SAME(mesh) && SAME(flags)
              && SAME(preset) && SAME(parent) && SAME(vx) && SAME(vz) && SAME(vy) && SAME(fwd) && SAME(vyaw) && SAME(layer) && SAME(mask) && SAME(spare))
            || raw[17] != 0xA5 || raw[18] != 3 || raw[28] != 0xFB || get24(raw + 3) != 654321) {
#undef SAME
            printf("FAIL layout: a sprite doesn't survive its 32 bytes\n"); fails++;
        } else printf("layout: a sprite's 32 bytes round trip, fields at the spec's offsets\n");
    }

    /* walkers: 40 of them wander for 3,000 frames; none may ever stand where WALK is clear */
    w_reset();
    for (s = 0; s < 40; s++) {
        int x, z, tries = 0;
        do { x = wrand(256); z = wrand(256); tries++; } while (!(pflag[PIDX(x, z)] & PF_WALK) && tries < 10000);
        wlive[s] = (wsprite){ x * 256 + 128, z * 256 + 128, 0, (uint16_t)wrand(1024), 0, 0, 16, 1, WF_MOVES | WF_SITS, 0, 0,
                              0, 0, 0, 20, 0, 0, 0, 0 };
        if (!move_ok(s, wlive[s].x, wlive[s].z, ground8(wlive[s].x, wlive[s].z), wlive[s].yaw, wlive[s].x, wlive[s].z)) wlive[s].flags = 0;
    }
    for (t = 0; t < 3000; t++) {
        for (s = 0; s < 40; s++) {
            wlive[s].vyaw = (int8_t)(wrand(13) - 6);
            if (wres[s].status & WR_BLOCKED) wlive[s].yaw = (uint16_t)((wlive[s].yaw + 300 + wrand(424)) & 1023);   /* the game turns it round */
        }
        w_step();
        for (s = 0; s < 40; s++) {
            int k, np;
            wshapew me[8];
            if (!(wlive[s].flags & WF_MOVES)) continue;
            walk_steps++;
            walk_bumps += (wres[s].status & WR_BUMPED) != 0; walk_stuck += (wres[s].status & WR_BLOCKED) != 0;
            np = shapes_at(s, wp[s].x, wp[s].z, wp[s].yaw, wp[s].h8, me);
            (void)np;
            for (k = 0; k < 5; k++) {                    /* its centre and its rim, each in a WALK cell */
                double ax = wp[s].x / 256.0 + me[0].hx * (k == 1 ? 1 : k == 2 ? -1 : 0), az = wp[s].z / 256.0 + me[0].hx * (k == 3 ? 1 : k == 4 ? -1 : 0);
                if (!(pflag[PIDX((int)floor(ax), (int)floor(az))] & PF_WALK)) { walk_bad++; break; }
            }
        }
    }
    printf("walkers: %ld steps, %ld bumped (slid along a wall or the water, or turned at one), %ld of them stuck, %ld on ground they may not walk\n", walk_steps, walk_bumps, walk_stuck, walk_bad);
    if (getenv("WDEBUG")) {   /* how big is each walker's walkable patch (flood fill of WALK blocks), and how far did it go */
        static int comp[PN * PN], stack[PN * PN];
        int nc = 0, q;
        memset(comp, 0, sizeof comp);
        for (q = 0; q < PN * PN; q++)
            if ((pflag[q] & PF_WALK) && !comp[q]) {
                int sp = 0;
                nc++; comp[q] = nc; stack[sp++] = q;
                while (sp) {
                    int c = stack[--sp], cx = c % PN, cz = c / PN, d;
                    for (d = 0; d < 4; d++) {
                        int nx2 = (cx + (d == 0) - (d == 1)) & (PN - 1), nz2 = (cz + (d == 2) - (d == 3)) & (PN - 1), nq = nz2 * PN + nx2;
                        if ((pflag[nq] & PF_WALK) && !comp[nq]) { comp[nq] = nc; stack[sp++] = nq; }
                    }
                }
            }
        for (s = 0; s < 40; s++) {
            int c = comp[PIDX((int)(wlive[s].x >> 8), (int)(wlive[s].z >> 8))], size = 0;
            for (q = 0; q < PN * PN; q++) size += comp[q] == c;
            if (s < 12) printf("  walker %d: patch of %d blocks, now at (%.1f, %.1f), stuck %d\n", s, size, wlive[s].x / 256.0, wlive[s].z / 256.0,
                               (wres[s].status & WR_BLOCKED) != 0);
        }
    }
    if (walk_bad || walk_bumps < 100) { printf("FAIL walkers\n"); fails++; }

    /* flyers: 24 at random heights fly straight and climb or sink at random; none may ever be
       below a cell's block height plus its clearance, or in a wall */
    w_reset();
    for (s = 0; s < 24; s++) {
        int x, z, b;
        do { x = wrand(256); z = wrand(256); b = pblock[PIDX(x, z)]; } while (b == 255);
        wlive[s] = (wsprite){ x * 256 + 128, z * 256 + 128, (b + 20 + wrand(60)) * 256, (uint16_t)wrand(1024), 0, 0, 16, 2, WF_MOVES, 1, 0,
                              0, 0, 0, 64, 0, 0, 0, 0 };
        if (!move_ok(s, wlive[s].x, wlive[s].z, wlive[s].y, wlive[s].yaw, wlive[s].x, wlive[s].z)) wlive[s].flags = 0;
    }
    for (t = 0; t < 3000; t++) {
        for (s = 0; s < 24; s++) { wlive[s].vyaw = (int8_t)(wrand(9) - 4); if (!wrand(60)) wlive[s].vy = (int16_t)((wrand(3) - 1) * 96); }
        w_step();
        for (s = 0; s < 24; s++) {
            wshapew me[8];
            int n, k, q;
            if (!(wlive[s].flags & WF_MOVES)) continue;
            fly_steps++;
            fly_bumps += (wres[s].status & WR_BUMPED) != 0;
            n = shapes_at(s, wp[s].x, wp[s].z, wp[s].yaw, wp[s].h8, me);
            for (k = 0; k < n; k++)
                for (q = 0; q < 5; q++) {                /* each box's centre and corners */
                    double sx = q == 4 ? 0 : (q & 1) ? 1 : -1, sz = q == 4 ? 0 : (q & 2) ? 1 : -1;
                    double px = me[k].cx + sx * me[k].hx * me[k].ux - sz * me[k].hz * me[k].uz;
                    double pz = me[k].cz + sx * me[k].hx * me[k].uz + sz * me[k].hz * me[k].ux;
                    int b = pblock[PIDX((int)floor(px), (int)floor(pz))];
                    if (wp[s].h8 < (i64)(b + 20) * 256) {   /* (a wall, 255, is the land's top: under it + 20, bad) */
                        if (!fly_bad && getenv("WDEBUG"))
                            printf("  flyer %d step %d at (%.2f, %.2f) h %lld, point (%.2f, %.2f) block %d; move_ok here %d; status %d\n", s, t,
                                   wp[s].x / 256.0, wp[s].z / 256.0, (long long)(wp[s].h8 >> 8), px, pz, b,
                                   move_ok(s, wp[s].x, wp[s].z, wp[s].h8, wp[s].yaw, wp[s].x, wp[s].z), wres[s].status);
                        fly_bad++; q = 5; k = n;
                    }
                }
        }
    }
    printf("flyers: %ld steps, %ld bumped a wall or the ground and slid, %ld below a block height or in a wall\n", fly_steps, fly_bumps, fly_bad);
    if (fly_bad || fly_bumps < 100) { printf("FAIL flyers\n"); fails++; }

    /* the pass: an airship flown along a cut pass at a height between its floor and the
       wall gets through; flown the same way 10 cells to the side, it is stopped */
    if (nwpass) {
        const corridor *c = &wpass[0];
        int lane, through[2] = { 0, 0 };
        double ang = atan2(-(c->z1 - c->z0), c->x1 - c->x0);   /* heading: forward is (cos, -sin) */
        for (lane = 0; lane < 2; lane++) {
            double off = lane ? 10 : 0, nxn = -(c->z1 - c->z0), nzn = c->x1 - c->x0, nl = hypot(nxn, nzn);
            double x0 = c->x0 + nxn / nl * off, z0 = c->z0 + nzn / nl * off;
            int top = 0, k;
            w_reset();
            for (k = 0; k <= 100; k++) {                 /* the highest block within 4 cells of the lane (the ship's width) */
                int u, v2;
                for (v2 = -4; v2 <= 4; v2++)
                    for (u = -4; u <= 4; u++) {
                        int b = pblock[PIDX((int)(x0 + (c->x1 - c->x0) * k / 100) + u, (int)(z0 + (c->z1 - c->z0) * k / 100) + v2)];
                        if (b != 255 && b > top) top = b;
                    }
            }
            wlive[0] = (wsprite){ (int32_t)(x0 * 256), (int32_t)(z0 * 256), (top + 24) * 256, (uint16_t)(lrint(ang * 512 / M_PI) & 1023), 0, 0,
                                  16, 2, WF_MOVES, 1, 0, 0, 0, 0, 64, 0, 0, 0, 0 };
            pose_all();
            if (!move_ok(0, wlive[0].x, wlive[0].z, wlive[0].y, wlive[0].yaw, wlive[0].x, wlive[0].z)) {
                if (getenv("WDEBUG")) {
                    int u, v2;
                    printf("  lane %d: start (%.1f, %.1f) at height %d (top block %d) yaw %d refused; blocks round it:\n", lane, x0, z0, top + 24, top, wlive[0].yaw);
                    for (v2 = -4; v2 <= 4; v2 += 2) {
                        printf("   ");
                        for (u = -6; u <= 6; u += 2) printf(" %3d", pblock[PIDX((int)x0 + u, (int)z0 + v2)]);
                        printf("\n");
                    }
                }
                through[lane] = -1; continue;
            }
            for (t = 0; t < 4000; t++) {
                w_step();
                if (hypot(wp[0].x / 256.0 - (c->x1 + nxn / nl * off), wp[0].z / 256.0 - (c->z1 + nzn / nl * off)) < 3) { through[lane] = 1; break; }
                if (wres[0].status & WR_BLOCKED) break;
            }
        }
        printf("the pass: along it %s; 10 cells to the side %s\n", through[0] == 1 ? "through" : through[0] < 0 ? "couldn't start" : "stopped",
               through[1] == 1 ? "through" : through[1] < 0 ? "couldn't start (in a wall)" : "stopped");
        if (through[0] != 1 || through[1] == 1) { printf("FAIL the pass\n"); fails++; }
    }

    /* solids: walkers driven at a town's footprint never end up inside it */
    w_reset();
    {
        int x = 0, z = 0, ok = 0;
        for (i = 0; i < 20000 && !ok; i++) {
            x = wrand(256); z = wrand(256);
            ok = 1;
            for (t = -5; t <= 5 && ok; t++) for (s = -5; s <= 5; s++) if (!(pflag[PIDX(x + s, z + t)] & PF_WALK)) { ok = 0; break; }
        }
        wlive[63] = (wsprite){ x * 256, z * 256, 0, 100, 0, 0, 16, 0, WF_SITS | WF_SOLID | WF_COLLIDES, 2, 0, 0, 0, 0, 0, 0, 1, 0, 0 };
        for (s = 0; s < 16; s++) {
            double a = s * 2 * M_PI / 16;
            wlive[s] = (wsprite){ (int32_t)((x + 6 * cos(a)) * 256), (int32_t)((z + 6 * sin(a)) * 256), 0, (uint16_t)(lrint(-a * 512 / M_PI + 512) & 1023),
                                  0, 0, 16, 1, WF_MOVES | WF_SITS | WF_COLLIDES, 0, 0, 0, 0, 0, 20, 0, 0, 1, 0 };
        }
        for (t = 0; t < 600; t++) {
            wshapew town[8], me[8];
            int nt;
            w_step();
            nt = shapes_at(63, wp[63].x, wp[63].z, wp[63].yaw, wp[63].h8, town);
            for (s = 0; s < 16; s++) {
                int n = shapes_at(s, wp[s].x, wp[s].z, wp[s].yaw, wp[s].h8, me), a2, b2;
                for (a2 = 0; a2 < n; a2++) for (b2 = 0; b2 < nt; b2++) if (shape_overlap(&me[a2], &town[b2])) solid_bad++;
            }
        }
        printf("solids: 16 walkers driven at a town for 600 frames, %ld frames inside it\n", solid_bad);
        if (solid_bad) { printf("FAIL solids\n"); fails++; }
    }

    /* contacts: random boxes and cylinders, the narrow test against sampling the shapes */
    w_reset();
    for (t = 0; t < 4000; t++) {
        wshapew a[8], b[8];
        int na, nb, x, y, hit = 0, ref = 0, gi, gj;
        for (s = 0; s < 2; s++) {
            wsh[10 + s] = (wshape){ (uint8_t)wrand(2), (uint8_t)(8 + wrand(40)), (uint8_t)(8 + wrand(40)), 0, 32, 0, 0 };
            wpre[5 + s] = (wpreset){ WM_FREE, 0, 0, 0, 0, 0, (uint8_t)(10 + s), 1, 16 };
            wlive[s] = (wsprite){ 128 * 256 + wrand(1536) - 768, 128 * 256 + wrand(1536) - 768, 0, (uint16_t)wrand(1024), 0, 0, 16, 0, WF_COLLIDES,
                                  (uint8_t)(5 + s), 0, 0, 0, 0, 0, 0, 0, 1, 0 };
        }
        pose_all();
        na = shapes_at(0, wp[0].x, wp[0].z, wp[0].yaw, wp[0].h8, a);
        nb = shapes_at(1, wp[1].x, wp[1].z, wp[1].yaw, wp[1].h8, b);
        for (x = 0; x < na; x++) for (y = 0; y < nb; y++) hit |= shape_overlap(&a[x], &b[y]);
        {   /* the reference, sampled 1/10 cell apart: a point in both shapes shrunk by 0.075 is a
               sure overlap; none in both grown by 0.075 (a disc that size always holds a sample)
               is a sure miss; anything between is too close to call */
            int sure_in = 0, maybe = 0;
            for (gi = -60; gi <= 60 && !sure_in; gi++)
                for (gj = -60; gj <= 60 && !sure_in; gj++) {
                    double px = 128 + gi / 10.0, pz = 128 + gj / 10.0;
                    if (in_shape_ref(0, px, pz, -0.075) && in_shape_ref(1, px, pz, -0.075)) sure_in = 1;
                    if (in_shape_ref(0, px, pz, 0.075) && in_shape_ref(1, px, pz, 0.075)) maybe = 1;
                }
            (void)ref; (void)na; (void)nb;
            if (!sure_in && maybe) { cont_edge++; continue; }
            cont_pairs++; cont_hits += sure_in;
            cont_agree += hit == sure_in;
        }
    }
    printf("contacts: %ld random pairs clear-cut (%ld too close to call), %ld overlapping, the narrow test agrees on %.2f%%\n",
           cont_pairs, cont_edge, cont_hits, 100.0 * cont_agree / cont_pairs);
    if (cont_agree * 1000 < cont_pairs * 998 || cont_hits < 200) { printf("FAIL contacts\n"); fails++; }

    if (fails) { printf("FAIL world: %d\n", fails); return 1; }
    printf("PASS world\n");
    return 0;
}

/* ---- the flight, as a game would run it ----
 * Towns (static, solid, a zone each, a lantern each), two walkers round
 * each (the core walks them: a speed and a turn), and the airship driven
 * by the pad (pressed by a little autopilot, as a player would steer:
 * town, the cut pass, the other town), the camera following it. The core
 * steps at 60 Hz; each rendered frame is one snapshot after three steps.
 * The afternoon turns to night over the flight; the lanterns light at
 * dusk. Prints what the game would read: the ship's zone and status. */

/* the demo's "player": pad presses toward a waypoint (x, z Q8; height x 256), as a
 * player would steer: turn toward it, climb or sink to its height, forward (boost
 * when far). Everything still goes through the pad register and the core's rules. */
static uint16_t pad_auto(int ship, const i64 *from, const i64 *wpt, int careful) {
    /* pure pursuit: aim at the point 8 cells ahead of the ship's nearest point on the leg */
    double ax = from[0] / 256.0, az = from[1] / 256.0, bx = wpt[0] / 256.0, bz = wpt[1] / 256.0;
    double lx = bx - ax, lz = bz - az, ll = hypot(lx, lz) + 1e-9, sx = wp[ship].x / 256.0, sz = wp[ship].z / 256.0;
    double tt = ((sx - ax) * lx + (sz - az) * lz) / ll + 8, cx = tt >= ll ? bx : ax + lx / ll * tt, cz = tt >= ll ? bz : az + lz / ll * tt;
    double dx = cx - sx, dz = cz - sz, dist = hypot(bx - sx, bz - sz);
    int want = (int)lrint(atan2(-dz, dx) * 512 / M_PI) & 1023, diff = ((want - wp[ship].yaw + 512) & 1023) - 512;
    uint16_t pad = dist < 18 && abs(diff) > 40 ? 0 : PAD_Y;   /* close and off to the side: ease off, turn tighter */
    if (diff > 6) pad |= PAD_RIGHT;
    else if (diff < -6) pad |= PAD_LEFT;
    if (wp[ship].h8 < wpt[2] - 512) pad |= PAD_UP;
    else if (wp[ship].h8 > wpt[2] + 512) pad |= PAD_DOWN;
    if (!careful && dist > 40 && abs(diff) < 40) pad |= PAD_B;   /* no boost in the pass: its turning circle is wider than the pass */
    return pad;
}

static i64 wpts[8][3];
static int nwpt;
/* the flight's clock, in 1/65536 of a day from 100/1024 (WFCOARSE: whole 1024ths, the old register) */
static void wf_time(int f, int n, int span) {
    i64 t = (getenv("WFSTART") ? atoi(getenv("WFSTART")) : 100) * 64 + (i64)f * span * 64 / (n > 1 ? n : 1);   /* WFSTART: the start, 1024ths */
    if (getenv("WFCOARSE") && *getenv("WFCOARSE")) t &= ~(i64)63;
    sun_tod = (int)((t >> 6) & 1023); sun_frac = (int)(t & 63);
    moon_elapsed = (double)f * span / (n > 1 ? n : 1);   /* the moon's clock runs with the flight's */
}
static int world_fly(const char *dir, int n) {
    int wfspan = getenv("WFSPAN") ? atoi(getenv("WFSPAN")) : 330;   /* the flight's time, 1024ths of a day from 100 (330: afternoon to night) */
    char cgp[512];
    int f, k, i, slot = 0, ship, ntown = 0, bumps = 0, lights_on = 0, cur = 0, pass_leg = -9;
    long csum = 0, cmax = 0;
    int zone_seen[64] = { 0 };
    opt_sprites = 1;
    w_reset();
    w_choose_pass();
    pass_build();
    fly_sprites_init();                                  /* (only for where it found flat land for towns) */
    for (i = 0; i < nmoam && slot < 40; i++) {
        int32_t x = moam[i].x, z = moam[i].z, g;
        if (moam[i].mesh != 0) continue;
        g = (int32_t)(ground8(x, z) >> 8);
        wlive[slot] = (wsprite){ x, z, 0, moam[i].yaw, 0, 0, 16, 0, WF_SHOWN | WF_SHADOW | WF_SITS | WF_SOLID | WF_COLLIDES, 2, 0,
                                 0, 0, 0, 0, 0, 1, 0, 0 };
        pass_zone(x, z, 5, ntown + 1);
        if (ntown < 7) wlt[ntown] = (wlight){ x, z, (int16_t)((g + 40) * 16), 12, 26, 0xFF, 0 };   /* a lantern 40 units up */
        slot++;
        for (k = 0; k < 2; k++) {
            double a = k * M_PI + ntown;
            wlive[slot] = (wsprite){ (int32_t)(x + 4.5 * cos(a) * 256), (int32_t)(z + 4.5 * sin(a) * 256), 0, (uint16_t)(lrint(-a * 512 / M_PI + 256) & 1023),
                                     0, 0, 12, 1, WF_SHOWN | WF_SHADOW | WF_SITS | WF_MOVES | WF_COLLIDES, 0, 0, 0, 0, 0, 12, (int8_t)(k ? 4 : -4), 0, 1, 0 };
            if (!getenv("WNOANIM")) wst[slot] = (wastate){ 0, WAC_RUN | WAC_MOTION, 12, 0 };   /* the walk, by distance: a cycle (two steps) 1 1/3 cells, ~2 a second: slow enough for 20 fps */
            slot++;
        }
        ntown++;
    }
    ship = slot++;
    {   /* the airship: near the first town, high enough over everything round it */
        int32_t x = wlive[0].x + 12 * 256, z = wlive[0].z;
        int top = 0, a, b2;
        for (b2 = -8; b2 <= 8; b2++) for (a = -8; a <= 8; a++) {
            int bb = pblock[PIDX((x >> 8) + a, (z >> 8) + b2)];
            if (bb != 255 && bb > top) top = bb;
        }
        wlive[ship] = (wsprite){ x, z, (top + 40) * 256, 768, 0, 0, 16, 2, WF_SHOWN | WF_SHADOW | WF_MOVES | WF_PAD | WF_COLLIDES, 1, 0,
                                 0, 0, 0, 0, 0, 0, 1, 0 };
        wlt[7] = (wlight){ 0, 0, -40, 9, 18, (uint8_t)ship, 0 };   /* the ship's own lamp, under the hull */
        if (!getenv("WNOANIM")) wst[ship] = (wastate){ 1, WAC_RUN, 16, 0 };   /* the rock: pitch and roll swings, a bob */
    }
    /* the route: over the first town, through the cut pass (nearest end first), over the
     * other town, and back; each leg's height clears the highest non-wall block near
     * its line by 30 units */
    {
        i64 pts[8][2];
        int np2 = 0, t2, k2;
        double d0, d1;
        const int32_t *last;
        pts[np2][0] = wlive[0].x; pts[np2][1] = wlive[0].z; np2++;
        if (ntown > 1) { pts[np2][0] = wlive[3].x; pts[np2][1] = wlive[3].z; np2++; }
        last = ntown > 1 ? &wlive[3].x : &wlive[0].x;    /* (x, then z: the struct's first two fields) */
        if (nwpass) {                                    /* the pass's nearer end, the far end, back */
            int near0;
            d0 = hypot(wpass[0].x0 - last[0] / 256.0, wpass[0].z0 - last[1] / 256.0);
            d1 = hypot(wpass[0].x1 - last[0] / 256.0, wpass[0].z1 - last[1] / 256.0);
            near0 = d0 < d1;
            pts[np2][0] = (i64)((near0 ? wpass[0].x0 : wpass[0].x1) * 256); pts[np2][1] = (i64)((near0 ? wpass[0].z0 : wpass[0].z1) * 256); np2++;
            pts[np2][0] = (i64)((near0 ? wpass[0].x1 : wpass[0].x0) * 256); pts[np2][1] = (i64)((near0 ? wpass[0].z1 : wpass[0].z0) * 256); np2++;
            pass_leg = np2 - 1;                          /* the legs ending here and at the next point are in the pass */
            /* (one way: past the far end the ship flies on straight; a turn there is wider than the clear ground) */
        }
        nwpt = 0;
        for (t2 = 0; t2 < np2; t2++) {
            const i64 *A = pts[(t2 + np2 - 1) % np2], *B = pts[t2];
            int top2 = 0;
            for (k2 = 0; k2 <= 64; k2++) {
                int u, v2;
                i64 x = A[0] + (B[0] - A[0]) * k2 / 64, z = A[1] + (B[1] - A[1]) * k2 / 64;
                for (v2 = -4; v2 <= 4; v2++)
                    for (u = -4; u <= 4; u++) {
                        int bb = pblock[PIDX((int)(x >> 8) + u, (int)(z >> 8) + v2)];
                        if (bb != 255 && bb > top2) top2 = bb;
                    }
            }
            wpts[nwpt][0] = B[0]; wpts[nwpt][1] = B[1]; wpts[nwpt][2] = (i64)(top2 + 30) * 256; nwpt++;
        }
    }
    wreg.padslot = (uint8_t)ship;
    wreg.cam_mode = 1; wreg.follow = (uint8_t)ship;
    wreg.back = 14 * 256; wreg.up = 5 * 256; wreg.pitch = 60;
    if (getenv("WFFOLLOW")) {                            /* WFFOLLOW=slot: the camera on that slot, close (a walker: 1) */
        wreg.follow = (uint8_t)atoi(getenv("WFFOLLOW"));
        wreg.back = 3 * 256; wreg.up = 1 * 256; wreg.pitch = 40;   /* close behind */
    }
    snprintf(cgp, sizeof cgp, "%s/cgram.bin", dir);
    write_cgram(cgp);
    for (f = 0; f < n; f++) {
        camera c;
        stats s;
        char pre[512], what[64], cgf[520];
        for (k = 0; k < 3; k++) {                        /* the game's 60 Hz: the pad in, the core steps */
            pose_all();
            if (cur < nwpt && hypot((wpts[cur][0] - wp[ship].x) / 256.0, (wpts[cur][1] - wp[ship].z) / 256.0) < 6) cur++;
            wreg.pad = cur >= nwpt ? PAD_Y : pad_auto(ship, wpts[(cur + nwpt - 1) % nwpt], wpts[cur], cur == pass_leg);   /* the pass: careful */
            if (getenv("WDEBUG") && !k && f % 40 == 0 && cur < nwpt)
                fprintf(stderr, "  f%03d ship (%.1f, %.1f) h %lld yaw %d fwd %d -> waypoint %d (%.1f, %.1f) h %lld; pad %04X\n", f, wp[ship].x / 256.0, wp[ship].z / 256.0,
                        (long long)(wp[ship].h8 >> 8), wp[ship].yaw, wlive[ship].fwd, cur, wpts[cur][0] / 256.0, wpts[cur][1] / 256.0, (long long)(wpts[cur][2] >> 8), wreg.pad);
            w_step();
            bumps += (wres[ship].status & WR_BUMPED) != 0;
            zone_seen[wres[ship].zone & 63] = 1;
        }
        wf_time(f, n, wfspan);                           /* afternoon to night (WFSPAN: how much of it) */
        if (!lights_on && f > n / 2) {                   /* the game lights the lanterns at dusk */
            for (i = 0; i < 8; i++) wlt[i].flags |= 1;
            lights_on = 1;
        }
        wind_x = (i64)f * opt_wind; wind_z = (i64)f * opt_wind / 2;
        {   /* the game's evening fog: in the second town's valley and in the pass, thickening from
               a third of the way through to half (the density byte, 0 to 12) */
            int dens = (int)((f - n * 0.15) / (n * 0.2) * 12);
            dens = dens < 0 ? 0 : dens > 12 ? 12 : dens;
            if (ntown > 1) {
                int32_t x = wlive[3].x, z = wlive[3].z;
                wfz[0] = (wfog){ x, z, 22, (uint8_t)dens, (int16_t)(((ground8(x, z) >> 8) + 30) * 16), 1 };
            }
            if (nwpass) {
                int32_t x = (int32_t)((wpass[0].x0 + wpass[0].x1) / 2 * 256), z = (int32_t)((wpass[0].z0 + wpass[0].z1) / 2 * 256);
                wfz[1] = (wfog){ x, z, 18, (uint8_t)(dens * 3 / 4), (int16_t)(((ground8(x, z) >> 8) + 20) * 16), 1 };
            }
        }
        w_snapshot(&c);                                  /* FRAME DONE, then the deadline */
        if (getenv("WJUMP") && f < atoi(getenv("WJUMP"))) {
            /* (diagnosis) this frame's camera and the same an eighth of a cell on: water areas whose
               light jumps a quarter level, counted, and pictured (cyan) where there are any */
            static uint8_t m0[SH][SW], l0[SH][SW], rgb[SW * SH * 3];
            int pass, x, y, jumps = 0, ljumps = 0, kk;
            camera c2 = c;
            for (pass = 0; pass < 2; pass++) {
                stats s2;
                if (pass && getenv("WJTIME")) wf_time(f + 1, n, wfspan);   /* the next frame's time, same camera */
                else if (pass) { c2.x += (192 * (i64)SIN[c2.yaw & 1023]) >> 14; c2.z += (192 * (i64)SIN[(c2.yaw + 256) & 1023]) >> 14; }   /* a frame's travel, 0.75 cells */
                memset(&s2, 0, sizeof s2);
                ntri = 0;
                for (i = 0; i < RTX * RTY; i++) nbin[i] = 0;
                gather(&c2, &s2);
                raster(&s2);
                sky_fill();
                if (!pass) { memcpy(m0, fb_m, sizeof m0); memcpy(l0, fb_l, sizeof l0); }
            }
            wf_time(f, n, wfspan);                       /* (back to this frame's) */
            for (y = 0; y < SH / 8; y++)
                for (x = 0; x < SW / 8; x++) {
                    int nw0 = 0, nw1 = 0, s0 = 0, s1 = 0, yy, xx;
                    for (yy = y * 8; yy < y * 8 + 8; yy++)
                        for (xx = x * 8; xx < x * 8 + 8; xx++) {
                            if (m0[yy][xx] == 1 || m0[yy][xx] == 2) { nw0++; s0 += l0[yy][xx]; }
                            if (fb_m[yy][xx] == 1 || fb_m[yy][xx] == 2) { nw1++; s1 += fb_l[yy][xx]; }
                        }
                    if (nw0 >= 48 && nw1 >= 48 && fabs((double)s0 / nw0 - (double)s1 / nw1) >= 0.25) jumps++;
                    {   /* and the land: areas of 48+ ground pixels both times whose mean light jumps a quarter level */
                        int ng0 = 0, ng1 = 0, g0 = 0, g1 = 0;
                        for (yy = y * 8; yy < y * 8 + 8; yy++)
                            for (xx = x * 8; xx < x * 8 + 8; xx++) {
                                int a0 = m0[yy][xx], a1 = fb_m[yy][xx];
                                if (a0 > 2 && a0 != 12 && a0 != 15) { ng0++; g0 += l0[yy][xx]; }
                                if (a1 > 2 && a1 != 12 && a1 != 15) { ng1++; g1 += fb_l[yy][xx]; }
                            }
                        if (ng0 >= 48 && ng1 >= 48 && fabs((double)g0 / ng0 - (double)g1 / ng1) >= 0.25) ljumps++;
                    }
                }
            if (ljumps) fprintf(stderr, "  f%03d: %d land areas jump\n", f, ljumps);
            if (jumps || (getenv("WJALL") && ljumps)) {
                char pth[512];
                for (y = 0; y < SH; y++)
                    for (x = 0; x < SW; x++)
                        for (kk = 0; kk < 3; kk++) {
                            int o = PAL1[m0[y][x]][kk] + ADD3[l0[y][x]][kk];
                            int ch = (getenv("WJALL") || m0[y][x] == 1 || m0[y][x] == 2) && m0[y][x] == fb_m[y][x] && l0[y][x] != fb_l[y][x];
                            rgb[(y * SW + x) * 3 + kk] = ch ? (kk == 0 ? 0 : 255) : (uint8_t)((o > 31 ? 31 : o) * 255 / 31);
                        }
                snprintf(pth, sizeof pth, "%s/wj%03d_%d.png", dir, f, jumps);
                write_png(pth, rgb, SW, SH, 2);
                fprintf(stderr, "  f%03d: %d water areas jump\n", f, jumps);
            }
        }
        snprintf(pre, sizeof pre, "%s/f%03d", dir, f);
        snprintf(what, sizeof what, "f%03d zone %d%s%s", f, wres[ship].zone, wres[ship].status & WR_BUMPED ? " BUMPED" : "",
                 wres[ship].status & WR_CANLAND ? " CAN LAND" : "");
        s = frame(&c, f & 1, f ? (f - 1) & 1 : -1, pre);
        snprintf(cgf, sizeof cgf, "%s.cg", pre);
        write_cgram(cgf);
        report(what, &s);
        csum += clocks(&s);
        if (clocks(&s) > cmax) cmax = clocks(&s);
    }
    printf("wfly: %d frames (%d core steps at 60 Hz), %d towns, %d sprites; the ship bumped on %d steps; zones seen:",
           n, n * 3, ntown, slot, bumps);
    for (i = 1; i < 64; i++) if (zone_seen[i]) printf(" %d", i);
    printf("; clocks avg %.2f ms, worst %.2f ms\n", csum / (double)(n ? n : 1) / 96000.0, cmax / 96000.0);
    return 0;
}

/* ---- objmock: a mockup of mesh objects on the SNES sprite (OBJ) layer ----
 * The hero, the airship, a castle and a windmill (its sails a spinning child) drawn in OBJ palettes
 * 4-7 (their own 15 colours each; 4-7 take colour math, so the light layer shades them as the
 * ground), the towns and walkers staying in BG1. Scenes: on foot (an RPG camera behind and above the
 * hero), the airship low, the airship high. Per scene: the picture, the picture with each object's
 * 16 x 16 OAM grid drawn on it, and the accounting: each object's box, its 16 x 16 entries and 8 x 8
 * tiles, the worst line's entries and 8-pixel slivers (the PPU's 32 and 34), and whether the tiles
 * fit the VRAM left: 134 tiles at OBSEL base $8000 / name select 2, double-buffered as two sets of
 * 67, filled with 8x8 entries that leave empty tiles out (the 16x16 count is printed for comparison). */
static int objmock_land(int32_t *x, int32_t *z, double ang, double r0, double r1) {   /* flat land along a heading */
    double r;
    for (r = r0; r <= r1; r += 0.5) {
        int cx = (int)(*x / 256 + r * cos(ang)), cz = (int)(*z / 256 + r * sin(ang)), u, v, lo = 999, hi = -1, ok = 1;
        for (v = -3; v <= 3; v++)
            for (u = -3; u <= 3; u++) {
                int h = CELL(hgtg, cx + u, cz + v);
                if (CELL(hraw, cx + u, cz + v) < SEA + 3) ok = 0;
                lo = h < lo ? h : lo; hi = h > hi ? h : hi;
            }
        if (ok && hi - lo < 14) { *x = cx * 256 + 128; *z = cz * 256 + 128; return 1; }
    }
    return 0;
}
/* a camera dist cells from a point (x, z, height x 256), elev degrees up, from the bearing az (sprite-yaw 1024ths: the camera
   stands along that heading from the point), looking at it */
static void objmock_cam(camera *c, i64 x, i64 z, i64 h8, double dist, double elev, int az) {
    double a = az * 2 * M_PI / 1024, e = elev * M_PI / 180, hd = dist * cos(e);
    c->x = x + (i64)(hd * cos(a) * 256); c->z = z - (i64)(hd * sin(a) * 256);
    c->y = h8 * HS / 256 + (i64)(dist * sin(e) * 256);
    c->yaw = (az + 512 + 256) & 1023;                    /* looking back along the bearing (the camera's yaw: a heading + 256) */
    c->pitch = (int)lrint(elev * 1024 / 360) & 1023;
}
#define OMDIST (getenv("OMDIST") ? atof(getenv("OMDIST")) : 18)   /* the on-foot camera: distance, elevation, bearing off straight behind */
#define OMELEV (getenv("OMELEV") ? atof(getenv("OMELEV")) : 36)
#define OMAZ (getenv("OMAZ") ? atoi(getenv("OMAZ")) : 0)
static int objmock(const char *dir) {
    static const char *names[4] = { "hero", "airship", "castle", "windmill" };
    int32_t tx = 0, tz = 0, hx, hz, ax, az, cx2, cz2, wx2, wz2;
    int i, slot = 0, hero, ship, castle, mill, sails, sc, f, total_fit = 1, cloud_az = 0;
    char cgp[512];
    opt_sprites = 1;
    w_reset();
    w_choose_pass();
    pass_build();
    fly_sprites_init();
    for (i = 0; i < nmoam; i++) if (moam[i].mesh == 0) { tx = moam[i].x; tz = moam[i].z; break; }
    /* the first town and its walkers, in BG1 as now */
    wlive[slot] = (wsprite){ tx, tz, 0, 0, 0, 0, 16, 0, WF_SHOWN | WF_SHADOW | WF_SITS | WF_SOLID | WF_COLLIDES, 2, 0, 0, 0, 0, 0, 0, 1, 0, 0 };
    slot++;
    for (i = 0; i < 2; i++) {
        double a = i * M_PI + 0.7;
        wlive[slot] = (wsprite){ (int32_t)(tx + 4.5 * cos(a) * 256), (int32_t)(tz + 4.5 * sin(a) * 256), 0, (uint16_t)(lrint(-a * 512 / M_PI + 256) & 1023),
                                 0, 0, 12, 1, WF_SHOWN | WF_SHADOW | WF_SITS | WF_MOVES | WF_COLLIDES, 0, 0, 0, 0, 0, 12, (int8_t)(i ? 4 : -4), 0, 1, 0 };
        wst[slot] = (wastate){ 0, WAC_RUN | WAC_MOTION, 12, 0 };
        slot++;
    }
    /* the hero: walking away from the town, the camera behind */
    hx = tx; hz = tz;
    if (!objmock_land(&hx, &hz, 0.3, 7, 30)) { hx = tx + 7 * 256; hz = tz; }
    hero = slot++;
    wlive[hero] = (wsprite){ hx, hz, 0, 0, 0, 0, 16, 7, WF_SHOWN | WF_SHADOW | WF_SITS | WF_MOVES | WF_COLLIDES, 0, 0, 0, 0, 0, 10, 0, 1, 0, 0 };
    wst[hero] = (wastate){ 3, WAC_RUN | WAC_MOTION, 12, 4 };
    wan[3] = (wanim){ 1, 4, 4, WA_LOOP, 0, 0, 0, 6, 1, 16 };   /* the hero's walk: its mesh + 1 */
    /* the airship, moored low beside the town */
    ax = tx; az = tz;
    if (!objmock_land(&ax, &az, 2.2, 8, 30)) { ax = tx - 6 * 256; az = tz + 6 * 256; }
    ship = slot++;
    wlive[ship] = (wsprite){ ax, az, (int32_t)(1.5 * 256 * 256 / HS), 300, 0, 0, 16, 12, WF_SHOWN | WF_SHADOW | WF_SITS | WF_COLLIDES, 1, 0, 0, 0, 0, 0, 0, 1, 0, 0 };
    wst[ship] = (wastate){ 1, WAC_RUN, 16, 5 };
    /* the landmarks: a castle ahead of the hero, a windmill to the side */
    cx2 = hx; cz2 = hz;
    if (!objmock_land(&cx2, &cz2, 0.3, 10, 40)) { cx2 = hx + 12 * 256; cz2 = hz; }
    castle = slot++;
    wlive[castle] = (wsprite){ cx2, cz2, 0, 128, 0, 0, 16, 13, WF_SHOWN | WF_SHADOW | WF_SITS | WF_SOLID | WF_COLLIDES, 2, 0, 0, 0, 0, 0, 0, 1, 0, 0 };
    wst[castle].spare = 6;
    wx2 = hx; wz2 = hz;
    if (!objmock_land(&wx2, &wz2, 1.0, 8, 30)) { wx2 = hx + 6 * 256; wz2 = hz + 8 * 256; }
    mill = slot++;
    wlive[mill] = (wsprite){ wx2, wz2, 0, 700, 0, 0, 16, 14, WF_SHOWN | WF_SHADOW | WF_SITS | WF_SOLID | WF_COLLIDES, 2, 0, 0, 0, 0, 0, 0, 1, 0, 0 };
    wst[mill].spare = 7;
    sails = slot++;                                      /* the sails: a child up the tower's front, turning */
    wlive[sails] = (wsprite){ 0, (int32_t)(0.75 * 256), (int32_t)(1.9 * 256 * 256 / HS), 0, 0, 0, 16, 15,
                              WF_SHOWN | WF_SHADOW | WF_CHILD, 3, (uint8_t)mill, 0, 0, 0, 0, 0, 1, 0, 0 };
    wst[sails] = (wastate){ 2, WAC_RUN, 16, 7 };
    printf("objmock: hero at (%d, %d), airship (%d, %d), castle (%d, %d), windmill (%d, %d); first town (%d, %d)\n",
           hx >> 8, hz >> 8, ax >> 8, az >> 8, cx2 >> 8, cz2 >> 8, wx2 >> 8, wz2 >> 8, tx >> 8, tz >> 8);
    {   /* aim the hero at the castle */
        int yaw = (int)lrint(atan2(-(double)(cz2 - hz), (double)(cx2 - hx)) * 512 / M_PI) & 1023;
        wlive[hero].yaw = (uint16_t)yaw;
    }
    snprintf(cgp, sizeof cgp, "%s/cgram.bin", dir);
    write_cgram(cgp);
    for (sc = 0; sc < 4; sc++) {
        static const char *sname[4] = { "foot", "ship_low", "ship_high", "ship_clouds" };
        camera c;
        char pre[512];
        int x, y, p, bx0[4], by0[4], bx1[4], by1[4], px[4] = { 0 }, ent[4] = { 0 }, tiles = 0, entries = 0, worst_e = 0, worst_s = 0;
        if (sc == 0) { wreg.cam_mode = 1; wreg.follow = (uint8_t)hero; wreg.back = 9 * 256; wreg.up = 6 * 256; wreg.pitch = 100; }
        else {
            /* the airship flies: up from its mooring, the camera follows it */
            wlive[ship].flags = (uint8_t)((wlive[ship].flags & ~WF_SITS) | WF_MOVES);
            wlive[ship].y = (int32_t)(ground8(ax, az) + (sc == 1 ? 40 : 110) * 256);   /* height units over the ground (~3.8 and ~10 cells) */
            wlive[ship].fwd = 20; wlive[ship].preset = 3;
            wreg.cam_mode = 1; wreg.follow = (uint8_t)ship;
            wreg.back = (sc == 1 ? 14 : 22) * 256; wreg.up = (sc == 1 ? 5 : 9) * 256; wreg.pitch = sc == 1 ? 70 : 105;
        }
        if (sc == 3) {                                   /* in the clouds: at the puffs' height, a thick patch between it and the camera */
            int best = -1, bx = 0, bz = 0, baz = 0, gx, gz, a2, k;
            for (gz = -64; gz <= 64; gz += 4)
                for (gx = -64; gx <= 64; gx += 4)
                    for (a2 = 0; a2 < 1024; a2 += 32) {
                        i64 sx2 = ax + gx * 256, sz2 = az + gz * 256;
                        double ca = cos(a2 * 2 * M_PI / 1024), sa = sin(a2 * 2 * M_PI / 1024);
                        int mid = 255, here = cover_at(sx2, sz2), score;
                        for (k = 9; k <= 13; k++) {          /* the camera 22 cells out: the cover 9-13 cells from the ship */
                            int cv = cover_at(sx2 + (i64)(k * ca * 256), sz2 - (i64)(k * sa * 256));
                            if (cv < mid) mid = cv;
                        }
                        score = mid - here;                  /* a thick patch in front, clear sky round the ship */
                        if (cover_at(sx2 + (i64)(22 * ca * 256), sz2 - (i64)(22 * sa * 256)) > 90) continue;   /* the camera itself in the clear */
                        if (score > best) { best = score; bx = (int)sx2; bz = (int)sz2; baz = a2; }
                    }
            wlive[ship].flags = (uint8_t)((wlive[ship].flags & ~WF_SITS) | WF_MOVES);
            wlive[ship].x = bx; wlive[ship].z = bz; wlive[ship].y = (int32_t)((CLOUD_Y - 8) * 256);
            wlive[ship].fwd = 0; wlive[ship].yaw = (uint16_t)((baz + 300) & 1023);   /* broadside-ish to the camera */
            cloud_az = baz;
            printf("objmock ship_clouds: the ship at (%d, %d), %d height units up; the camera's bearing %d (cover between %d)" "\n", bx >> 8, bz >> 8, CLOUD_Y - 8, baz, best);
        }
        for (f = 0; f < 40; f++) w_step();               /* under way: the walk and the rock mid-cycle */
        sun_tod = 60; sun_frac = 0;
        w_snapshot(&c);
        if (sc == 0) {                                   /* on foot: behind the hero, a little to the side, aimed ahead of it */
            i64 ex = wp[hero].x + (wp[castle].x - wp[hero].x) / 3, ez = wp[hero].z + (wp[castle].z - wp[hero].z) / 3;
            objmock_cam(&c, ex, ez, wp[hero].h8, OMDIST, OMELEV, (wp[hero].yaw + 512 + OMAZ) & 1023);
        } else if (sc == 3)                              /* through the cloud, nearly level */
            objmock_cam(&c, wp[ship].x, wp[ship].z, wp[ship].h8, 22, 4, cloud_az);
        else                                             /* the airship from three-quarters */
            objmock_cam(&c, wp[ship].x, wp[ship].z, wp[ship].h8, sc == 1 ? 15 : 26, sc == 1 ? 18 : 34, (wp[ship].yaw + 512 + 170) & 1023);
        snprintf(pre, sizeof pre, "%s/%s", dir, sname[sc]);
        frame(&c, 0, -1, pre);
        /* the accounting, per object: its pixels' box on the sprite layer */
        for (p = 0; p < 4; p++) { bx0[p] = by0[p] = 9999; bx1[p] = by1[p] = -1; }
        for (y = 0; y < SH; y++)
            for (x = 0; x < SW; x++)
                if (fb_o[y][x]) {
                    p = (fb_o[y][x] - 16) >> 4;
                    px[p]++;
                    if (x < bx0[p]) bx0[p] = x;
                    if (x > bx1[p]) bx1[p] = x;
                    if (y < by0[p]) by0[p] = y;
                    if (y > by1[p]) by1[p] = y;
                }
        printf("objmock %s:\n", sname[sc]);
        for (p = 0; p < 4; p++) {
            int w, h, cw, ch;
            if (!px[p]) { printf("  %-8s not on screen\n", names[p]); continue; }
            w = bx1[p] - bx0[p] + 1; h = by1[p] - by0[p] + 1; cw = (w + 15) / 16; ch = (h + 15) / 16;
            ent[p] = cw * ch;
            entries += ent[p]; tiles += ent[p] * 4;
            printf("  %-8s %3d x %3d px (%4d drawn): %2d 16x16 entries, %3d tiles, %4d B\n", names[p], w, h, px[p], ent[p], ent[p] * 4, ent[p] * 128);
        }
        for (y = 0; y < SH; y++) {                       /* the PPU's per-line limits: 32 entries, 34 slivers */
            int e = 0, sl = 0;
            for (p = 0; p < 4; p++) {
                int top, cw;
                if (!px[p]) continue;
                top = by0[p]; cw = (bx1[p] - bx0[p] + 16) / 16;
                if (y >= top && y < top + ((by1[p] - by0[p] + 16) / 16) * 16) { e += cw; sl += cw * 2; }
            }
            if (e > worst_e) worst_e = e;
            if (sl > worst_s) worst_s = sl;
        }
        printf("  16x16: %d entries, %d tiles (%d B a frame); worst line %d entries (of 32), %d slivers (of 34)\n",
               entries, tiles, tiles * 32, worst_e, worst_s);
        {   /* 8x8 entries, empty tiles left out: what the double-buffered OBJ VRAM holds
             * (OBSEL base $8000, name select 2: 136 tiles, one blank for BG2's moon, 67 a set, in rows) */
            int t8 = 0, w8 = 0, ty;
            static int rowcnt[SH / 8 + 2];
            memset(rowcnt, 0, sizeof rowcnt);
            for (p = 0; p < 4; p++) {
                int tx, txs, tys;
                if (!px[p]) continue;
                txs = (bx1[p] - bx0[p] + 8) / 8; tys = (by1[p] - by0[p] + 8) / 8;
                for (ty = 0; ty < tys; ty++)
                    for (tx = 0; tx < txs; tx++) {
                        int any = 0, xx, yy;
                        for (yy = 0; yy < 8 && !any; yy++)
                            for (xx = 0; xx < 8 && !any; xx++) {
                                int sx = bx0[p] + tx * 8 + xx, sy = by0[p] + ty * 8 + yy;
                                if (sx < SW && sy < SH && fb_o[sy][sx] && ((fb_o[sy][sx] - 16) >> 4) == p) any = 1;
                            }
                        if (any) { t8++; rowcnt[(by0[p] + ty * 8) / 8]++; }
                    }
            }
            /* a tile row's entries all share its 8 lines, but objects' rows are offset: take the worst
             * line as the sum over objects of their tiles in the row covering it */
            for (y = 0; y < SH; y++) {
                int e = 0;
                for (p = 0; p < 4; p++) {
                    int tx, txs, r;
                    if (!px[p] || y < by0[p] || y > by1[p]) continue;
                    r = (y - by0[p]) / 8; txs = (bx1[p] - bx0[p] + 8) / 8;
                    for (tx = 0; tx < txs; tx++) {
                        int any = 0, xx, yy;
                        for (yy = 0; yy < 8 && !any; yy++)
                            for (xx = 0; xx < 8 && !any; xx++) {
                                int sx = bx0[p] + tx * 8 + xx, sy = by0[p] + r * 8 + yy;
                                if (sx < SW && sy < SH && fb_o[sy][sx] && ((fb_o[sy][sx] - 16) >> 4) == p) any = 1;
                            }
                        e += any;
                    }
                }
                if (e > w8) w8 = e;
            }
            printf("  8x8:   %d tiles (%d B a frame); worst line %d entries/slivers (of 32/34); VRAM %s (67 a set)\n",
                   t8, t8 * 32, w8, t8 <= 67 && w8 <= 32 ? "fits" : "OVER");
            if (t8 > 67 || w8 > 32) total_fit = 0;
        }
        {   /* the picture with the OAM grids */
            static uint8_t img[SW * SH * 3];
            char path[600];
            int k;
            for (y = 0; y < SH; y++)
                for (x = 0; x < SW; x++)
                    for (k = 0; k < 3; k++) {
                        int o = fb_o[y][x] ? PAL1[fb_o[y][x]][k] + ADD3[fb_l[y][x]][k] : fb_m[y][x] ? PAL1[fb_m[y][x]][k] + ADD3[fb_l[y][x]][k]
                              : fb_b[y][x] ? B2PAL[(fb_b[y][x] >> 4) - 3][fb_b[y][x] & 15][k] : 0;
                        img[(y * SW + x) * 3 + k] = (uint8_t)((o > 31 ? 31 : o) * 255 / 31);
                    }
            for (p = 0; p < 4; p++) {
                int gx, gy, cw, ch;
                if (!px[p]) continue;
                cw = (bx1[p] - bx0[p] + 16) / 16; ch = (by1[p] - by0[p] + 16) / 16;
                for (gy = 0; gy <= ch * 16; gy++)
                    for (gx = 0; gx <= cw * 16; gx++) {
                        int X = bx0[p] + gx, Y = by0[p] + gy;
                        if ((gx % 16 && gy % 16) || X < 0 || X >= SW || Y < 0 || Y >= SH) continue;
                        img[(Y * SW + X) * 3 + 0] = 255; img[(Y * SW + X) * 3 + 1] = 0; img[(Y * SW + X) * 3 + 2] = 255;
                    }
            }
            snprintf(path, sizeof path, "%s/%s_oam.png", dir, sname[sc]);
            write_png(path, img, SW, SH, 3);
        }
    }
    return total_fit ? 0 : 1;
}

/* ---- the check: fog against where each pixel's ray crosses the fog's top ----
 * Each view is drawn without fog and with it. A pixel is fog where a fog
 * triangle won it. From the fogless depth, the ray to the ground (or 400
 * cells, the sky); where it crosses the fog's top before that (in the
 * world's curve, by bisection) the formula gives the opacity it should
 * have. Pixels binned by that: each bin's share of fog pixels must be its
 * mean opacity / 16 within 0.06, and where no crossing is in front, at most
 * 1% fog (the edges of the soft rim, interpolated across a quad). */
static int fog_test(void) {
    static uint8_t m0[SH][SW];
    static uint16_t z0[SH][SW];
    static const double edges[6] = { 0, 0.5, 4, 8, 12, 16.01 };
    long cnt[5] = { 0 }, fog[5] = { 0 }, none = 0, none_fog = 0, vc[6] = { 0 }, vf[6] = { 0 }, nsteep = 0, nclose = 0, nnear = 0;
    static double ea[SH][SW];
    static uint8_t fogm[SH][SW];
    double va[6] = { 0 };
    double asum[5] = { 0 };
    int view, zone, fails = 0, x, y, b;
    uint32_t rs2 = 31337;
    for (zone = 0; zone < 3; zone++) {
        int cx, cz, g, tries = 0;
        do {                                             /* a valley floor: land, lower than its surroundings */
            rs2 = rs2 * 1103515245u + 12345u; cx = (int)(rs2 >> 8) & 255;
            rs2 = rs2 * 1103515245u + 12345u; cz = (int)(rs2 >> 8) & 255;
            g = CELL(hgtg, cx, cz); tries++;
        } while ((g < SEA + 6 || g > 150 || CELL(hgtg, cx + 10, cz) < g + 15) && tries < 100000);
        nfsnap = 1;
        fsnap[0].x = cx * 256; fsnap[0].z = cz * 256; fsnap[0].top8 = (i64)(g + 40) * 256;
        fsnap[0].radius = 14 + zone * 6; fsnap[0].density = 10 + zone * 3; fsnap[0].on = 1;
        if (getenv("FOGDBG")) fprintf(stderr, "fog zone %d: (%d, %d) after %d tries\n", zone, cx, cz, tries);
        for (view = 0; view < 6; view++) {
            camera c;
            stats st;
            double sy, cy, sp, cp;
            int i, pass;
            if (getenv("FOGDBG")) fprintf(stderr, "  view %d\n", view);
            c.yaw = (view * 171 + zone * 50) & 1023;
            c.pitch = view < 4 ? 90 + view * 20 : 30;
            c.x = (i64)cx * 256 - ((22 * 256 * (i64)SIN[c.yaw]) >> 14);
            c.z = (i64)cz * 256 - ((22 * 256 * (i64)SIN[(c.yaw + 256) & 1023]) >> 14);
            c.y = (view == 5 ? (fsnap[0].top8 - 20 * 256) : (fsnap[0].top8 + (8 + view * 6) * 256)) * HS / 256;   /* view 5: inside the fog */
            if (c.y < ground8(c.x, c.z) * HS / 256 + 256) c.y = ground8(c.x, c.z) * HS / 256 + 256;
            for (pass = 0; pass < 2; pass++) {
                int keep = nfsnap;
                if (!pass) nfsnap = 0;
                memset(&st, 0, sizeof st);
                ntri = 0;
                for (i = 0; i < RTX * RTY; i++) nbin[i] = 0;
                gather(&c, &st);
                raster(&st);
                nfsnap = keep;
                if (!pass) { memcpy(m0, fb_m, sizeof m0); memcpy(z0, fb_z, sizeof z0); }
            }
            sy = SIN[c.yaw & 1023] / 16384.0; cy = SIN[(c.yaw + 256) & 1023] / 16384.0;
            sp = SIN[c.pitch & 1023] / 16384.0; cp = SIN[(c.pitch + 256) & 1023] / 16384.0;
            for (y = 0; y < SH; y++)
                for (x = 0; x < SW; x++) {
                    /* the ray in the camera's (curved) frame, per 1 of depth: then into the world's axes */
                    double rx = ((x * 16 + 8) - CX16) / (opt_focal * 16.0), ry = (CY16 - (y * 16 + 8)) / (opt_focal * 16.0), rz = 1;
                    double dyy = ry * cp - rz * sp, z1 = ry * sp + rz * cp, dxx = rx * cy + z1 * sy, dzz = -rx * sy + z1 * cy;
                    double tP = z0[y][x] ? 16777216.0 / z0[y][x] / 256.0 : 400.0, lo = 0, hi, a, topc = fsnap[0].top8 * HS / 65536.0, cyc = c.y / 256.0;
                    int isfog = fb_m[y][x] && !fb_tw[y][x], k2, found = 0;
                    /* g(t): the ray's height over the (curved) fog top at depth t (cells) */
#define GT(t) ((t) * dyy - (topc - cyc - curve_drop((i64)(((t) * dxx * 256) * ((t) * dxx * 256) + ((t) * dzz * 256) * ((t) * dzz * 256))) / 256.0))
                    hi = tP;
                    if ((GT(0.0) > 0) != (GT(hi) > 0)) {
                        found = 1;
                        for (k2 = 0; k2 < 40; k2++) { double mid = (lo + hi) / 2; if ((GT(mid) > 0) == (GT(lo) > 0)) lo = mid; else hi = mid; }
                    }
#undef GT
                    if (getenv("FOGDIR") && view == 0) {   /* the picture: fog magenta; the formula's opacity in the other image */
                        static uint8_t rgb1[SW * SH * 3], rgb2[SW * SH * 3];
                        int kk;
                        double ea = 0;
                        if (found) { int fb = opt_fogbreak; opt_fogbreak = 0; ea = fog_alpha(&fsnap[0], &c, c.x / 256.0 + hi * dxx, c.z / 256.0 + hi * dzz); opt_fogbreak = fb; }
                        for (kk = 0; kk < 3; kk++) {
                            int o = PAL1[m0[y][x]][kk] + ADD3[fb_l[y][x]][kk];
                            rgb1[(y * SW + x) * 3 + kk] = isfog ? (kk == 1 ? 0 : 255) : (uint8_t)((o > 31 ? 31 : o) * 255 / 31);
                            rgb2[(y * SW + x) * 3 + kk] = (uint8_t)(ea * 15);
                        }
                        if (y == SH - 1 && x == SW - 1) {
                            char p[512];
                            snprintf(p, sizeof p, "%s/fog_drawn%d.png", getenv("FOGDIR"), zone); write_png(p, rgb1, SW, SH, 2);
                            snprintf(p, sizeof p, "%s/fog_formula%d.png", getenv("FOGDIR"), zone); write_png(p, rgb2, SW, SH, 2);
                        }
                    }
                    fogm[y][x] = (uint8_t)isfog;
                    ea[y][x] = -1;
                    if (!found) continue;
                    {
                        int fb = opt_fogbreak;
                        opt_fogbreak = 0;
                        a = fog_alpha(&fsnap[0], &c, c.x / 256.0 + hi * dxx, c.z / 256.0 + hi * dzz);
                        opt_fogbreak = fb;
                    }
                    ea[y][x] = a;
                    if (z0[y][x] && tP - hi < 0.6) ea[y][x] = -2;   /* the ground within 0.6 cells past the fog's top, along the ray: the depth test's rounding decides */
                    if (hi < ZNEAR / 256.0 + 0.05) ea[y][x] = -3;     /* nearer than the near plane: clipped, as everything is */
                }
            /* the tally, leaving out pixels where the expected opacity jumps more than 2/16 to a
               neighbour (the fog's top nearly edge-on: a pixel's offset is a big change there) */
            for (y = 1; y < SH - 1; y++)
                for (x = 1; x < SW - 1; x++) {
                    double a = ea[y][x];
                    int isfog = fogm[y][x], d2, steep = 0;
                    static const int nb[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
                    if (a == -2) { nclose++; continue; }
                    if (a == -3) { nnear++; continue; }
                    if (a < 0) { none++; none_fog += isfog; continue; }
                    for (d2 = 0; d2 < 4; d2++) {
                        double o = ea[y + nb[d2][1]][x + nb[d2][0]];
                        if (o == -2 || o == -3) continue;
                        if (o < 0 ? a > 2 : fabs(o - a) > 2) steep = 1;
                    }
                    if (steep) { nsteep++; continue; }
                    for (b = 0; b < 5; b++) if (a >= edges[b] && a < edges[b + 1]) break;
                    cnt[b]++; asum[b] += a; fog[b] += isfog;
                    if (b == 2) { vc[view]++; vf[view] += isfog; va[view] += a; }
                }
        }
    }
    nfsnap = 0;
    printf("fog: 3 zones x 6 views (above, a slant, inside); left out: %ld pixels with the ground within 0.6 cells past the fog's top, "
           "%ld where the opacity jumps, %ld nearer than the near plane\n", nclose, nsteep, nnear);
    if (getenv("WDEBUG"))
        for (b = 0; b < 6; b++)
            printf("  view %d, opacity 4-8: %ld pixels, fog %.1f%%, the formula %.1f%%\n", b, vc[b], vc[b] ? 100.0 * vf[b] / vc[b] : 0.0, vc[b] ? 100 * va[b] / vc[b] / 16 : 0.0);
    for (b = 0; b < 5; b++) {
        double want = cnt[b] ? asum[b] / cnt[b] / 16 : 0, got = cnt[b] ? (double)fog[b] / cnt[b] : 0;
        printf("  opacity %4.1f-%4.1f: %6ld pixels, fog on %5.1f%% (the formula %5.1f%%)\n", edges[b], edges[b + 1] > 16 ? 16 : edges[b + 1],
               cnt[b], 100 * got, 100 * want);
        if (cnt[b] >= 500 && fabs(got - want) > 0.06) fails++;
    }
    printf("  no crossing in front: %ld pixels, fog on %.2f%%\n", none, none ? 100.0 * none_fog / none : 0.0);
    if (none && none_fog * 100 > none) fails++;
    if (cnt[3] + cnt[4] < 500) { printf("  (too little thick fog seen)\n"); fails++; }
    if (fails) { printf("FAIL fog\n"); return 1; }
    printf("PASS fog\n");
    return 0;
}
