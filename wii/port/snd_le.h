/*
 * snd_le.h  The sound chip's RAM (and the sound driver's packs) are little-endian bytes, as the ARM7 sees them: these read
 * and write a 16 or 32-bit value in them, whatever the host's byte order. Put before the sound sources with -include.
 * AGPL-3.0, like the rest of the project.
 */
#ifndef SND_LE_H
#define SND_LE_H

#include <stdint.h>
#include <string.h>

#ifdef WII_BE
static inline uint32_t snd_ld32(const void* p) {
    const uint8_t* q = (const uint8_t*)p;
    return (uint32_t)q[0] | (uint32_t)q[1] << 8 | (uint32_t)q[2] << 16 | (uint32_t)q[3] << 24;
}
static inline uint16_t snd_ld16(const void* p) {
    const uint8_t* q = (const uint8_t*)p;
    return (uint16_t)(q[0] | q[1] << 8);
}
static inline void snd_st32(void* p, uint32_t v) {
    uint8_t* q = (uint8_t*)p;
    q[0] = (uint8_t)v, q[1] = (uint8_t)(v >> 8), q[2] = (uint8_t)(v >> 16), q[3] = (uint8_t)(v >> 24);
}
static inline void snd_st16(void* p, uint32_t v) {
    uint8_t* q = (uint8_t*)p;
    q[0] = (uint8_t)v, q[1] = (uint8_t)(v >> 8);
}
#else
static inline uint32_t snd_ld32(const void* p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint16_t snd_ld16(const void* p) { uint16_t v; memcpy(&v, p, 2); return v; }
static inline void snd_st32(void* p, uint32_t v) { memcpy(p, &v, 4); }
static inline void snd_st16(void* p, uint32_t v) { uint16_t h = (uint16_t)v; memcpy(p, &h, 2); }
#endif

#define SND_LD32(p) snd_ld32(p)
#define SND_LD16(p) snd_ld16(p)
#define SND_ST32(p, v) snd_st32((p), (uint32_t)(v))
#define SND_ST16(p, v) snd_st16((p), (uint32_t)(v))

#endif
