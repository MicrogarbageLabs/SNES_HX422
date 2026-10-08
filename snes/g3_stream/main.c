/* ============================================================
 *  hx422_g3 -- G3 gate ROM: one stream, end to end.
 *
 *  g3song.bin: 6 s of 44.1 kHz stereo, 16-bit. A 2 s intro (a rising
 *  arpeggio, both sides), then a 4 s loop (melody RIGHT, bass LEFT). Every
 *  note fades to zero, so the loop seam should be inaudible.
 *
 *  The first 250 ms is the HEAD, loaded onto the second bus with LOAD2. The
 *  rest streams into a 64 KB ring (371 ms) that the ARM keeps topped up from
 *  the card; at the end of the file it seeks back to the loop point. The
 *  mixer reads the head, then the ring, guarded by the lane's write index.
 *
 *    A       restart from the head (a cold start: the head covers the seek)
 *    Y       prepared start: no head; open, wait for the ring to fill, play
 *    X       the card stalls 300 ms: the ring must absorb it (UND stays)
 *    B       the card stalls 1 s: longer than the ring. UND climbs, the
 *            music stops, then resumes WHERE IT STOPPED (it held its place)
 *    START   stop
 *    SELECT  cycle the second bus's access length 5 -> 6 -> 7 -> 8 -> 5.
 *            G0 measured writes-then-reads; a refill makes SD writes and
 *            mixer reads ALTERNATE, which G0 never did. If the noise goes
 *            at a longer length, the bus needs turnaround time.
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
 *    ARM FLAGS     1 open, 2 at end of file, 4 paused; then its FatFs error
 *    LAST OP       the status of the last stream command
 *    PASS / OVR    the mixer's pass length and overruns
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "build_id.h"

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

#define K_A      0x0080
#define K_X      0x0040
#define K_B      0x8000
#define K_Y      0x4000
#define K_START  0x1000
#define K_SELECT 0x2000
#define K_L      0x0020
#define SD_FIFO  (*(volatile u8 *)0x003C87)
#define SD_CLR   (*(volatile u8 *)0x003C80)

#define W16    (1UL << 24)
#define STEREO (1UL << 25)
#define STREAM (1UL << 27)

#define HEAD_BASE   0x00000UL
#define HEAD_FRAMES 11025UL           /* 250 ms */
#define HEAD_BYTES  44100UL
#define RING_BASE   0x10000UL
#define RING_BYTES  65536UL           /* 16,384 frames = 371 ms */
#define RING_LOG    14UL
#define LOOP_BYTES  352800UL          /* the intro: 2 s of frames */
#define STEP_44K    61656UL

static volatile u8 *blk;
u16 last_status, bus_len, buf_min;

static void blanked_print(u16 x, u16 y, const char *t) {
    REG_INIDISP = 0x8F; tm_print(x, y, t); REG_INIDISP = 0x0F;
}
static void blanked_hex8(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F; tm_hex8(x, y, v); REG_INIDISP = 0x0F;
}
static void blanked_hex16(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F; tm_hex16(x, y, v); REG_INIDISP = 0x0F;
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

static u16 load_head(void) {
    put_path("g3song.bin");
    put32(4, 0UL);
    put24(8, HEAD_BASE);
    put24(11, HEAD_BYTES);
    post(OP_LOAD2);
    return wait_ack();
}

static void sopen(u32 file_off) {
    put_path("g3song.bin");
    blk[19] = 0;                          /* lane 0 */
    put32(4, file_off);
    put24(8, RING_BASE);
    put24(11, RING_BYTES);
    blk[20] = 4;                          /* frame bytes: stereo 16-bit */
    put32(24, LOOP_BYTES);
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
    vw(0, 5, RING_BASE | (RING_LOG << 24));
    vw(1, 0, (HEAD_BASE + 2) | W16 | STEREO | STREAM);
    vw(1, 1, head_frames);
    vw(1, 3, STEP_44K);
    vw(1, 4, 256UL << 16);                /* right */
    vw(1, 5, (RING_BASE + 2) | (RING_LOG << 24));
}

static void restart_stats(void) { buf_min = 0xFFFF; SD_CLR = 0; }

static void cold_start(void) {
    restart_stats();
    keyoff(0x0003);
    lane_cmd(OP_SCLOSE, 0);
    voices(HEAD_FRAMES);
    sopen(HEAD_BYTES);                    /* the ring starts where the head ends */
    keyon(0x0003);                        /* at once: the head covers the open */
    last_status = wait_ack();
}

static void prepared_start(void) {
    restart_stats();
    keyoff(0x0003);
    lane_cmd(OP_SCLOSE, 0);
    voices(0);
    sopen(0UL);                           /* no head: the ring holds frame 0 on */
    last_status = wait_ack();             /* returns with the ring full */
    keyon(0x0003);
}

static u32 rd24(volatile u8 *p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16); }

int main(void) {
    u16 s, nw, frame;
    u32 wr, rd;

    blk = (volatile u8 *)0x002B00UL;

    tm_setup();
    tm_print(1, 1, "G3 BUILD");
    tm_print(10, 1, HX_BUILD);
    if (!hx_sig_ok || hx_core_rev < 23) {
        tm_print(1, 3, "NEEDS LEAN CORE 0 23 STOPPED");
        tm_print(1, 4, "CORE REV");
        tm_dec2(10, 4, hx_core_rev);
        tm_screen_on();
        for (;;) ;
    }
    tm_print(1, 3, "CORE REV");
    tm_dec2(10, 3, hx_core_rev);
    tm_print(1, 4,  "HEAD LOAD");
    tm_print(1, 6,  "A RESTART  Y PREPARED");
    tm_print(1, 7,  "X STALL 300MS  B STALL 1S");
    tm_print(1, 8,  "START STOP");
    tm_print(1, 10, "MIX WR");
    tm_print(1, 11, "MIX RD");
    tm_print(1, 12, "MIX UND");
    tm_print(1, 13, "BUFFERED");
    tm_print(1, 15, "ARM REFILLS");
    tm_print(1, 16, "ARM WR");
    tm_print(1, 17, "ARM RD");
    tm_print(1, 18, "ARM FLAGS");
    tm_print(1, 20, "LAST OP");
    tm_print(1, 21, "PASS OVR");
    tm_print(1, 23, "BUS LEN");
    tm_print(1, 24, "SD FIFO");
    tm_print(1, 25, "BUF MIN");
    tm_screen_on();

    hx_apu_init();
    bus_len = 5;
    SR2_LEN = (u8)bus_len;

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
        if (nw & K_START) { keyoff(0x0003); last_status = lane_cmd(OP_SCLOSE, 0); }
        if (nw & K_SELECT) {
            bus_len = (bus_len >= 8) ? 5 : bus_len + 1;
            SR2_LEN = (u8)bus_len;
            restart_stats();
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
            blanked_hex8(13, 20, last_status);
            blanked_hex16(13, 21, (u16)MX_PASSLEN_LO | ((u16)MX_PASSLEN_HI << 8));
            blanked_hex8(18, 21, MX_OVERRUNS);
            blanked_hex8(13, 23, bus_len);
            blanked_hex8(13, 24, SD_FIFO);
            blanked_hex16(13, 25, buf_min);
        }
    }
    return 0;
}
