/* ============================================================
 *  b2sum.h -- the second bus's checksum engine, for test ROMs (core 0.27+).
 *
 *  The 65816 does not see the second bus: there is no window. To look at
 *  what is in it, the core sums any range on the FPGA (Fletcher-16x2 from
 *  0: s1 += byte, s2 += s1, both mod 65,536). Two ranges with the same
 *  bytes give the same sums; a one-byte range's s1 IS the byte, so a ROM
 *  can read single bytes when it has to (slowly: a few hundred cycles each).
 *  The engine is the bus's lowest-priority client, so a sum taken while the
 *  mixer plays or a stream refills is still exact, only slower.
 *
 *  From core 0.54 the engine is a bring-up tool, built only by
 *  build-fpga -BringUp. Without it every sum reads 0 at once, so two sums
 *  always agree: check b2_present() before trusting a comparison.
 *
 *  Include once, after hx422.h. Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef B2SUM_H
#define B2SUM_H

#define B2_CK_A0   (*(volatile u8 *)0x003CB0)
#define B2_CK_A1   (*(volatile u8 *)0x003CB1)
#define B2_CK_A2   (*(volatile u8 *)0x003CB2)
#define B2_CK_N0   (*(volatile u8 *)0x003CB3)
#define B2_CK_N1   (*(volatile u8 *)0x003CB4)
#define B2_CK_N2   (*(volatile u8 *)0x003CB5)
#define B2_CK_GO   (*(volatile u8 *)0x003CB6)
#define B2_CK_S1L  (*(volatile u8 *)0x003CB8)
#define B2_CK_S1H  (*(volatile u8 *)0x003CB9)
#define B2_CK_S2L  (*(volatile u8 *)0x003CBA)
#define B2_CK_S2H  (*(volatile u8 *)0x003CBB)

u16 b2_s1, b2_s2;

/* is the checksum engine built in? ($3C73 bit 0, core 0.54+) */
static u16 b2_present(void) {
    return (u16)((*(volatile u8 *)0x003C73) & 1);
}

/* sum [a, a + n); results in b2_s1 / b2_s2 */
static void b2_sum(u32 a, u32 n) {
    B2_CK_A0 = (u8)a; B2_CK_A1 = (u8)(a >> 8); B2_CK_A2 = (u8)(a >> 16);
    B2_CK_N0 = (u8)n; B2_CK_N1 = (u8)(n >> 8); B2_CK_N2 = (u8)(n >> 16);
    B2_CK_GO = 1;
    while (B2_CK_GO & 1) ;
    b2_s1 = (u16)B2_CK_S1L | ((u16)B2_CK_S1H << 8);
    b2_s2 = (u16)B2_CK_S2L | ((u16)B2_CK_S2H << 8);
}

/* one byte: its one-byte sum */
static u8 b2_byte(u32 a) {
    B2_CK_A0 = (u8)a; B2_CK_A1 = (u8)(a >> 8); B2_CK_A2 = (u8)(a >> 16);
    B2_CK_N0 = 1; B2_CK_N1 = 0; B2_CK_N2 = 0;
    B2_CK_GO = 1;
    while (B2_CK_GO & 1) ;
    return B2_CK_S1L;
}

/* do [a, a+n) and [b, b+n) hold the same bytes? */
static u16 b2_same(u32 a, u32 b, u32 n) {
    u16 s1, s2;
    b2_sum(a, n); s1 = b2_s1; s2 = b2_s2;
    b2_sum(b, n);
    return (u16)(s1 == b2_s1 && s2 == b2_s2);
}

#endif
