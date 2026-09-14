/* ============================================================
 *  gen_mix16_vectors.c -- golden 16-channel render for hx_mixer_bram.v
 *
 *  Same method and output format as HX-421's gen_mix_vectors.c (copied
 *  alongside, used unchanged for the 8-channel regression), with a 16-channel
 *  scene laid out like the HX-422 audio plan plus stress channels:
 *    0-1   stream A as hard-panned lanes, 44.1 kHz, looping (a ring)
 *    2-3   stream B as hard-panned lanes, 22.05 kHz, looping
 *    4-15  22.05 kHz one-shots, and channels covering linear interp,
 *          mute, inactive, 8/11.025/32/48 kHz and an 88.2 kHz (step 2.0) voice
 *
 *  Build: gcc -I<ref> gen_mix16_vectors.c audio/audio_mixer.c containers/ring_buffer.c
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include "audio/audio_mixer.h"

#define OUT_RATE  44100
#define N         16
#define NOUT      400
#define NSRC      1000       /* non-loop channels: enough for 88.2 kHz x NOUT */
#define LLEN      96         /* loop length: small, so loops wrap often     */
#define STRIDE    1024
#define HEADROOM  3

typedef int16_t q15_t;

static uint32_t rng;
static uint32_t xr(void){ rng^=rng<<13; rng^=rng>>17; rng^=rng<<5; return rng; }

static uint64_t step_q32_32(int s, int o){ return ((uint64_t)s<<32)/(uint64_t)o; }

/* verbatim compute_pan_gains */
static void pan_gains(q15_t pan, q15_t *l, q15_t *r){
    if (pan >= 0){ *l=(q15_t)(Q15_ONE - pan); *r=Q15_ONE; }
    else         { *l=Q15_ONE; *r=(q15_t)(Q15_ONE + pan); }
}

/* {rate, cubic, active, muted, loop, volume, pan} per channel */
static const struct { int rate, cubic, active, muted, loop; int vol, pan; } scene[N] = {
    { 44100, 1, 1, 0, 1, Q15_ONE, -Q15_ONE },  /* A left lane (1:1 fast path)  */
    { 44100, 1, 1, 0, 1, Q15_ONE,  Q15_ONE },  /* A right lane                 */
    { 22050, 1, 1, 0, 1, 24000,   -Q15_ONE },  /* B left lane                  */
    { 22050, 1, 1, 0, 1, 24000,    Q15_ONE },  /* B right lane                 */
    { 22050, 1, 1, 0, 0, 30000,    0       },  /* one-shot, centre             */
    { 22050, 0, 1, 0, 0, 20000,   -12000   },  /* one-shot, linear, left       */
    { 22050, 1, 1, 1, 0, Q15_ONE,  5000    },  /* MUTED (produces, not mixed)  */
    { 22050, 1, 0, 0, 0, Q15_ONE,  0       },  /* INACTIVE (skipped)           */
    { 22050, 1, 1, 0, 0, 16000,    20000   },  /* one-shot, right              */
    { 11025, 1, 1, 0, 0, 28000,   -25000   },  /* quarter rate                 */
    { 32000, 0, 1, 0, 1, 12000,    8000    },  /* LOOP, linear                 */
    { 48000, 1, 1, 0, 0, 22000,   -5000    },  /* downsampled                  */
    { 22050, 1, 1, 0, 1, 26000,    30000   },  /* LOOP one-shot-rate           */
    {  8000, 0, 1, 0, 0, 30000,   -30000   },  /* linear, heavy upsample       */
    { 22050, 1, 1, 0, 0, 18000,    0       },  /* one-shot, centre             */
    { 88200, 1, 1, 0, 0, 20000,    15000   },  /* step 2.0: two taps per frame */
};

int main(int argc, char **argv){
    FILE *f = fopen(argc>1?argv[1]:"mix16_vectors.txt","w");
    if(!f){ perror("open"); return 1; }

    static int16_t src[N][NSRC];
    int nwrite[N];
    MixerChannelConfig cfg[N];
    for(int i=0;i<N;i++){
        nwrite[i] = scene[i].loop ? LLEN : NSRC;
        rng = 0x5EED00u + (uint32_t)scene[i].rate * 3u + (uint32_t)i;
        for(int k=0;k<nwrite[i];k++) src[i][k]=(int16_t)(xr()&0xFFFF);
        cfg[i].format=MIXER_SRC_PCM16_MONO;
        cfg[i].buffer_samples=1024;
        cfg[i].volume=(q15_t)scene[i].vol;
        cfg[i].source_sample_rate=scene[i].rate;
        cfg[i].pan=(q15_t)scene[i].pan;
        cfg[i].loop=scene[i].loop?true:false;
        cfg[i].interp=scene[i].cubic?MIXER_INTERP_CUBIC:MIXER_INTERP_LINEAR;
    }
    MixerOutputFormat ofmt={16,true,16,2};
    AudioMixer *m=mixer_create(cfg,N,OUT_RATE,ofmt,HEADROOM);
    if(!m){ fprintf(stderr,"create failed\n"); return 1; }

    for(int i=0;i<N;i++){
        mixer_write_channel(m,i,src[i],nwrite[i]);
        if(scene[i].active){ mixer_channel_start(m,i); }
        if(scene[i].muted)   mixer_mute(m,i,true);
    }

    static int16_t out[NOUT*2];
    mixer_render(m,out,NOUT);
    mixer_destroy(m);

    fprintf(f,"HDR %d %d %08x %08x %08x %d %d %d\n",
            HEADROOM, 0, 0u, (uint32_t)(-32768), (uint32_t)32767, N, NOUT, STRIDE);
    for(int i=0;i<N;i++){
        q15_t pl,pr; pan_gains((q15_t)scene[i].pan,&pl,&pr);
        uint64_t st = step_q32_32(scene[i].rate, OUT_RATE);
        int llen = scene[i].loop ? nwrite[i] : 1;
        fprintf(f,"CH %d %d %d %d %d %d %08x %08x %04x %04x %04x\n",
                i, scene[i].cubic, scene[i].active, scene[i].muted, scene[i].loop, llen,
                (uint32_t)(st>>32), (uint32_t)(st&0xFFFFFFFFu),
                (uint16_t)scene[i].vol, (uint16_t)pl, (uint16_t)pr);
    }
    for(int i=0;i<N;i++){
        fprintf(f,"SRC %d %d\n", i, nwrite[i]);
        for(int k=0;k<nwrite[i];k++) fprintf(f,"%04x\n",(uint16_t)src[i][k]);
    }
    fprintf(f,"OUT\n");
    for(int i=0;i<NOUT;i++) fprintf(f,"%04x %04x\n",(uint16_t)out[i*2],(uint16_t)out[i*2+1]);

    fclose(f);
    return 0;
}
