/* ============================================================
 *  hx_audio_hw.h -- the lean-audio core's registers, for the library's
 *  own files. A game uses the calls in hx_audio.h instead.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX_AUDIO_HW_H
#define HX_AUDIO_HW_H

/* the command block (the firmware's snescmd), byte i */
#define HX_BLK(i)      (((volatile u8 *)0x002B00)[i])

#define HX_OP_LOAD2    9
#define HX_OP_SOPEN    10
#define HX_OP_SCLOSE   11
#define HX_OP_WAVINFO  13
#define HX_OP_SOPENAT  15     /* firmware 20261010105227+: SOPEN from a frame */
#define HX_OP_SOPENTK  17     /* firmware 20261022+: SOPEN of another soundtrack in the file (+28) */
#define HX_OP_FMVBG    18     /* firmware 20261022131930+: the FMV ring filled in the background */

/* the second bus's access timing (G1 onwards) */
#define HX_SR2_LEN     (*(volatile u8 *)0x003C72)

/* the mixer, $3C90-$3C9F */
#define HX_MX_VA       (*(volatile u8 *)0x003C90)
#define HX_MX_D0       (*(volatile u8 *)0x003C91)
#define HX_MX_D1       (*(volatile u8 *)0x003C92)
#define HX_MX_D2       (*(volatile u8 *)0x003C93)
#define HX_MX_D3       (*(volatile u8 *)0x003C94)
#define HX_MX_ON_LO    (*(volatile u8 *)0x003C95)
#define HX_MX_ON_HI    (*(volatile u8 *)0x003C96)
#define HX_MX_OFF_LO   (*(volatile u8 *)0x003C97)
#define HX_MX_OFF_HI   (*(volatile u8 *)0x003C98)
#define HX_MX_CTRL     (*(volatile u8 *)0x003C99)
#define HX_MX_MAS_LO   (*(volatile u8 *)0x003C9A)
#define HX_MX_MAS_HI   (*(volatile u8 *)0x003C9B)
#define HX_MX_OVR      (*(volatile u8 *)0x003C9C)

/* stream lanes, $3CA0: +3..5 the read index, +6 underruns; lane 1 at +8 */
#define HX_LN0_RD0     (*(volatile u8 *)0x003CA3)
#define HX_LN0_RD1     (*(volatile u8 *)0x003CA4)
#define HX_LN0_RD2     (*(volatile u8 *)0x003CA5)
#define HX_LN0_UND     (*(volatile u8 *)0x003CA6)
#define HX_LN1_RD0     (*(volatile u8 *)0x003CAB)
#define HX_LN1_RD1     (*(volatile u8 *)0x003CAC)
#define HX_LN1_RD2     (*(volatile u8 *)0x003CAD)
#define HX_LN1_UND     (*(volatile u8 *)0x003CAE)
#define HX_MX_OWN_UND  (*(volatile u8 *)0x003CA7)   /* rev 0.40: own-guard voices' underruns */

/* voice word 0's flags */
#define HX_W0_16       (1UL << 24)
#define HX_W0_STEREO   (1UL << 25)
#define HX_W0_LOOP     (1UL << 26)
#define HX_W0_STREAM   (1UL << 27)
#define HX_W0_LANE1    (1UL << 28)
#define HX_W0_ADPCM    (1UL << 29)
#define HX_W0_OWN      (1UL << 30)  /* rev 0.40: guarded by its own W7 (PSRAM SFX) */

/* the handles (core rev 0.41), $3C60-$3C6F: mix_ref.c has the layout */
#define HX_TG_PLAY     (*(volatile u8 *)0x003C60)   /* W play handle; R the voice it got, $FF none */
#define HX_TG_VOL_LO   (*(volatile u8 *)0x003C61)
#define HX_TG_VOL_HI   (*(volatile u8 *)0x003C62)   /* arms the volume override */
#define HX_TG_PAN      (*(volatile u8 *)0x003C63)   /* arms the pan override */
#define HX_TG_FEED     (*(volatile u8 *)0x003C64)   /* W 1: a feed pass (rev 0.42); R bit 0 running, bit 1 fed */
#define HX_TG_STOP_LO  (*(volatile u8 *)0x003C65)   /* W ones: those voices' feeding stops */
#define HX_TG_STOP_HI  (*(volatile u8 *)0x003C66)
#define HX_TG_FED_LO   (*(volatile u8 *)0x003C65)   /* R the bytes the last pass moved */
#define HX_TG_FED_HI   (*(volatile u8 *)0x003C66)
#define HX_TG_DROP     (*(volatile u8 *)0x003C67)   /* R plays dropped; W clears */
#define HX_TG_HANDLE   (*(volatile u8 *)0x003C68)   /* the record writes: handle, */
#define HX_TG_WORD     (*(volatile u8 *)0x003C69)   /*   word, */
#define HX_TG_D0       (*(volatile u8 *)0x003C6A)   /*   bytes 0-2, */
#define HX_TG_D1       (*(volatile u8 *)0x003C6B)
#define HX_TG_D2       (*(volatile u8 *)0x003C6C)
#define HX_TG_D3       (*(volatile u8 *)0x003C6D)   /*   byte 3 writes it, and steps */

void hx_vw(u16 voice, u16 word, u32 value);   /* one voice word */
void hx_keyon(u16 mask);
void hx_keyoff(u16 mask);
u32  hx_gains(u16 vol, s16 pan);              /* word 4 from volume and pan */
u16  hx_voice_claim(u16 first);               /* a free pool voice from first to 15, or HX_NO_VOICE */

#endif
