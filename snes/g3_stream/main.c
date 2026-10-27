/* ============================================================
 *  hx422_g3 -- G3 gate ROM: one stream, end to end.
 *
 *  g3song.wav: a plain 44.1 kHz stereo 16-bit WAV, nothing aligned. WAVINFO
 *  (op 13) gives its data chunk; every position below is FRAMES into it.
 *  6 s: a 2 s intro (a rising
 *  arpeggio, both sides), then a 4 s loop (melody RIGHT, bass LEFT). Every
 *  note fades to zero, so the loop seam should be inaudible.
 *
 *  The first 464 ms is the HEAD (as long as the ring: the default layout's
 *  80 KB at $00000), loaded onto the second bus with LOAD2. The
 *  rest streams into an 80 KB ring (464 ms; core 0.29+, any ring size -- this
 *  is the planned music ring, not a power of two) that the ARM keeps topped up from
 *  the card; at the end of the file it seeks back to the loop point. The
 *  mixer reads the head, then the ring, guarded by the lane's write index.
 *
 *    A       restart from the head (a cold start: the head covers the seek)
 *    Y       prepared start: no head; open, wait for the ring to fill, play
 *    X       the card stalls 300 ms: the ring must absorb it (UND stays)
 *    B       the card stalls 1 s: longer than the ring. UND climbs, the
 *            music stops, then resumes WHERE IT STOPPED (it held its place)
 *    START   stop
 *    SELECT  SD TRAFFIC TEST: the 464 ms head loops as an ordinary resident
 *            sound (the ring is never read), while the ROM fires a 16 KB
 *            card read into spare space every 6 frames -- the same rhythm
 *            as the refills. Pops here: the card's activity disturbs the
 *            bus or the audio itself, and the ring's data is innocent.
 *            Clean here: the pops are in the ring's data (see R).
 *    R       VERIFY THE RING: stop playback and refills, read the same part
 *            of g3song.wav again with LOAD2 into spare space ($40000), and
 *            compare it with the ring: the core's checksum engine sums each
 *            2 KB chunk of both, and a chunk that differs is compared
 *            byte by byte (core 0.27: the 65816 has no window).
 *            Tells whether the skipping is wrong data in the ring. Use it
 *            within ~20 s of a restart (the frame index wraps at 2^20).
 *            Rows 6-9, 14 and 19: see verify_ring(). It also checks
 *            itself: chunk 0 compared twice, and the bytes at the first
 *            mismatch printed.
 *            Press A to play again.
 *    L       hold: freeze the readouts (rule the display out)
 *
 *  Diagnostic rows (added after the first cart run: skipping and a
 *  periodic noise with no underruns):
 *    BUS LEN       the access length in use
 *    SD FIFO       $3C87: bit 7 = the SD FIFO overflowed (bytes lost)
 *    BUF MIN       the lowest BUFFERED seen since the last restart: how
 *                  close the ring came to empty
 *
 *  Readouts, the two ends of the lane side by side:
 *    MIX WR / RD   the mixer's write and read index ($3CA0 / $3CA3)
 *    MIX UND       fetches the guard refused ($3CA6)
 *    BUFFERED      WR - RD in frames: how much music is in the ring
 *    ARM REFILLS   the ARM's refill count ($2B70)
 *    ARM WR / RD   the ARM's own view ($2B74 / $2B78)
 *    ARM FLAGS     1 open, 2 at end of file, 4 paused; its FatFs error;
 *                  the last refill's time (10 ms ticks) and size (KB)
 *    LAST OP       the status of the last stream command
 *    PASS / OVR    the mixer's pass length and overruns
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx422_int.h"
#include "build_id.h"
#include "b2sum.h"

#define REG_INIDISP   (*(volatile u8 *)0x002100)
#define SR2_LEN       (*(volatile u8 *)0x003C72)

#define MX_VA         (*(volatile u8 *)0x003C90)
#define MX_D0         (*(volatile u8 *)0x003C91)
#define MX_D1         (*(volatile u8 *)0x003C92)
#define MX_D2         (*(volatile u8 *)0x003C93)
#define MX_D3         (*(volatile u8 *)0x003C94)
#define MX_ON_LO      (*(volatile u8 *)0x003C95)
#define MX_ON_HI      (*(volatile u8 *)0x003C96)
#define MX_OFF_LO     (*(volatile u8 *)0x003C97)
#define MX_OFF_HI     (*(volatile u8 *)0x003C98)
#define MX_CTRL       (*(volatile u8 *)0x003C99)
#define MX_MASTER_LO  (*(volatile u8 *)0x003C9A)
#define MX_MASTER_HI  (*(volatile u8 *)0x003C9B)
#define MX_OVERRUNS   (*(volatile u8 *)0x003C9C)
#define MX_PASSLEN_LO (*(volatile u8 *)0x003C9D)
#define MX_PASSLEN_HI (*(volatile u8 *)0x003C9E)

#define LN_WR0        (*(volatile u8 *)0x003CA0)
#define LN_WR1        (*(volatile u8 *)0x003CA1)
#define LN_WR2        (*(volatile u8 *)0x003CA2)
#define LN_RD0        (*(volatile u8 *)0x003CA3)
#define LN_RD1        (*(volatile u8 *)0x003CA4)
#define LN_RD2        (*(volatile u8 *)0x003CA5)
#define LN_UND        (*(volatile u8 *)0x003CA6)

#define OP_LOAD2      9
#define OP_SOPEN      10
#define OP_SCLOSE     11
#define OP_SPAUSE     12
#define OP_WAVINFO    13

#define K_A      0x0080
#define K_X      0x0040
#define K_B      0x8000
#define K_Y      0x4000
#define K_START  0x1000
#define K_SELECT 0x2000
#define K_L      0x0020
#define K_R      0x0010
#define SONG_FRAMES 264600UL          /* 6 s */
#define LOOP_FRAMES 88200UL           /* the loop starts 2 s in */
#define CHECK_BASE  0x40000UL         /* spare second-bus space for the copy */
#define SD_FIFO  (*(volatile u8 *)0x003C87)
#define SD_CLR   (*(volatile u8 *)0x003C80)

#define W16    (1UL << 24)
#define STEREO (1UL << 25)
#define STREAM (1UL << 27)

#define HEAD_BASE   0x00000UL
#define HEAD_FRAMES 20480UL           /* 464 ms, as long as the ring */
#define HEAD_BYTES  81920UL
#define RING_BASE   0x14000UL         /* the default layout: head $00000, ring $14000 */
#define RING_BYTES  81920UL           /* 20,480 frames = 464 ms */
#define RING_FRAMES 20480UL
#define CHUNKS      40                /* the ring check's 2 KB chunks */
#define STEP_44K    61656UL

static volatile u8 *blk;
u16 last_status, bus_len, buf_min, traffic, traffic_n;
u16 first_k_set;
u32 first_ring, first_frame;
u32 ring_start;                       /* the frame in ring slot 0: HEAD_FRAMES, or 0 when prepared */

static void blanked_print(u16 x, u16 y, const char *t) {
    hx_text_print(x, y, t);        /* shadow mode: the vblank handler uploads it */
}
static void blanked_hex8(u16 x, u16 y, u16 v) {
    hx_text_hex8(x, y, v);
}
static void blanked_hex16(u16 x, u16 y, u16 v) {
    hx_text_hex16(x, y, v);
}

static void vw(u16 v, u16 w, u32 val) {
    MX_VA = (u8)((v << 4) | w);
    MX_D0 = (u8)val; MX_D1 = (u8)(val >> 8); MX_D2 = (u8)(val >> 16);
    MX_D3 = (u8)(val >> 24);
}
static void keyon(u16 m)  { MX_ON_LO = (u8)m;  MX_ON_HI = (u8)(m >> 8); }
static void keyoff(u16 m) { MX_OFF_LO = (u8)m; MX_OFF_HI = (u8)(m >> 8); }

static void put_path(const char *s) {
    u16 i;
    for (i = 0; i < 31 && s[i]; i++) blk[32 + i] = (u8)s[i];
    for (; i < 32; i++) blk[32 + i] = 0;
}
static void put24(u16 at, u32 v) { blk[at] = (u8)v; blk[at + 1] = (u8)(v >> 8); blk[at + 2] = (u8)(v >> 16); }
static void put32(u16 at, u32 v) { put24(at, v); blk[at + 3] = (u8)(v >> 24); }

/* post a command (sequence-gated, no release); wait_ack = 0 returns at once */
static u8 cmd_seq;
static void post(u16 op) {
    blk[3] = 0;
    blk[1] = (u8)op;
    cmd_seq = (u8)(blk[0] + 1);
    blk[0] = cmd_seq;
}
static u16 wait_ack(void) {
    u32 t0 = hx_ticks();
    while (blk[2] != cmd_seq) if (hx_ticks() - t0 > 10000000UL) return 0xFF;
    return blk[3];
}

u32 data_off;                          /* the WAV's data chunk, from WAVINFO */

static u16 wavinfo(void) {
    u16 st;
    put_path("g3song.wav");
    post(OP_WAVINFO);
    st = wait_ack();
    data_off = (u32)blk[4] | ((u32)blk[5] << 8) | ((u32)blk[6] << 16) | ((u32)blk[7] << 24);
    return st;
}

static u16 load_head(void) {
    put_path("g3song.wav");
    blk[20] = 0;                          /* the SD DMA path, as G1 proved it */
    put32(4, data_off);
    put24(8, HEAD_BASE);
    put24(11, HEAD_BYTES);
    post(OP_LOAD2);
    return wait_ack();
}

static void sopen(u32 start_frame) {
    put_path("g3song.wav");
    blk[19] = 0;                          /* lane 0 */
    put32(4, start_frame);                /* frames into the data chunk */
    put24(8, RING_BASE);
    put24(11, RING_BYTES);
    blk[20] = 0;                          /* frame bytes: from the WAV header */
    put32(24, LOOP_FRAMES);               /* the loop point, in frames */
    post(OP_SOPEN);
}

static u16 lane_cmd(u16 op, u32 ms) {
    blk[19] = 0;
    put24(11, ms);
    post(op);
    return wait_ack();
}

/* the stereo pair on lane 0; head_frames 0 = a prepared stream */
static void voices(u32 head_frames) {
    vw(0, 0, HEAD_BASE | W16 | STEREO | STREAM);
    vw(0, 1, head_frames);
    vw(0, 3, STEP_44K);
    vw(0, 4, 256UL);                      /* left */
    vw(0, 5, RING_BASE);
    vw(0, 6, RING_FRAMES);
    vw(1, 0, (HEAD_BASE + 2) | W16 | STEREO | STREAM);
    vw(1, 1, head_frames);
    vw(1, 3, STEP_44K);
    vw(1, 4, 256UL << 16);                /* right */
    vw(1, 5, RING_BASE + 2);
    vw(1, 6, RING_FRAMES);
}

static void restart_stats(void) { buf_min = 0xFFFF; SD_CLR = 0; }

static void cold_start(void) {
    traffic = 0;
    restart_stats();
    keyoff(0x0003);
    lane_cmd(OP_SCLOSE, 0);
    voices(HEAD_FRAMES);
    ring_start = HEAD_FRAMES;
    sopen(HEAD_FRAMES);                   /* the ring starts where the head ends */
    keyon(0x0003);                        /* at once: the head covers the open */
    last_status = wait_ack();
}

static void prepared_start(void) {
    traffic = 0;
    restart_stats();
    keyoff(0x0003);
    lane_cmd(OP_SCLOSE, 0);
    voices(0);
    ring_start = 0;
    sopen(0UL);                           /* no head: the ring holds frame 0 on */
    last_status = wait_ack();             /* returns with the ring full */
    keyon(0x0003);
}

static u32 rd24(volatile u8 *p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16); }

/* the file frame that stream frame f holds: the intro once, then the loop */
static u32 file_frame(u32 f) {
    if (f < SONG_FRAMES) return f;
    f -= LOOP_FRAMES;
    while (f >= SONG_FRAMES - LOOP_FRAMES) f -= SONG_FRAMES - LOOP_FRAMES;
    return f + LOOP_FRAMES;
}

/* core 0.27: no window -- single bytes come from the checksum engine */
static u8 win_byte(u32 a) { return b2_byte(a); }

/* the check's reference reads: LOAD2's BUFFERED mode (+20 bit 0), the same
 * f_read + SPI burst the streams use, so the reference never goes through
 * the SD DMA's partial-sector path -- which is what is under suspicion */
static void load2_to(u32 file_off, u32 dst, u32 len) {
    put_path("g3song.wav");
    blk[20] = 1;
    put32(4, file_off);
    put24(8, dst);
    put24(11, len);
    post(OP_LOAD2);
    wait_ack();
}

/* Stop, then compare the ring's 20,480 frames (80 KB) with the file, 512
 * frames at a time: each chunk is read again from the card into
 * CHECK_BASE (split where the stream wrapped to the loop point). */
static void traffic_test(void) {
    restart_stats();
    keyoff(0x0003);
    lane_cmd(OP_SCLOSE, 0);
    /* the head as an ordinary looping stereo pair: no stream flag */
    vw(0, 0, HEAD_BASE | W16 | STEREO | (1UL << 26));
    vw(0, 1, HEAD_FRAMES); vw(0, 2, 0UL);
    vw(1, 0, (HEAD_BASE + 2) | W16 | STEREO | (1UL << 26));
    vw(1, 1, HEAD_FRAMES); vw(1, 2, 0UL);
    keyon(0x0003);
    traffic = 1; traffic_n = 0;
}

/* Check the ring against the file, and check the check. A single pass came
 * back with a small BAD but a SHIFT search that matched nothing, which
 * cannot both describe the same ring -- so this prints what it compares:
 *   row 9   VFY / BAD / AT     bytes checked, wrong, the first wrong frame
 *   row 14  R xxxxxxxx F xxxxxxxx   the ring's and the file's 4 bytes there
 *   row 19  M xx xxxx xxxx     one bit per 2 KB chunk with any wrong byte (40 chunks)
 *                              (chunk 0 = bit 0 of the right-hand word)
 *           AGAIN xxxx         chunk 0 compared a second time: a different
 *                              count means the window reads are not stable */
static u16 chunk_bad(u32 f) {
    u32 g, n, k, ring_a;
    u16 bad = 0;
    g = file_frame(f);
    n = 512UL;
    if (g + n > SONG_FRAMES) n = SONG_FRAMES - g;
    load2_to(data_off + g * 4UL, CHECK_BASE, n * 4UL);
    if (n < 512UL) load2_to(data_off + LOOP_FRAMES * 4UL, CHECK_BASE + n * 4UL, (512UL - n) * 4UL);
    /* A chunk can run past the ring's end: the rest of it is at the ring's
     * start. (Until 1009 this read straight on past $1FFFF into whatever
     * lay beyond the ring, and reported those ~1,088 bytes as stale ring
     * data at slot 0 after every wrap.) */
    k = f - ring_start;                   /* the ring slot: (f - start) mod size */
    while (k >= RING_FRAMES) k -= RING_FRAMES;
    ring_a = RING_BASE + k * 4UL;
    n = RING_BASE + RING_BYTES - ring_a;
    if (n >= 2048UL) {
        if (b2_same(ring_a, CHECK_BASE, 2048UL)) return 0;   /* sums agree: skip */
    } else {
        u32 cb = CHECK_BASE + n;
        if (b2_same(ring_a, CHECK_BASE, n) && b2_same(RING_BASE, cb, 2048UL - n)) return 0;
    }
    for (k = 0; k < 2048UL; k++) {
        u32 ra = ring_a + k;
        if (ra >= RING_BASE + RING_BYTES) ra -= RING_BYTES;
        if (win_byte(ra) != win_byte(CHECK_BASE + k)) {
            if (!first_k_set) {
                first_k_set = 1;
                first_ring = ra & 0xFFFFFFFCUL;
                first_frame = f + (k >> 2);
            }
            bad++;
        }
    }
    return bad;
}

static void verify_ring(void) {
    u32 w, f, checked, bad, map_lo, map_hi, map_x;
    u16 c, i, cb, again, b;
    keyoff(0x0003);
    lane_cmd(OP_SPAUSE, 10000UL);         /* no refills while we look */
    for (c = 0; c < 4; c++) hx_wait_vblank();
    w = rd24(&LN_WR0);
    traffic = 0;
    blanked_print(1, 9,  "VFY      BAD      AT        ");
    blanked_print(1, 14, "                               ");
    blanked_print(1, 19, "                               ");
    checked = 0; bad = 0; map_lo = 0; map_hi = 0; map_x = 0; first_k_set = 0; first_frame = 0xFFFFFUL;
    for (i = 0; i < CHUNKS; i++) {
        f = w - RING_FRAMES + (u32)i * 512UL;
        cb = chunk_bad(f);
        if (cb) {
            if (i < 16) map_lo |= 1UL << i;
            else if (i < 32) map_hi |= 1UL << (i - 16);
            else map_x |= 1UL << (i - 32);
        }
        bad += cb;
        checked += 2048UL;
        blanked_hex16(5, 9, (u16)(checked >> 8));
        if ((i & 7) == 7) lane_cmd(OP_SPAUSE, 10000UL);   /* keep refills off */
    }
    first_k_set = 1;                      /* the second look must not move AT */
    again = chunk_bad(w - RING_FRAMES);
    blanked_hex16(14, 9, (u16)(bad > 0xFFFFUL ? 0xFFFFUL : bad));
    blanked_hex8(22, 9, (u16)(first_frame >> 16));
    blanked_hex16(24, 9, (u16)first_frame);
    if (bad) {
        blanked_print(1, 14, "R");
        blanked_print(14, 14, "F");
        load2_to(data_off + file_frame(first_frame) * 4UL, CHECK_BASE, 4UL);
        /* u32 variables, not "CHECK_BASE + b": 816-tcc truncated those
         * constant sums to 16 bits, so these rows read address 0..3 */
        for (b = 0; b < 4; b++) {
            u32 ca = CHECK_BASE;
            blanked_hex8(3 + b * 2, 14, win_byte(first_ring + b));
            blanked_hex8(16 + b * 2, 14, win_byte(ca + b));
        }
    }
    blanked_print(1, 19, "M");
    blanked_hex8(3, 19, (u16)map_x);
    blanked_hex16(6, 19, (u16)map_hi);
    blanked_hex16(11, 19, (u16)map_lo);
    blanked_print(16, 19, "AGAIN");
    blanked_hex16(22, 19, again);

    /* Ring slot 0: what the ARM last SENT there ($2B80, recorded by the
     * firmware as it bursts), from which file byte ($2B84), what the ring
     * HOLDS there now, and what the FILE has at that byte. Sent = file but
     * ring != sent: something wrote over it. Sent != file: the ARM read the
     * wrong bytes. */
    {
        u32 pos = (u32)blk[0x84] | ((u32)blk[0x85] << 8) | ((u32)blk[0x86] << 16)
                | ((u32)blk[0x87] << 24);
        u32 s0f = (u32)blk[0x8C] | ((u32)blk[0x8D] << 8) | ((u32)blk[0x8E] << 16);
        u32 ra = RING_BASE, ca = CHECK_BASE;
        blanked_print(1, 6, "S0 SENT          AT          ");
        blanked_print(1, 7, "S0 RING          FILE        ");
        for (b = 0; b < 4; b++) {
            blanked_hex8(9 + b * 2, 6, blk[0x80 + b]);
            blanked_hex8(9 + b * 2, 7, win_byte(ra + b));
        }
        blanked_hex8(21, 6, (u16)(pos >> 16)); blanked_hex16(23, 6, (u16)pos);
        load2_to(pos, CHECK_BASE, 4UL);
        for (b = 0; b < 4; b++) blanked_hex8(22 + b * 2, 7, win_byte(ca + b));
        /* row 8: which run and lap that record is from. F = the stream
         * frame of that slot-0 burst (firmware $2B8C), W = the lane's write
         * index now, N = the refill it was in ($2B88) and C = the lane's
         * refill count now ($2B70). N > C: the record is from an earlier
         * run, so this run never sent a burst to slot 0. */
        blanked_print(1, 8, "F       W       N     C     ");
        blanked_hex8(3, 8, (u16)(s0f >> 16)); blanked_hex16(5, 8, (u16)s0f);
        blanked_hex8(11, 8, (u16)(w >> 16)); blanked_hex16(13, 8, (u16)w);
        blanked_hex16(19, 8, (u16)blk[0x88] | ((u16)blk[0x89] << 8));
        blanked_hex16(25, 8, (u16)blk[0x70] | ((u16)blk[0x71] << 8));
    }
}

int main(void) {
    u16 s, nw, frame;
    u32 wr, rd;

    blk = (volatile u8 *)0x002B00UL;

    hx_text_init();
    if (hx_sig_ok) hx_text_shadow_on();        /* print to PSRAM, uploaded in vblank: no flicker */
    hx_text_print(1, 1, "G3 BUILD");
    hx_text_print(10, 1, HX_BUILD);
    if (!hx_sig_ok || hx_core_rev < 29) {
        hx_text_print(1, 3, "NEEDS LEAN CORE 0 29 STOPPED");
        hx_text_print(1, 4, "CORE REV");
        hx_text_dec2(10, 4, hx_core_rev);
        hx_text_screen_on();
        for (;;) ;
    }
    hx_text_print(1, 3, "CORE REV");
    hx_text_dec2(10, 3, hx_core_rev);
    hx_text_print(1, 4,  "HEAD LOAD");
    hx_text_print(1, 6,  "A RESTART  Y PREPARED");
    hx_text_print(1, 7,  "X STALL 300MS  B STALL 1S");
    hx_text_print(1, 8,  "START STOP  SEL SD  R VERIFY");
    hx_text_print(1, 10, "MIX WR");
    hx_text_print(1, 11, "MIX RD");
    hx_text_print(1, 12, "MIX UND");
    hx_text_print(1, 13, "BUFFERED");
    hx_text_print(1, 15, "ARM REFILLS");
    hx_text_print(1, 16, "ARM WR");
    hx_text_print(1, 17, "ARM RD");
    hx_text_print(1, 18, "ARM FLAGS");
    hx_text_print(1, 20, "LAST OP");
    hx_text_print(1, 21, "PASS OVR");
    hx_text_print(1, 22, "B2");
    hx_text_print(1, 23, "BUS LEN");
    hx_text_print(1, 24, "SD FIFO");
    hx_text_print(1, 25, "BUF MIN");
    hx_text_screen_on();

    hx_apu_init();
    bus_len = 5;
    SR2_LEN = (u8)bus_len;

    s = wavinfo();
    blanked_print(1, 5, "WAVINFO");
    blanked_hex8(13, 5, s);
    blanked_print(16, 5, "DATA AT");
    blanked_hex16(24, 5, (u16)data_off);
    if (s != 0) for (;;) hx_wait_vblank();
    s = load_head();
    blanked_print(13, 4, s == 0 ? "OK" : "NO");
    blanked_hex8(16, 4, s);
    if (s != 0) for (;;) hx_wait_vblank();

    MX_MASTER_LO = 0; MX_MASTER_HI = 1;
    MX_CTRL = 1;
    cold_start();

    frame = 0;
    for (;;) {
        hx_wait_vblank();
        nw = hx_pad_new[0];
        if (nw & K_A) cold_start();
        if (nw & K_Y) prepared_start();
        if (nw & K_X) last_status = lane_cmd(OP_SPAUSE, 300UL);
        if (nw & K_B) last_status = lane_cmd(OP_SPAUSE, 1000UL);
        if (nw & K_START) { traffic = 0; keyoff(0x0003); last_status = lane_cmd(OP_SCLOSE, 0); }
        if (nw & K_R) verify_ring();
        if (nw & K_SELECT) traffic_test();
        /* the traffic test: a 16 KB card read every 6 frames, never waited on */
        if (traffic && ++traffic_n >= 6 && blk[2] == cmd_seq) {
            traffic_n = 0;
            put_path("g3song.wav");
            blk[20] = 0;                  /* the SD DMA path: this tests its bursts */
            put32(4, 400000UL);
            put24(8, CHECK_BASE);
            put24(11, 16384UL);
            post(OP_LOAD2);
        }

        /* the low-water mark, every frame, not just when the display runs */
        wr = rd24(&LN_WR0);
        rd = rd24(&LN_RD0);
        if (((wr - rd) & 0xFFFFFUL) < buf_min && rd != 0) buf_min = (u16)((wr - rd) & 0xFFFFFUL);

        frame++;
        if ((frame & 7) == 0 && !(hx_pad_held[0] & K_L)) {
            blanked_hex8(13, 10, (u16)(wr >> 16)); blanked_hex16(15, 10, (u16)wr);
            blanked_hex8(13, 11, (u16)(rd >> 16)); blanked_hex16(15, 11, (u16)rd);
            blanked_hex8(13, 12, LN_UND);
            blanked_hex16(13, 13, (u16)((wr - rd) & 0xFFFFFUL));
            blanked_hex16(13, 15, (u16)blk[0x70] | ((u16)blk[0x71] << 8));
            blanked_hex8(13, 16, blk[0x76]); blanked_hex16(15, 16, (u16)blk[0x74] | ((u16)blk[0x75] << 8));
            blanked_hex8(13, 17, blk[0x7A]); blanked_hex16(15, 17, (u16)blk[0x78] | ((u16)blk[0x79] << 8));
            blanked_hex8(13, 18, blk[0x7C]); blanked_hex8(16, 18, blk[0x7D]);
            blanked_hex8(19, 18, blk[0x7E]); blanked_hex8(22, 18, blk[0x7F]);
            blanked_hex8(13, 20, last_status);
            blanked_hex16(13, 21, (u16)MX_PASSLEN_LO | ((u16)MX_PASSLEN_HI << 8));
            blanked_hex8(18, 21, MX_OVERRUNS);
            /* bytes that reached the second bus's write queue since the
             * restart, against what the ARM sent: (wr - 11025) * 4. Before
             * R only -- R's own reference loads count too. Then the FIFO
             * flags: bit 7 = overflowed. */
            {
                u32 got = (u32)SD_CLR | ((u32)(*(volatile u8 *)0x003C81) << 8)
                        | ((u32)(*(volatile u8 *)0x003C82) << 16);
                u32 exp = (wr - HEAD_FRAMES) * 4UL;
                blanked_hex8(4, 22, (u16)(got >> 16)); blanked_hex16(6, 22, (u16)got);
                blanked_print(11, 22, "X");
                blanked_hex8(13, 22, (u16)(exp >> 16)); blanked_hex16(15, 22, (u16)exp);
                blanked_print(20, 22, "F");
                blanked_hex8(22, 22, SD_FIFO);
            }
            blanked_hex8(13, 23, bus_len);
            blanked_hex8(13, 24, SD_FIFO);
            blanked_hex16(13, 25, buf_min);
        }
    }
    return 0;
}
