/*
 * snd_silent.c  The sound interface (upstream's snd.h) with no sound, while the AICA/ARM7 emulation is little-endian
 * only. The game's own sound calls (nlsnd*, s3l*) are stubbed by gen_host.py. AGPL-3.0, like the rest of the project.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include "snd.h"

int snd_enabled(void) { return 0; }
int snd_frame(const int16_t** out) { (void)out; return 0; }
void snd_close(void) {}
void snd_free(void) {}
void snd_prepare(void) {}
void snd_set_frame_us(uint32_t us) { (void)us; }
int snd_frame_extra(const int16_t** out) { (void)out; return 0; }
void snd_set_sync(void (*fn)(void)) { (void)fn; }
void snd_sync(void) {}
void snd_set_calls(void (*begin)(void), void (*end)(void)) { (void)begin, (void)end; }
int snd_call_begin(void) { return 0; }
void snd_call_end(int* call) { (void)call; }
void snd_set_defer(int (*fn)(SND_WORK work, int a, int b)) { (void)fn; }
int snd_defer(SND_WORK work, int a, int b) { (void)work, (void)a, (void)b; return 0; }
void s3l_stage(void) {}
void snd_set_mixer(SND_MIXER fn) { (void)fn; }
void snd_set_extra_mixer(void* fn) { (void)fn; }
void snd_set_late_mixer(SND_MIXER fn) { (void)fn; }

/* writes into the sound RAM go to a scratch block nobody reads */
uint8_t* snd_sh4_ptr(uint32_t sh4_addr) {
    static uint8_t scratch[0x10000];
    return scratch + (sh4_addr & 0xFFFFu);
}
void snd_sh4_written(uint32_t sh4_addr, uint32_t size) { (void)sh4_addr, (void)size; }

/* the game's own calls into the sound (upstream's snd_nl.c): all succeed and nothing sounds */
int32_t nlsndSeqRequest(uint32_t request) { (void)request; return 0; }
int32_t nlsndInit(const void* driver, int32_t mode) { (void)driver, (void)mode; return 0; }
int32_t nlsndPackLoad(const void* pack, int32_t port) { (void)pack, (void)port; return 0; }
int32_t nlsndPackLoad_Open(const void* pack, int32_t port, int32_t chunk) { (void)pack, (void)port, (void)chunk; return 0; }
int32_t nlsndPackLoadStatus(void) { return -1; }                 /* nothing going on */
int32_t nlsndPackFree(int32_t port) { (void)port; return 0; }
int32_t nlsndPackFreeBG(int32_t port) { (void)port; return 0; }
int32_t nlsndRemainMem(void) { return 0x100000; }
const char* nlsndVersion(void) { return "silent"; }
int32_t nlsndSystemControl(uint16_t pack, uint32_t command, int32_t param) { (void)pack, (void)command, (void)param; return 0; }
int32_t nlsndControlChange(uint32_t pack, uint32_t midich, uint32_t command, int32_t param) { (void)pack, (void)midich, (void)command, (void)param; return 0; }
int32_t nlsndStreamInit(int16_t mono, int16_t stereo, int16_t mode, int16_t count) { (void)mono, (void)stereo, (void)mode, (void)count; return 0; }
