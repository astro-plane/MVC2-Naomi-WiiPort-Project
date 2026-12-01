/*
 * wii_audio.c  The game's sound (upstream's snd_frame: a frame of 44.1 kHz stereo, made once a game frame) to the Wii's
 * audio interface, which plays 48 kHz stereo through a DMA that asks for its next block when one ends. Between them a
 * ring: the frame is resampled into it, and the DMA's block taken from it, silence when it has run dry.
 * AGPL-3.0, like the rest of the project.
 */
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "naomi_host.h"
#include "snd.h"
#include "wii_front.h"

#define OUT_RATE 48000
#define BLOCK_FRAMES 512                        /* a DMA block: 10.7 ms */
#define BLOCK_BYTES (BLOCK_FRAMES * 4)
#define RING_FRAMES 8192                        /* a power of two */
#define TARGET_FRAMES (BLOCK_FRAMES * 4)        /* the level the ring is kept near */

static uint8_t dma[2][BLOCK_BYTES] __attribute__((aligned(32)));
static int16_t ring[RING_FRAMES * 2];
static volatile uint32_t head, tail;            /* frames written, frames read: head - tail is what is in the ring */
static volatile uint32_t dry_blocks, blocks;
static int dma_cur, opened;

static double pos;                              /* where the next output frame is in the input, in input frames */
static int16_t last[2];                         /* the previous frame's last sample */
static double level = -1;

/* the DMA ended a block: the next one is made now, from the ring */
static void block_done(void) {
    int16_t* out;
    uint32_t have = head - tail, n = BLOCK_FRAMES, i;
    dma_cur ^= 1;
    out = (int16_t*)dma[dma_cur];
    blocks++;
    if (have < n) {
        dry_blocks++;
    }
    for (i = 0; i < n; i++) {
        if (i < have) {
            uint32_t at = (tail + i) & (RING_FRAMES - 1);
            out[2 * i] = ring[2 * at];
            out[2 * i + 1] = ring[2 * at + 1];
        } else {
            out[2 * i] = out[2 * i + 1] = 0;
        }
    }
    tail += have < n ? have : n;
    DCFlushRange(out, BLOCK_BYTES);
    AUDIO_InitDMA((u32)out, BLOCK_BYTES);
}

void wii_audio_open(void) {
    if (opened || !snd_enabled()) {
        return;
    }
    AUDIO_Init(NULL);
    AUDIO_SetDSPSampleRate(AI_SAMPLERATE_48KHZ);
    memset(dma, 0, sizeof dma);
    DCFlushRange(dma, sizeof dma);
    AUDIO_RegisterDMACallback(block_done);
    AUDIO_InitDMA((u32)dma[0], BLOCK_BYTES);
    AUDIO_StartDMA();
    opened = 1;
    host_log("audio: %d Hz, blocks of %d frames, ring of %d", OUT_RATE, BLOCK_FRAMES, RING_FRAMES);
}

/* the game's frame: made, then resampled (linear, between each input frame and the one before; a little faster or slower
   to keep the ring near its level) */
extern unsigned long long aica_wii_ticks[3], aica_wii_chans;
void wii_audio_frame(void) {
    static unsigned n_frames, slow_frames;
    static uint64_t sum, worst;
    const int16_t* in = NULL;
    uint64_t t0 = gettime(), took;
    int n = snd_frame(&in);
    double step, stretch;
    uint32_t have;
    took = gettime() - t0;
    sum += took;
    if (took > worst) {
        worst = took;
    }
    if (ticks_to_microsecs(took) > 14000) {
        slow_frames++;
    }
    if (++n_frames % 600 == 0) {
        host_log("audio: %u frames, a frame of sound takes %u us on average, %u us at most, %u over 14 ms; ring %u frames, %u of %u blocks ran dry",
                 n_frames, (unsigned)(ticks_to_microsecs(sum) / 600), (unsigned)ticks_to_microsecs(worst), slow_frames,
                 (unsigned)(head - tail), (unsigned)dry_blocks, (unsigned)blocks);
        host_log("audio parts (us a frame): sound driver (ARM) %u, voices %u (%u playing on average), effects+output %u",
                 (unsigned)(ticks_to_microsecs(aica_wii_ticks[0]) / 600), (unsigned)(ticks_to_microsecs(aica_wii_ticks[1]) / 600),
                 (unsigned)(aica_wii_chans / 600 / 46), (unsigned)(ticks_to_microsecs(aica_wii_ticks[2]) / 600));
        aica_wii_ticks[0] = aica_wii_ticks[1] = aica_wii_ticks[2] = aica_wii_chans = 0;
        sum = worst = 0;
    }
    if (!opened || n <= 0 || in == NULL) {
        return;
    }
    have = head - tail;
    if (level < 0) {
        level = have;
    }
    level += ((double)have - level) * 0.05;
    stretch = ((double)TARGET_FRAMES - level) * 0.00006;       /* a ring too low is filled faster: more output frames per input */
    stretch = stretch > 0.2 ? 0.2 : stretch < -0.05 ? -0.05 : stretch;     /* a slow game plays its sound a little low, not in pieces */
    step = (double)SND_RATE / ((double)OUT_RATE * (1.0 + stretch));
    if (have + (uint32_t)(n / step) + 2 >= RING_FRAMES) {
        return;                                                 /* far too full: this frame is dropped */
    }
    while (pos < (double)n) {
        int i = (int)pos;
        double f = pos - i;
        int a0 = i > 0 ? in[2 * (i - 1)] : last[0];
        int a1 = i > 0 ? in[2 * (i - 1) + 1] : last[1];
        int b0 = in[2 * i], b1 = in[2 * i + 1];
        uint32_t at = head & (RING_FRAMES - 1);
        ring[2 * at] = (int16_t)(a0 + (int)((b0 - a0) * f));
        ring[2 * at + 1] = (int16_t)(a1 + (int)((b1 - a1) * f));
        head++;
        pos += step;
    }
    pos -= n;
    last[0] = in[2 * (n - 1)];
    last[1] = in[2 * (n - 1) + 1];
}
