/*
 * rd_gx.c  The Wii's GX back end: the triangles rd.c collected this frame (rd_frame's lists), drawn by the GPU
 * in place of rd_soft.c's software rasteriser. AGPL-3.0, like the rest of the project.
 *
 * What it does, by rd_soft.c's rules:
 *  - the game's triangles are in game pixels with z = 1/w (bigger nearer). A triangle with varying z is sent as
 *    clip coordinates (x * w, y * w, w) through a perspective projection that maps 1/w linearly to depth, so the
 *    GPU divides and interpolates the texture coordinates as the PowerVR does. A triangle of one z (every sprite and
 *    all of the front end) goes through an orthographic projection with its depth worked out here, which keeps
 *    layers that lie close together in z apart.
 *  - lists in the PowerVR's order: opaque, punch-through (alpha 128 and up, writes depth), translucent (tested against
 *    the depth, not written, drawn far to near by each triangle's mean 1/w).
 *  - textures: ARGB1555/ARGB4444 as RGB5A3, RGB565 as it is, PAL4/PAL8 as CI4/CI8 with the palette loaded as a TLUT
 *    for each state, so a palette change costs 16 or 256 entries and no texel.
 * Mip maps are the game's own levels, filtered trilinear when the state is bilinear. Not done yet: fog, the GPU's own model path (rd_gpu_tl stays 0), destination alpha.
 */

#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <malloc.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

#include "rd.h"
#include "rd_gx.h"
#include "rd_list.h"

extern void host_log(const char* fmt, ...);

/* ---- the pipe ---- */
#define FIFO_SIZE (256 * 1024)
static void* gp_fifo;
static GXRModeObj* mode;
static int inited;

/* ---- textures ---- */
typedef struct TEX {
    const RD_TEXTURE* key;
    uint32_t serial;
    int slab;           /* 1 + the slab entry it draws from (small textures, by serial), 0 none */
    uint32_t hash;      /* of the texels it was made from: a new serial with the same texels needs no new conversion */
    int w, h;
    int fmt;            /* a GX_TF_ */
    int pal;            /* 0, 4 or 8: the entries a TLUT loads */
    int levels;         /* mip levels after the first */
    void* data;
    size_t bytes;
    GXTexObj obj;
    struct TEX* next;
} TEX;

#define NBUCKET 512
#define TEX_BUDGET (8u * 1024 * 1024)   /* the most seen in use is about 7 MB; when full the pool empties and refills */
extern void* host_mem2_alloc(size_t bytes);
/* textures live in one pool taken once at start, so a full heap can't starve them; a flush resets it whole */
static uint8_t* tex_pool;
static size_t tex_pool_used;
static unsigned tex_fail_log;
static int tex_pool_tried;
static TEX* bucket[NBUCKET];
static size_t tex_bytes;
size_t rd_gx_tex_bytes(void) { return tex_bytes; }
static int tex_failed;      /* an allocation failed this frame: the cache is emptied at the next */

static uint16_t to_5a3(int fmt, unsigned p) {
    switch (fmt) {
    case RD_ARGB1555:
        if (p & 0x8000) {
            return (uint16_t)p;     /* RGB5A3 with its top bit set is RGB555, opaque: the same bits */
        }
        return (uint16_t)((p >> 11 & 15) << 8 | (p >> 6 & 15) << 4 | (p >> 1 & 15));
    case RD_ARGB4444:
        return (uint16_t)((p >> 13) << 12 | (p & 0x0FFF));
    default:
        return (uint16_t)p;
    }
}

static uint16_t pal_5a3(uint32_t c) {
    unsigned a = c >> 24, r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255;
    if (a >= 0xE0) {
        return (uint16_t)(0x8000 | (r >> 3) << 10 | (g >> 3) << 5 | (b >> 3));
    }
    return (uint16_t)((a >> 5) << 12 | (r >> 4) << 8 | (g >> 4) << 4 | (b >> 4));
}

static void tex_free(TEX* t) {
    t->data = NULL;
    tex_bytes -= t->bytes;
    t->bytes = 0;
}

static void tex_flush_all(void) {
    int i;
    for (i = 0; i < NBUCKET; i++) {
        TEX *t = bucket[i], *n;
        for (; t != NULL; t = n) {
            n = t->next;
            tex_free(t);
            free(t);
        }
        bucket[i] = NULL;
    }
    tex_bytes = 0;
    tex_pool_used = 0;
}

/* mid-frame, when the pool is full: the GPU finishes what it was sent, then every texture's texels are let go of (the
   entries stay, so a texture being made is still valid) and each is made again at its next use. Once a frame. */
static int tex_midflush_done;
static unsigned tex_midflushes;
static int tex_flush_now(void) {
    int i;
    if (tex_midflush_done) {
        return 0;
    }
    tex_midflush_done = 1;
    GX_DrawDone();
    for (i = 0; i < NBUCKET; i++) {
        TEX* t;
        for (t = bucket[i]; t != NULL; t = t->next) {
            t->data = NULL;
            t->bytes = 0;
        }
    }
    tex_bytes = 0;
    tex_pool_used = 0;
    GX_InvalidateTexAll();
    if (tex_midflushes++ % 20 == 0) {
        host_log("rd_gx: texture pool full, emptied in the frame (%u times so far)", tex_midflushes);
    }
    return 1;
}

/* the bytes one level of w by h takes in GX's tiled layout */
static size_t level_bytes(int format, int w, int h) {
    if (format == RD_PAL4) {
        return (size_t)((w + 7) & ~7) * ((h + 7) & ~7) / 2;
    }
    if (format == RD_PAL8) {
        return (size_t)((w + 7) & ~7) * ((h + 3) & ~3);
    }
    return (size_t)((w + 3) & ~3) * ((h + 3) & ~3) * 2;
}

/* one level's texels (src, w by h, untwiddled) tiled into out, level_bytes long */
static void conv_level(int format, const void* src, int w, int h, uint8_t* out) {
    const uint16_t* s16 = (const uint16_t*)src;
    const uint8_t* s8 = (const uint8_t*)src;
    int x, y, tx, ty;
    if (format == RD_PAL4 && (w & 7) == 0 && (h & 7) == 0) {     /* whole tiles: no edge to repeat */
        int nt = w / 8;
        for (ty = 0; ty < h / 8; ty++) {
            for (tx = 0; tx < nt; tx++) {
                uint8_t* d = out + ((size_t)(ty * nt + tx)) * 32;
                const uint8_t* r = s8 + (size_t)(ty * 8) * w + tx * 8;
                for (y = 0; y < 8; y++, r += w, d += 4) {
                    d[0] = (uint8_t)((r[0] & 15) << 4 | (r[1] & 15)), d[1] = (uint8_t)((r[2] & 15) << 4 | (r[3] & 15));
                    d[2] = (uint8_t)((r[4] & 15) << 4 | (r[5] & 15)), d[3] = (uint8_t)((r[6] & 15) << 4 | (r[7] & 15));
                }
            }
        }
    } else if (format == RD_PAL8 && (w & 7) == 0 && (h & 3) == 0) {
        int nt = w / 8;
        for (ty = 0; ty < h / 4; ty++) {
            for (tx = 0; tx < nt; tx++) {
                uint32_t* d = (uint32_t*)(out + ((size_t)(ty * nt + tx)) * 32);
                const uint8_t* r = s8 + (size_t)(ty * 4) * w + tx * 8;
                for (y = 0; y < 4; y++, r += w, d += 2) {
                    memcpy(d, r, 8);
                }
            }
        }
    } else if (format == RD_RGB565 && (w & 3) == 0 && (h & 3) == 0) {
        int nt = w / 4;
        for (ty = 0; ty < h / 4; ty++) {
            for (tx = 0; tx < nt; tx++) {
                uint8_t* d = out + ((size_t)(ty * nt + tx)) * 32;
                const uint16_t* r = s16 + (size_t)(ty * 4) * w + tx * 4;
                for (y = 0; y < 4; y++, r += w, d += 8) {
                    memcpy(d, r, 8);
                }
            }
        }
    } else if (format == RD_PAL4) {
        int pw = (w + 7) & ~7, ph = (h + 7) & ~7;
        for (ty = 0; ty < ph / 8; ty++) {
            for (tx = 0; tx < pw / 8; tx++) {
                uint8_t* d = out + ((size_t)(ty * (pw / 8) + tx)) * 32;
                for (y = 0; y < 8; y++) {
                    int sy = ty * 8 + y < h ? ty * 8 + y : h - 1;
                    for (x = 0; x < 8; x += 2) {
                        int sx0 = tx * 8 + x < w ? tx * 8 + x : w - 1;
                        int sx1 = tx * 8 + x + 1 < w ? tx * 8 + x + 1 : w - 1;
                        d[y * 4 + x / 2] = (uint8_t)((s8[sy * w + sx0] & 15) << 4 | (s8[sy * w + sx1] & 15));
                    }
                }
            }
        }
    } else if (format == RD_PAL8) {
        int pw = (w + 7) & ~7, ph = (h + 3) & ~3;
        for (ty = 0; ty < ph / 4; ty++) {
            for (tx = 0; tx < pw / 8; tx++) {
                uint8_t* d = out + ((size_t)(ty * (pw / 8) + tx)) * 32;
                for (y = 0; y < 4; y++) {
                    int sy = ty * 4 + y < h ? ty * 4 + y : h - 1;
                    for (x = 0; x < 8; x++) {
                        int sx = tx * 8 + x < w ? tx * 8 + x : w - 1;
                        d[y * 8 + x] = s8[sy * w + sx];
                    }
                }
            }
        }
    } else {
        int pw = (w + 3) & ~3, ph = (h + 3) & ~3;
        for (ty = 0; ty < ph / 4; ty++) {
            for (tx = 0; tx < pw / 4; tx++) {
                uint16_t* d = (uint16_t*)(out + ((size_t)(ty * (pw / 4) + tx)) * 32);
                for (y = 0; y < 4; y++) {
                    int sy = ty * 4 + y < h ? ty * 4 + y : h - 1;
                    for (x = 0; x < 4; x++) {
                        int sx = tx * 4 + x < w ? tx * 4 + x : w - 1;
                        d[y * 4 + x] = format == RD_RGB565 ? s16[sy * w + sx] : to_5a3(format, s16[sy * w + sx]);
                    }
                }
            }
        }
    }
}

/* t's texels, and their mip levels, in GX's layout (each level after the one before); 0 when there is no room */
#define SLAB_BYTES 1024
static uint8_t* conv_fixed;     /* set: tex_convert writes there (a slab of SLAB_BYTES), not in the pool */
static int tex_convert(TEX* t, const RD_TEXTURE* src) {
    int w = src->width, h = src->height, k, levels = 0, efmt;
    size_t bytes = 0, at = 0;
    uint8_t* out;

    if (src->texels == NULL || w < 1 || h < 1 || w > 1024 || h > 1024) {
        static unsigned told;
        if (told++ < 40) {
            host_log("rd_gx: texture not made: %dx%d fmt %d texels %p unpack %p (texture %p)", w, h, src->format, src->texels,
                     (void*)src->unpack, (const void*)src);
        }
        return 0;
    }
    if (src->format != RD_PAL4 && src->format != RD_PAL8 && src->format != RD_RGB565 && src->format != RD_ARGB1555 &&
        src->format != RD_ARGB4444) {
        static unsigned told;
        if (told++ < 40) {
            host_log("rd_gx: texture of a format not handled: %dx%d fmt %d (texture %p)", w, h, src->format, (const void*)src);
        }
    }
    if (src->corner != 0 || src->unpack != NULL) {
        static unsigned told;
        if (told++ < 40) {
            host_log("rd_gx: texture %dx%d fmt %d drawn from its corner %d / unpack %p: GX draws all of its texels", w, h,
                     src->format, src->corner, (void*)src->unpack);
        }
    }
    for (k = 1; k <= src->levels && k <= 10; k++) {
        if (src->mip[k] == NULL) {
            break;
        }
        levels = k;
    }
    /* a PAL4 texture's texels are bytes the game adds to the palette base whole: any past 15 reach entries 16 and up, which
       a 4-bit index can't, so such a texture is made as PAL8 */
    efmt = src->format;
    if (efmt == RD_PAL4) {
        const uint8_t* tx = (const uint8_t*)src->texels;
        size_t q, nq = (size_t)w * (size_t)h;
        unsigned hi = 0;
        for (q = 0; q + 4 <= nq; q += 4) {     /* four at a time: any byte past 15 has a bit in 0xF0 */
            uint32_t wd;
            memcpy(&wd, tx + q, 4);
            if (wd & 0xF0F0F0F0u) {
                hi++;
                break;
            }
        }
        for (; q < nq && hi == 0; q++) {
            if (tx[q] > 15) {
                hi++;
            }
        }
        if (hi != 0) {
            static unsigned told;
            efmt = RD_PAL8;
            if (told++ < 30) {
                host_log("rd_gx: PAL4 texture %dx%d has %u texels past 15: made as PAL8 (texture %p)", w, h, hi, (const void*)src);
            }
        }
    }
    for (k = 0; k <= levels; k++) {
        bytes += level_bytes(efmt, w >> k > 1 ? w >> k : 1, h >> k > 1 ? h >> k : 1);
    }
    t->w = w, t->h = h, t->levels = levels;
    t->pal = efmt == RD_PAL4 ? 4 : efmt == RD_PAL8 ? 8 : 0;
    t->fmt = t->pal == 4 ? GX_TF_CI4 : t->pal == 8 ? GX_TF_CI8 : efmt == RD_RGB565 ? GX_TF_RGB565 : GX_TF_RGB5A3;
    if (tex_pool == NULL && !tex_pool_tried) {
        /* taken on first use: at init the game's RAM isn't mapped yet and MEM2 below its end is still free to hand out */
        void* m = host_mem2_alloc(TEX_BUDGET + 32);
        tex_pool_tried = 1;
        tex_pool = m ? (uint8_t*)(((uintptr_t)m + 31) & ~(uintptr_t)31) : NULL;
    }
    if (conv_fixed != NULL) {
        if (bytes > SLAB_BYTES) {
            return 0;
        }
        out = conv_fixed;
        tex_bytes += t->data != NULL ? 0 : 0;
    } else if (t->data != NULL && t->bytes == bytes) {
        out = t->data;                      /* same size as before: the texels are rewritten in place */
        tex_bytes -= t->bytes;
    } else if (tex_pool != NULL && tex_pool_used + ((bytes + 31) & ~(size_t)31) > TEX_BUDGET &&
               ((bytes + 31) & ~(size_t)31) <= TEX_BUDGET && tex_flush_now()) {
        out = tex_pool;                     /* the pool emptied: this one first */
        tex_pool_used = (bytes + 31) & ~(size_t)31;
    } else if (tex_pool == NULL || tex_pool_used + ((bytes + 31) & ~(size_t)31) > TEX_BUDGET) {
        if (tex_fail_log++ < 20) {
            host_log("rd_gx: texture pool full (%u KB used), %dx%d wants %u bytes: cache will be emptied", (unsigned)(tex_pool_used >> 10), w, h, (unsigned)bytes);
        }
        return 0;
    } else {
        if (t->data != NULL) {
            tex_bytes -= t->bytes;
        }
        out = tex_pool + tex_pool_used;
        tex_pool_used += (bytes + 31) & ~(size_t)31;
    }
    for (k = 0; k <= levels; k++) {
        int lw = w >> k > 1 ? w >> k : 1, lh = h >> k > 1 ? h >> k : 1;
        conv_level(efmt, k == 0 ? src->texels : src->mip[k], lw, lh, out + at);
        at += level_bytes(efmt, lw, lh);
    }
    DCFlushRange(out, bytes);
    if (conv_fixed != NULL) {
        t->data = out;
        t->bytes = 0;                       /* the slab's, not the pool's */
    } else {
        t->data = out;
        t->bytes = bytes;
        tex_bytes += bytes;
    }
    if (t->pal) {
        GX_InitTexObjCI(&t->obj, out, (u16)w, (u16)h, (u8)t->fmt, GX_REPEAT, GX_REPEAT, levels ? GX_TRUE : GX_FALSE, GX_TLUT0);
    } else {
        GX_InitTexObj(&t->obj, out, (u16)w, (u16)h, (u8)t->fmt, GX_REPEAT, GX_REPEAT, levels ? GX_TRUE : GX_FALSE);
    }
    return 1;
}

/* src's texture in GX's form, made when it is new or its texels changed; NULL when it can't be had */
static unsigned long long pt_conv, pt_nconv, pt_apply, pt_napply, pt_bytes, pt_same;

/* a hash of the texels and mip levels: the game rewrites its sprite tiles every frame, mostly with what they held */
static __attribute__((unused)) uint32_t tex_hash(const RD_TEXTURE* src) {
    int bpp = src->format == RD_PAL4 || src->format == RD_PAL8 ? 1 : 2, k;
    uint32_t h = 2166136261u ^ (uint32_t)src->format;
    for (k = 0; k <= src->levels && k <= 10; k++) {
        const uint8_t* p = (const uint8_t*)(k == 0 ? src->texels : src->mip[k]);
        size_t n = (size_t)(src->width >> k) * (size_t)(src->height >> k) * (size_t)bpp, i;
        if (p == NULL || n == 0) {
            break;
        }
        for (i = 0; i + 4 <= n; i += 4) {
            uint32_t w;
            memcpy(&w, p + i, 4);
            h = (h ^ w) * 16777619u;
            h ^= h >> 15;
        }
        for (; i < n; i++) {
            h = (h ^ p[i]) * 16777619u;
        }
    }
    return h;
}

/* ---- small textures by content: the game reloads its sprite tiles into alternating slots every frame, and the
   loader (nl_tex.c) gives the same texels the same serial wherever they land; a converted tile is kept by its serial in
   one of these slabs, so a tile seen again in any slot needs no conversion ---- */

#define SLABS 2048
#define SLAB_HASH 4096
typedef struct {
    uint32_t serial;
    uint16_t w, h;
    uint8_t fmt, pal, ok;
    unsigned used;              /* the frame it was last drawn in */
    GXTexObj obj;
} SLAB;
static SLAB* slabs;
static uint8_t* slab_mem;
static int16_t slab_index[SLAB_HASH];  /* 1 + entry, 0 empty; open addressing on the serial */
static unsigned slab_frame = 10, slab_hand, slab_hits, slab_miss;

static int slab_find(uint32_t serial, int w, int h) {
    unsigned k = (serial * 2654435761u) & (SLAB_HASH - 1), n;
    for (n = 0; n < SLAB_HASH; n++, k = (k + 1) & (SLAB_HASH - 1)) {
        int e = slab_index[k] - 1;
        if (e < 0) {
            return -1;
        }
        if (slabs[e].ok && slabs[e].serial == serial && slabs[e].w == w && slabs[e].h == h) {
            return e;
        }
    }
    return -1;
}

static void slab_rehash(void) {
    int e;
    memset(slab_index, 0, sizeof slab_index);
    for (e = 0; e < SLABS; e++) {
        if (slabs[e].ok) {
            unsigned k = (slabs[e].serial * 2654435761u) & (SLAB_HASH - 1);
            while (slab_index[k] != 0) {
                k = (k + 1) & (SLAB_HASH - 1);
            }
            slab_index[k] = (int16_t)(e + 1);
        }
    }
}

/* t drawn from the slab holding src's serial, converted into one if none does; 0 when it can't (the pool's way then) */
static int slab_get(TEX* t, const RD_TEXTURE* src) {
    int e, tries;
    if (slabs == NULL) {
        static int tried;
        if (tried) {
            return 0;
        }
        tried = 1;
        slabs = calloc(SLABS, sizeof *slabs);
        slab_mem = host_mem2_alloc((size_t)SLABS * SLAB_BYTES + 32);
        if (slabs == NULL || slab_mem == NULL) {
            slabs = NULL;
            return 0;
        }
        slab_mem = (uint8_t*)(((uintptr_t)slab_mem + 31) & ~(uintptr_t)31);
    }
    if (src->levels != 0 || src->unpack != NULL || src->texels == NULL || src->width > 32 || src->height > 32 ||
        (src->format != RD_PAL4 && src->format != RD_PAL8)) {
        return 0;
    }
    e = slab_find(src->serial, src->width, src->height);
    if (e >= 0) {
        slab_hits++;
    } else {
        /* a slab not drawn in this frame or the last two (the GPU may still read those) */
        for (tries = 0; tries < SLABS; tries++) {
            slab_hand = (slab_hand + 1) % SLABS;
            if (!slabs[slab_hand].ok || slabs[slab_hand].used + 2 < slab_frame) {
                break;
            }
        }
        if (tries == SLABS) {
            return 0;
        }
        e = (int)slab_hand;
        {
            TEX tmp;
            int ok, was_ok = slabs[e].ok;
            memset(&tmp, 0, sizeof tmp);
            slabs[e].ok = 0;
            conv_fixed = slab_mem + (size_t)e * SLAB_BYTES;
            ok = tex_convert(&tmp, src);
            conv_fixed = NULL;
            if (was_ok || ok) {
                if (ok) {
                    slabs[e].serial = src->serial, slabs[e].w = (uint16_t)src->width, slabs[e].h = (uint16_t)src->height;
                    slabs[e].fmt = (uint8_t)tmp.fmt, slabs[e].pal = (uint8_t)tmp.pal, slabs[e].obj = tmp.obj, slabs[e].ok = 1;
                }
                slab_rehash();      /* cheap enough: misses are what's left after the hits */
            }
            if (!ok) {
                return 0;
            }
        }
        slab_miss++;
    }
    slabs[e].used = slab_frame;
    if (!t->slab && t->data != NULL) {
        tex_bytes -= t->bytes;      /* its pool texels are given up */
    }
    t->slab = e + 1;
    t->data = slab_mem + (size_t)e * SLAB_BYTES;
    t->bytes = 0;
    t->w = slabs[e].w, t->h = slabs[e].h, t->levels = 0;
    t->fmt = slabs[e].fmt, t->pal = slabs[e].pal;
    t->obj = slabs[e].obj;
    t->serial = src->serial;
    return 1;
}

static TEX* tex_get(const RD_TEXTURE* src) {
    unsigned h = (unsigned)(((uintptr_t)src >> 4) % NBUCKET);
    TEX* t;
    for (t = bucket[h]; t != NULL; t = t->next) {
        if (t->key == src) {
            break;
        }
    }
    if (t == NULL) {
        t = calloc(1, sizeof *t);
        if (t == NULL) {
            tex_failed = 1;
            return NULL;
        }
        t->key = src;
        t->next = bucket[h];
        bucket[h] = t;
    } else if (t->data != NULL && t->w == src->width && t->h == src->height) {
        if (t->serial == src->serial && (!t->slab || (slabs[t->slab - 1].ok && slabs[t->slab - 1].serial == t->serial))) {
            if (t->slab) {
                slabs[t->slab - 1].used = slab_frame;
            }
            return t;
        }
    }
    if (slab_get(t, src)) {
        return t;
    }
    if (t->slab) {      /* leaving its slab for the pool: no texels of its own */
        t->slab = 0, t->data = NULL, t->bytes = 0;
    }
    {
        u64 c0 = gettime();
        int ok = tex_convert(t, src);
        pt_conv += gettime() - c0, pt_nconv++, pt_bytes += (unsigned long long)src->width * (unsigned long long)src->height;
        if (!ok) {
            tex_failed = 1;
            t->data = NULL;
            return NULL;
        }
    }
    if (0) {
        tex_failed = 1;
        t->data = NULL;
        return NULL;
    }
    t->serial = src->serial;
    return t;
}

/* ---- palettes, as a TLUT a state loads ---- */
#define TLUT_POOL (128 * 1024)
static uint16_t* tlut_pool;
static size_t tlut_used;
static int last_pal_base = -1, last_pal_n;
static uint32_t last_pal_serial;

static void load_palette(int base, int n) {
    GXTlutObj tl;
    uint16_t* p;
    size_t bytes = (size_t)n * 2;
    int i;
    if (base == last_pal_base && n == last_pal_n && last_pal_serial == rd_palette_serial) {
        return;
    }
    if (tlut_used + bytes > TLUT_POOL) {
        GX_DrawDone();      /* the GPU has read every TLUT so far */
        tlut_used = 0;
    }
    p = (uint16_t*)((uint8_t*)tlut_pool + tlut_used);
    tlut_used += bytes;
    for (i = 0; i < n; i++) {
        p[i] = pal_5a3(rd_palette[(base + i) & 1023]);
    }
    DCFlushRange(p, bytes);
    GX_InitTlutObj(&tl, p, GX_TL_RGB5A3, (u16)n);
    GX_LoadTlut(&tl, GX_TLUT0);
    last_pal_base = base, last_pal_n = n, last_pal_serial = rd_palette_serial;
}

/* ---- state ---- */
/* the translucent list's depth pre-pass (apply_state's list): the PowerVR sorts translucent polygons a pixel at a
   time, rd_gx a triangle at a time, so two parallel layers close together (the select screen's "Recommend!" and its
   plate) drew in the wrong order where their triangles' mean depths crossed */
#define TRANS_PRE (RD_TRANS + 10)
/* Depth is 24 bits, spread over the frame's 1/w, so layers that are coplanar on the Dreamcast (a haze over a hill, a
   plate under its text) can come out either way, and flicker, once quantised. A translucent or punch-through layer
   is drawn a few steps nearer than the opaque one under it, and the depth pre-pass a few steps farther than the
   layers drawn after it, so that only layers clearly behind a solid texel are hidden. */
static int zmode;               /* 0 opaque, 1 nearer (punch-through, translucent), -1 farther (the pre-pass) */
static float zlo, zrange;
static float zbias_add;           /* zmode * zrange * ZBIAS, set with the state rather than worked out for every vertex */
extern const char* config_get(const char* key);
static float zbias_v = -1.0f;
/* of the frame's depth range; mvc2.cfg "zbias = 0" turns it off, to tell it from other causes */
#define ZBIAS (zbias_v < 0.0f ? (zbias_v = config_get("zbias") ? (float)atof(config_get("zbias")) : 2e-6f) : zbias_v)
static const u8 zfunc[8] = { GX_NEVER, GX_GREATER, GX_EQUAL, GX_GEQUAL, GX_LESS, GX_NEQUAL, GX_LEQUAL, GX_ALWAYS };
/* RD_NEVER, RD_LESS ... RD_ALWAYS on 1/w, bigger nearer, against GX's depth, smaller nearer */

static u8 src_factor(int f) {
    switch (f) {
    case RD_ZERO: return GX_BL_ZERO;
    case RD_ONE: return GX_BL_ONE;
    case RD_OTHER: return GX_BL_DSTCLR;
    case RD_INV_OTHER: return GX_BL_INVDSTCLR;
    case RD_SRC_ALPHA: return GX_BL_SRCALPHA;
    case RD_INV_SRC_ALPHA: return GX_BL_INVSRCALPHA;
    case RD_DST_ALPHA: return GX_BL_ONE;        /* no destination alpha in an RGB8 frame buffer: it is 1 */
    default: return GX_BL_ZERO;
    }
}

static u8 dst_factor(int f) {
    switch (f) {
    case RD_ZERO: return GX_BL_ZERO;
    case RD_ONE: return GX_BL_ONE;
    case RD_OTHER: return GX_BL_SRCCLR;
    case RD_INV_OTHER: return GX_BL_INVSRCCLR;
    case RD_SRC_ALPHA: return GX_BL_SRCALPHA;
    case RD_INV_SRC_ALPHA: return GX_BL_INVSRCALPHA;
    case RD_DST_ALPHA: return GX_BL_ONE;
    default: return GX_BL_ZERO;
    }
}

static void tev_in(int stage, u8 ca, u8 cb, u8 cc, u8 cd, u8 aa, u8 ab, u8 ac, u8 ad) {
    GX_SetTevColorIn((u8)stage, ca, cb, cc, cd);
    GX_SetTevColorOp((u8)stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_SetTevAlphaIn((u8)stage, aa, ab, ac, ad);
    GX_SetTevAlphaOp((u8)stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
}

/* the colour is d + (1 - c) a + c b */
static void set_tev(const RD_STATE* s, int textured) {
    u8 a_tex = s->tex_alpha ? GX_CA_TEXA : GX_CA_KONST;
    u8 c_tex = s->tex_alpha ? GX_CC_TEXA : GX_CC_ONE;
    u8 a_ras = s->use_alpha ? GX_CA_RASA : GX_CA_KONST;

    GX_SetNumChans(s->offset ? 2 : 1);
    GX_SetNumTexGens(textured ? 1 : 0);
    if (textured) {
        GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
        GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
    } else {
        GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    }
    GX_SetTevKAlphaSel(GX_TEVSTAGE0, GX_TEV_KASEL_1);
    if (!textured) {
        tev_in(0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_RASC, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, a_ras);
    } else {
        switch (s->shading) {
        case RD_DECAL:
            tev_in(0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, a_tex);
            break;
        case RD_MODULATE:
            tev_in(0, GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASC, GX_CC_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, a_tex);
            break;
        case RD_DECAL_ALPHA:
            tev_in(0, GX_CC_RASC, GX_CC_TEXC, c_tex, GX_CC_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, a_ras);
            break;
        default:
            tev_in(0, GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASC, GX_CC_ZERO, GX_CA_ZERO, a_tex, a_ras, GX_CA_ZERO);
            break;
        }
    }
    if (s->offset) {
        GX_SetTevOrder(GX_TEVSTAGE1, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR1A1);
        tev_in(1, GX_CC_RASC, GX_CC_ZERO, GX_CC_ZERO, GX_CC_CPREV, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
        GX_SetNumTevStages(2);
    } else {
        GX_SetNumTevStages(1);
    }
}

static u8 wrap_mode(int clamp, int flip) {
    return clamp ? GX_CLAMP : flip ? GX_MIRROR : GX_REPEAT;
}

static int cur_list = -1, cur_state = -1, cur_ok;
static unsigned ff_key = ~0u;       /* the fixed-function setup (TEV, depth, blend, alpha test) last sent: a new texture alone sends none of it */

/* sets the GPU up for state index st of the list; 0 when its texture can't be had, so that its triangles are skipped */
static int apply_state_(const RD_STATE* s, int list, int st);
static int apply_state(const RD_STATE* s, int list, int st) {
    u64 a0 = gettime();
    int r = apply_state_(s, list, st);
    pt_apply += gettime() - a0, pt_napply++;
    return r;
}
static int apply_state_(const RD_STATE* s, int list, int st) {
    zmode = list == RD_OPAQUE ? 0 : list == TRANS_PRE ? -1 : 1;
    zbias_add = (float)zmode * zrange * ZBIAS;
    TEX* t = NULL;
    if (list == cur_list && st == cur_state) {
        return cur_ok;
    }
    cur_list = list, cur_state = st, cur_ok = 1;
    if (list == TRANS_PRE && !(s->src == RD_SRC_ALPHA && s->dst == RD_INV_SRC_ALPHA)) {
        return cur_ok = 0;      /* an additive or other blend never hides what is behind it */
    }
    if (s->tex != NULL) {
        t = tex_get(s->tex);
        if (t == NULL) {
            return cur_ok = 0;
        }
        if (t->pal) {
            load_palette(s->palette, t->pal == 4 ? 16 : 256);
        }
        /* GX wraps (repeat/mirror) only textures whose sides are powers of two; a cell-sized sprite texture (40x72, say)
           wrapped anyway tears and repeats its pieces, so such a side is clamped */
        {
            int npot_u = (t->w & (t->w - 1)) != 0, npot_v = (t->h & (t->h - 1)) != 0;
            GX_InitTexObjWrapMode(&t->obj, wrap_mode((s->uv_mode & 2) || npot_u, s->uv_mode & 8),
                                  wrap_mode((s->uv_mode & 1) || npot_v, s->uv_mode & 4));
        }
        if (t->levels) {
            /* the TSP's D adjust, as rd_soft.c's table */
            static const float dbias[4] = { 0.0f, -4.0f, -2.0f, -1.0f };
            float bias = (s->mip_d & 15) < 4 ? dbias[s->mip_d & 15] : 0.0f;
            GX_InitTexObjLOD(&t->obj, s->bilinear ? GX_LIN_MIP_LIN : GX_NEAR_MIP_NEAR, s->bilinear ? GX_LINEAR : GX_NEAR, 0.0f,
                             (f32)t->levels, bias, GX_FALSE, GX_TRUE, GX_ANISO_1);
        } else {
            GX_InitTexObjFilterMode(&t->obj, s->bilinear ? GX_LINEAR : GX_NEAR, s->bilinear ? GX_LINEAR : GX_NEAR);
        }
        GX_LoadTexObj(&t->obj, GX_TEXMAP0);
    }
    {
        unsigned key = (unsigned)(list & 15) | (unsigned)(t != NULL) << 4 | (unsigned)(s->shading & 7) << 5 | (unsigned)(s->tex_alpha != 0) << 8 |
                       (unsigned)(s->use_alpha != 0) << 9 | (unsigned)(s->offset != 0) << 10 | (unsigned)(s->src & 15) << 11 |
                       (unsigned)(s->dst & 15) << 15 | (unsigned)(s->depth & 7) << 19 | (unsigned)(s->zwrite != 0) << 22;
        if (key == ff_key) {
            return 1;
        }
        ff_key = key;
    }
    set_tev(s, t != NULL);
    if (list == TRANS_PRE) {
        /* depth only, from the texels that are solid: a layer behind them then fails, however the triangles sort */
        GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
        GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
        GX_SetAlphaCompare(GX_GEQUAL, 248, GX_AOP_AND, GX_ALWAYS, 0);
        GX_SetZCompLoc(GX_FALSE);
        return 1;
    }
    if (list == RD_OPAQUE) {
        GX_SetZMode(GX_TRUE, zfunc[s->depth & 7], s->zwrite ? GX_TRUE : GX_FALSE);
    } else {
        /* punch-through and translucent: nearer or equal passes (1/w greater or equal), only punch-through writes */
        static int ztrans = -1;
        if (ztrans < 0) {
            const char* z = config_get("ztrans");
            ztrans = z != NULL && strcmp(z, "state") == 0;      /* mvc2.cfg "ztrans = state": the game's own depth compare and write */
        }
        if (ztrans) {
            GX_SetZMode(GX_TRUE, zfunc[s->depth & 7], s->zwrite ? GX_TRUE : GX_FALSE);
        } else {
            GX_SetZMode(GX_TRUE, GX_LEQUAL, list == RD_PUNCH ? GX_TRUE : GX_FALSE);
        }
    }
    if (list == RD_TRANS) {
        GX_SetBlendMode(GX_BM_BLEND, src_factor(s->src), dst_factor(s->dst), GX_LO_CLEAR);
    } else {
        GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    }
    if (list == RD_PUNCH) {
        GX_SetAlphaCompare(GX_GEQUAL, 128, GX_AOP_AND, GX_ALWAYS, 0);
        GX_SetZCompLoc(GX_FALSE);
    } else {
        GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
        GX_SetZCompLoc(GX_TRUE);
    }
    return 1;
}

/* ---- drawing ---- */
/* zlo, zrange: the frame's 1/w from zlo, to zlo + zrange (declared above, before apply_state) */
static int cur_proj = -1;
static Mtx44 persp, ortho;

static void set_proj(int p) {
    if (p == cur_proj) {
        return;
    }
    cur_proj = p;
    GX_LoadProjectionMtx(p ? ortho : persp, p ? GX_ORTHOGRAPHIC : GX_PERSPECTIVE);
}

static int valid_z(float z) {
    return z > 1e-12f && z < 1e12f;
}

static int sane(const RD_VTX* v) {
    return fabsf(v->x) < 1e7f && fabsf(v->y) < 1e7f && fabsf(v->u) < 1e7f && fabsf(v->v) < 1e7f;
}

/* a triangle the soft renderer would draw: some area, in front of the eye, not culled by its state */
static int tri_ok(const RD_STATE* s, const RD_TRI* t) {
    const RD_VTX *a = &t->v[0], *b = &t->v[1], *c = &t->v[2];
    double area;
    if (!valid_z(a->z) || !valid_z(b->z) || !valid_z(c->z)) {
        return 0;
    }
    /* a vertex the GPU can't take (not a number, or far off the screen) is skipped: such a triangle can lock the console up */
    if (!sane(a) || !sane(b) || !sane(c)) {
        return 0;
    }
    if (fabsf(a->x) < 2048.0f && fabsf(b->x) < 2048.0f && fabsf(c->x) < 2048.0f && fabsf(a->y) < 2048.0f && fabsf(b->y) < 2048.0f && fabsf(c->y) < 2048.0f) {
        area = (double)((b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x));      /* on screen: float is exact enough */
    } else {
        area = ((double)b->x - a->x) * ((double)c->y - a->y) - ((double)b->y - a->y) * ((double)c->x - a->x);
    }
    if (area == 0.0 || !(area == area) || (s->cull != 0 && fabs(area) < RD_CULL_VAL) || (s->cull == 2 && area < 0) ||
        (s->cull == 3 && area > 0)) {
        return 0;
    }
    return 1;
}

static int tri_flat(const RD_TRI* t) {
    return t->v[0].z == t->v[1].z && t->v[1].z == t->v[2].z;
}


static inline void send(const RD_VTX* v, int flat_z, const RD_VTX* col, int ortho_mode) {
    float nx = (v->x - 320.0f) * (1.0f / 320.0f), ny = (240.0f - v->y) * (1.0f / 240.0f);
    uint32_t b = col->base, o = col->offset;
    float vz = v->z + zbias_add;
    if (!(vz > 1e-12f)) {
        vz = v->z;
    }
    if (ortho_mode) {
        GX_Position3f32(nx, ny, zlo - vz);
    } else {
        float w = 1.0f / vz;
        GX_Position3f32(nx * w, ny * w, -w);
    }
    (void)flat_z;
    GX_Color1u32((b << 8) | (b >> 24));        /* ARGB to the GPU's RGBA */
    GX_Color1u32((o << 8) | (o >> 24));
    GX_TexCoord2f32(v->u, v->v);
}

/* the triangles tri[idx[i0..i1)] (all of one state), in order, a run at a time of those that go the same way */
extern unsigned long long rd_order_ticks[4], rd_order_groups;
static unsigned long long pt_sort, pt_cnt, pt_snd;     /* ticks in the translucent sort, the count of a run, the vertices of a run (every list) */
extern const uint8_t* rd_order_flags(void);
extern const float* rd_order_area(void);
extern const uint16_t* rd_order_states(void);
static const uint8_t* ord_flags;        /* while the sorted list is drawn: what rd_order worked out for each triangle (by its index in the list) */
static const float* ord_area;
static uint8_t ok_cache[RD_MAX_TRIS];       /* tri_ok of each triangle of the run being drawn: worked out once, not for the count and again for the vertices */

static inline int tri_ok_i(const RD_STATE* s, const RD_TRI* t, int ti) {
    if (ord_flags != NULL) {
        uint8_t f = ord_flags[ti];
        float area;
        if (f & 4) {
            return tri_ok(s, t);
        }
        if (!(f & 1)) {
            return 0;
        }
        area = ord_area[ti];
        return !((s->cull != 0 && fabsf(area) < (float)RD_CULL_VAL) || (s->cull == 2 && area < 0) || (s->cull == 3 && area > 0));
    }
    return tri_ok(s, t);
}

static inline int tri_flat_i(const RD_TRI* t, int ti) {
    return ord_flags != NULL && !(ord_flags[ti] & 4) ? (ord_flags[ti] >> 1 & 1) : tri_flat(t);
}

static void draw_run(const RD_STATE* s, const RD_TRI* tris, const int* idx, int i0, int i1) {
    int i = i0;
    while (i < i1) {
        int j = i, n = 0, mode;
        int ti = idx ? idx[i] : i;
        const RD_TRI* t = &tris[ti];
        u64 t_a = gettime(), t_b, t_c;
        if (!tri_ok_i(s, t, ti)) {
            i++;
            continue;
        }
        mode = tri_flat_i(t, ti);
        /* the run of triangles after it that are drawn and go the same way */
        while (j < i1 && n < 20000) {
            int uj = idx ? idx[j] : j;
            const RD_TRI* u = &tris[uj];
            if (j + 3 < i1) {
                const char* q = (const char*)&tris[idx ? idx[j + 3] : j + 3];
                __builtin_prefetch(q), __builtin_prefetch(q + 32), __builtin_prefetch(q + 64), __builtin_prefetch(q + 87);
            }
            int ok = tri_ok_i(s, u, uj);
            if (ok) {
                if (tri_flat_i(u, uj) != mode) {
                    break;
                }
                n++;
            }
            ok_cache[j - i0] = (uint8_t)ok;
            j++;
        }
        t_b = gettime();
        set_proj(mode);
        GX_Begin(GX_TRIANGLES, GX_VTXFMT0, (u16)(3 * n));
        for (; i < j; i++) {
            const RD_TRI* u;
            const RD_VTX* col0;
            if (!ok_cache[i - i0]) {
                continue;
            }
            if (idx != NULL && i + 3 < i1) {        /* the Wii's CPU doesn't fetch ahead by itself: the triangle a few ahead, in sorted order, is read from memory now */
                const char* q = (const char*)&tris[idx[i + 3]];
                __builtin_prefetch(q), __builtin_prefetch(q + 32), __builtin_prefetch(q + 64), __builtin_prefetch(q + 87);
            }
            u = &tris[idx ? idx[i] : i];
            col0 = s->flat ? &u->v[2] : NULL;
            send(&u->v[0], mode, col0 ? col0 : &u->v[0], mode);
            send(&u->v[1], mode, col0 ? col0 : &u->v[1], mode);
            send(&u->v[2], mode, col0 ? col0 : &u->v[2], mode);
        }
        GX_End();
        t_c = gettime();
        pt_cnt += t_b - t_a, pt_snd += t_c - t_b;
    }
}

/* a list in the order it was sent: a run at a time of triangles in one state */
static void draw_list_plain(int list) {
    const RD_TRI* tris = rd_frame->tris[list];
    int n = rd_frame->ntris[list], i = 0;
    while (i < n) {
        int j = i + 1, st = tris[i].state;
        while (j < n && tris[j].state == st) {
            j++;
        }
        if (st < rd_frame->nstates && apply_state(&rd_frame->states[st], list, st)) {
            draw_run(&rd_frame->states[st], tris, NULL, i, j);
        }
        i = j;
    }
}


/* diagnostic (remove when the Cyclops beam is sorted): triangles the draw skips for their numbers, not their state, and the
   frame's largest translucent/opaque sprite quads, so that a beam with pieces missing can be told from one that is not sent */
static void __attribute__((unused)) diag_frame(void) {
    static unsigned lines;
    int l, i, rej[4] = { 0, 0, 0, 0 }, shown = 0, big = 0;
    if (lines > 160) {
        return;
    }
    for (l = 0; l < RD_LISTS; l++) {
        const RD_TRI* t = rd_frame->tris[l];
        int n = rd_frame->ntris[l];
        for (i = 0; i < n; i++) {
            const RD_VTX *a = &t[i].v[0], *b = &t[i].v[1], *c = &t[i].v[2];
            float x0 = fminf(a->x, fminf(b->x, c->x)), x1 = fmaxf(a->x, fmaxf(b->x, c->x));
            float y0 = fminf(a->y, fminf(b->y, c->y)), y1 = fmaxf(a->y, fmaxf(b->y, c->y));
            int why = !valid_z(a->z) || !valid_z(b->z) || !valid_z(c->z) ? 1 : !sane(a) || !sane(b) || !sane(c) ? 2 : 0;
            if (x1 - x0 > 400.0f && y1 - y0 > 150.0f && l != RD_OPAQUE) {
                big++;
            }
            if (why) {
                rej[why]++;
                if (shown < 3 && lines++ < 160) {
                    shown++;
                    host_log("diag: list %d tri %d dropped (%s): (%.0f,%.0f z %g) (%.0f,%.0f z %g) (%.0f,%.0f z %g) state %d", l, i,
                             why == 1 ? "z" : "far", a->x, a->y, a->z, b->x, b->y, b->z, c->x, c->y, c->z, t[i].state);
                }
            }
        }
    }
    if ((rej[1] || rej[2] || big > 6) && lines++ < 160) {
        host_log("diag: frame has %d tris dropped for z, %d for range, %d big non-opaque (trans %d tris)", rej[1], rej[2], big,
                 rd_frame->ntris[RD_TRANS]);
    }
}


/* a triangle whose corners the near plane threw far off the screen (the rank tunnel's walls) is cut to the screen's
   edges here, as the PowerVR's guard band does, its pieces going in its place and after the list's last triangle */
#define CLIP_LO (-64.0f)
#define CLIP_HX (704.0f)
#define CLIP_HY (544.0f)

/* corners as doubles: a float's steps at 1e8 are a few pixels, enough to throw a cut edge across the screen */
typedef struct {
    double x, y, z, u, v;
    RD_VTX src;
} CV;

static CV to_cv(const RD_VTX* v) {
    CV c;
    c.x = v->x, c.y = v->y, c.z = v->z, c.u = v->u, c.v = v->v;
    c.src = *v;
    return c;
}

static CV lerp_cv(const CV* a, const CV* b, double t) {
    CV o;
    int k;
    o.z = a->z + (b->z - a->z) * t;
    o.x = a->x + (b->x - a->x) * t;
    o.y = a->y + (b->y - a->y) * t;
    /* u and v over w are what runs straight across the screen */
    o.u = (a->u * a->z + (b->u * b->z - a->u * a->z) * t) / o.z;
    o.v = (a->v * a->z + (b->v * b->z - a->v * a->z) * t) / o.z;
    o.src.base = o.src.offset = 0;
    for (k = 0; k < 32; k += 8) {
        int ca = (int)(a->src.base >> k & 255), cb = (int)(b->src.base >> k & 255);
        int oa = (int)(a->src.offset >> k & 255), ob = (int)(b->src.offset >> k & 255);
        o.src.base |= (uint32_t)(ca + (int)((double)(cb - ca) * t + 0.5)) << k;
        o.src.offset |= (uint32_t)(oa + (int)((double)(ob - oa) * t + 0.5)) << k;
    }
    return o;
}

static int clip_edge(const CV* in, int n, CV* out, int axis, double lim, int keep_less) {
    int i, m = 0;
    for (i = 0; i < n; i++) {
        const CV *p = &in[i], *q = &in[(i + 1) % n];
        double dp = (axis ? p->y : p->x) - lim, dq = (axis ? q->y : q->x) - lim;
        int ip = keep_less ? dp <= 0.0 : dp >= 0.0, iq = keep_less ? dq <= 0.0 : dq >= 0.0;
        if (ip) {
            out[m++] = *p;
        }
        if (ip != iq) {
            out[m++] = lerp_cv(p, q, dp / (dp - dq));
        }
    }
    return m;
}

static RD_VTX from_cv(const CV* c) {
    RD_VTX o = c->src;
    o.x = (float)c->x, o.y = (float)c->y, o.z = (float)c->z, o.u = (float)c->u, o.v = (float)c->v;
    return o;
}

static inline void zr_add(const RD_VTX* v, float* lo, float* hi) {
    int k;
    for (k = 0; k < 3; k++) {
        float z = v[k].z;
        if (valid_z(z)) {
            *lo = z < *lo ? z : *lo;
            *hi = z > *hi ? z : *hi;
        }
    }
}

/* cuts the far-thrown triangles to the screen and, in the same pass over the lists, takes the frame's 1/w range from what is left */
static void clip_far_tris(float* zlo_out, float* zhi_out) {
    int l;
    for (l = 0; l < RD_LISTS; l++) {
        RD_TRI* t = rd_frame->tris[l];
        int n = rd_frame->ntris[l], i, cap = RD_MAX_TRIS, total = n;
        for (i = 0; i < n; i++) {
            CV a[10], b[10];
            int m = 3, k, c;
            const RD_TRI* sp = &t[i];
            __builtin_prefetch((const char*)&t[i + 3]), __builtin_prefetch((const char*)&t[i + 3] + 32), __builtin_prefetch((const char*)&t[i + 3] + 64), __builtin_prefetch((const char*)&t[i + 3] + 87);     /* the Wii's CPU doesn't fetch ahead by itself */
            RD_TRI src;
            /* the common case first, cheaply: this runs over every triangle of every frame */
            if (fabsf(sp->v[0].x) < 1e5f && fabsf(sp->v[1].x) < 1e5f && fabsf(sp->v[2].x) < 1e5f && fabsf(sp->v[0].y) < 1e5f &&
                fabsf(sp->v[1].y) < 1e5f && fabsf(sp->v[2].y) < 1e5f) {
                zr_add(sp->v, zlo_out, zhi_out);
                continue;
            }
            src = *sp;
            for (k = 0; k < 3; k++) {
                const RD_VTX* v = &src.v[k];
                if (!valid_z(v->z) || !(fabsf(v->x) < 1e9f && fabsf(v->y) < 1e9f && fabsf(v->u) < 1e9f && fabsf(v->v) < 1e9f)) {
                    break;
                }
            }
            if (k < 3) {
                zr_add(src.v, zlo_out, zhi_out);
                continue;
            }
            a[0] = to_cv(&src.v[0]), a[1] = to_cv(&src.v[1]), a[2] = to_cv(&src.v[2]);
            m = clip_edge(a, m, b, 0, CLIP_LO, 0);
            m = m ? clip_edge(b, m, a, 0, CLIP_HX, 1) : 0;
            m = m ? clip_edge(a, m, b, 1, CLIP_LO, 0) : 0;
            m = m ? clip_edge(b, m, a, 1, CLIP_HY, 1) : 0;
            if (m < 3) {
                t[i].v[2] = t[i].v[1] = t[i].v[0];      /* no area: not drawn */
                continue;
            }
            for (c = 0; c + 2 < m; c++) {
                RD_TRI* d;
                if (c == 0) {
                    d = &t[i];
                } else if (total < cap) {
                    d = &t[total++];
                    *d = src;
                } else {
                    break;
                }
                d->v[0] = from_cv(&a[0]), d->v[1] = from_cv(&a[c + 1]), d->v[2] = from_cv(&a[c + 2]);
                d->share = 0;
                d->stays = 0;
                zr_add(d->v, zlo_out, zhi_out);
            }
        }
        rd_frame->ntris[l] = total;
    }
}


/* mvc2.cfg "diag = z": for a wide translucent beam, its depth and state beside the depths of what it overlaps (Iron Man's
   Proton Cannon is meant to be in front of him) */
static void diag_beam(void) {
    static int on = -1, lines;
    int l, i, j, shown = 0;
    if (on < 0) {
        const char* d = config_get("diag");
        on = d != NULL && strcmp(d, "z") == 0;
    }
    if (!on || lines > 120) {
        return;
    }
    for (l = RD_PUNCH; l < RD_LISTS && shown < 3; l++) {
        const RD_TRI* t = rd_frame->tris[l];
        for (i = 0; i < rd_frame->ntris[l] && shown < 3; i++) {
            const RD_VTX *a = &t[i].v[0], *b = &t[i].v[1], *c = &t[i].v[2];
            float x0 = fminf(a->x, fminf(b->x, c->x)), x1 = fmaxf(a->x, fmaxf(b->x, c->x));
            float y0 = fminf(a->y, fminf(b->y, c->y)), y1 = fmaxf(a->y, fmaxf(b->y, c->y));
            const RD_STATE* st;
            int n = 0;
            float zmin = 1e30f, zmax = 0.0f;
            if (x1 - x0 < 450.0f || t[i].state >= rd_frame->nstates) {
                continue;
            }
            st = &rd_frame->states[t[i].state];
            for (j = 0; j < rd_frame->ntris[RD_OPAQUE]; j++) {
                const RD_TRI* o = &rd_frame->tris[RD_OPAQUE][j];
                float ox0 = fminf(o->v[0].x, fminf(o->v[1].x, o->v[2].x)), ox1 = fmaxf(o->v[0].x, fmaxf(o->v[1].x, o->v[2].x));
                float oy0 = fminf(o->v[0].y, fminf(o->v[1].y, o->v[2].y)), oy1 = fmaxf(o->v[0].y, fmaxf(o->v[1].y, o->v[2].y));
                float oz = (o->v[0].z + o->v[1].z + o->v[2].z) * (1.0f / 3.0f);
                if (ox1 > x0 && ox0 < x1 && oy1 > y0 && oy0 < y1 && ox1 - ox0 < 300.0f) {
                    n++;
                    zmin = fminf(zmin, oz);
                    zmax = fmaxf(zmax, oz);
                }
            }
            host_log("diag z: list %d tri %d wide %.0fx%.0f z %g %g %g depth %d zwrite %d src %d dst %d; %d opaque tris under it z %g..%g",
                     l, i, x1 - x0, y1 - y0, a->z, b->z, c->z, st->depth, st->zwrite, st->src, st->dst, n, zmin, zmax);
            shown++;
            lines++;
        }
    }
}

/* ---- model groups: where each translucent model group's triangles lie in the translucent list (nl_obj.c's draw, patch 0066) ---- */
#define MAX_GROUPS 1024
static int grp_start[MAX_GROUPS], grp_end[MAX_GROUPS], ngroups, grp_open = -1;

void rd_gx_group(int on) {
    int n = rd_frame->ntris[RD_TRANS];
    if (on) {
        if (ngroups > 0 && n < grp_end[ngroups - 1]) {
            ngroups = 0;                    /* the list was emptied: a new frame */
        }
        grp_open = ngroups < MAX_GROUPS ? ngroups : -1;
        if (grp_open >= 0) {
            grp_start[grp_open] = n;
        }
    } else if (grp_open >= 0) {
        grp_end[grp_open] = n;
        if (n > grp_start[grp_open]) {
            ngroups = grp_open + 1;
        }
        grp_open = -1;
    }
}

/* the frame is over: its groups with it */
void rd_gx_frame_done(void) {
    slab_frame++;
    ngroups = 0;
    grp_open = -1;
}

/* a frame's translucent triangles, their states and groups, as a file to study the sort offline (big-endian):
   "TRD1", ntris, nstates, ngroups; each state 24 bytes; each triangle state, group (65535: none), 3 x (x y z u v floats,
   base and offset); each group's first and one past its last triangle */
static void put32(uint8_t* o, uint32_t v) { o[0] = (uint8_t)(v >> 24), o[1] = (uint8_t)(v >> 16), o[2] = (uint8_t)(v >> 8), o[3] = (uint8_t)v; }
static void putf(uint8_t* o, float f) { uint32_t v; memcpy(&v, &f, 4); put32(o, v); }

int rd_gx_dump_trans(const char* path) {
    FILE* f = fopen(path, "wb");
    int n = rd_frame->ntris[RD_TRANS], i, g, k;
    uint8_t b[88];
    if (f == NULL) {
        return 0;
    }
    memcpy(b, "TRD1", 4);
    put32(b + 4, (uint32_t)n), put32(b + 8, (uint32_t)rd_frame->nstates), put32(b + 12, (uint32_t)ngroups);
    fwrite(b, 1, 16, f);
    for (i = 0; i < rd_frame->nstates; i++) {
        const RD_STATE* s = &rd_frame->states[i];
        memset(b, 0, 24);
        b[0] = s->depth, b[1] = s->zwrite, b[2] = s->src, b[3] = s->dst, b[4] = s->shading, b[5] = s->use_alpha, b[6] = s->tex_alpha;
        b[7] = s->cull, b[8] = s->flat, b[9] = s->origin, b[10] = s->bilinear, b[11] = s->offset;
        if (s->tex != NULL) {
            b[12] = (uint8_t)(s->tex->width >> 8), b[13] = (uint8_t)s->tex->width, b[14] = (uint8_t)(s->tex->height >> 8);
            b[15] = (uint8_t)s->tex->height, b[16] = (uint8_t)s->tex->format;
        }
        b[18] = (uint8_t)(s->palette >> 8), b[19] = (uint8_t)s->palette;
        fwrite(b, 1, 24, f);
    }
    for (i = 0; i < n; i++) {
        const RD_TRI* t = &rd_frame->tris[RD_TRANS][i];
        int grp = 65535;
        for (g = 0; g < ngroups; g++) {
            if (i >= grp_start[g] && i < grp_end[g]) {
                grp = g;
                break;
            }
        }
        b[0] = (uint8_t)(t->state >> 8), b[1] = (uint8_t)t->state, b[2] = (uint8_t)(grp >> 8), b[3] = (uint8_t)grp;
        for (k = 0; k < 3; k++) {
            uint8_t* o = b + 4 + k * 28;
            putf(o, t->v[k].x), putf(o + 4, t->v[k].y), putf(o + 8, t->v[k].z), putf(o + 12, t->v[k].u), putf(o + 16, t->v[k].v);
            put32(o + 20, t->v[k].base), put32(o + 24, t->v[k].offset);
        }
        fwrite(b, 1, 88, f);
    }
    for (g = 0; g < ngroups; g++) {
        put32(b, (uint32_t)grp_start[g]), put32(b + 4, (uint32_t)grp_end[g]);
        fwrite(b, 1, 8, f);
    }
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    return 1;
}

/* the translucent list, far to near as the PowerVR2's per-pixel sort would have it (rd_order.c), layers in one plane in the order sent */
extern int rd_order_trans(const RD_TRI* tris, int n, const int* gs, const int* ge, int ng, int* order, const RD_STATE* states, int nstates);
static int* order_buf;

static void draw_list_sorted(int list) {
    const RD_TRI* tris = rd_frame->tris[list];
    int n = rd_frame->ntris[list], i, j, st;
    if (n == 0) {
        return;
    }
    if (order_buf == NULL) {
        order_buf = (int*)malloc(sizeof(int) * RD_MAX_TRIS);
    }
    {
        u64 t0 = gettime();
        int ok = order_buf != NULL && rd_order_trans(tris, n, grp_start, grp_end, list == RD_TRANS ? ngroups : 0, order_buf, rd_frame->states, rd_frame->nstates);
        pt_sort += gettime() - t0;
        if (!ok) {
            draw_list_plain(list);
            return;
        }
    }
    ord_flags = rd_order_flags(), ord_area = rd_order_area();
    {
        const uint16_t* os = rd_order_states();
        i = 0;
        while (i < n) {
            j = i + 1;
            st = os[i];
            while (j < n && os[j] == st) {
                j++;
            }
            if (st < rd_frame->nstates && apply_state(&rd_frame->states[st], list, st)) {
                draw_run(&rd_frame->states[st], tris, order_buf, i, j);
            }
            i = j;
        }
    }
    ord_flags = NULL, ord_area = NULL;
}

/* the background plane: three corners (top left, top right, bottom left), the fourth by their plane */
static void draw_background(void) {
    const RD_VTX* b = rd_frame->background;
    uint32_t c[4];
    float x[4], y[4];
    int i, k;
    x[0] = b[0].x, y[0] = b[0].y, c[0] = b[0].base;
    x[1] = b[1].x, y[1] = b[1].y, c[1] = b[1].base;
    x[2] = b[2].x, y[2] = b[2].y, c[2] = b[2].base;
    x[3] = b[1].x + b[2].x - b[0].x;
    y[3] = b[1].y + b[2].y - b[0].y;
    {
        /* the fourth corner's colour: the plane's, each channel, clamped */
        for (k = 0; k < 4; k++) {
            int sh = 24 - 8 * k;
            int v = (int)(c[1] >> sh & 255) + (int)(c[2] >> sh & 255) - (int)(c[0] >> sh & 255);
            v = v < 0 ? 0 : v > 255 ? 255 : v;
            c[3] = (c[3] & ~(0xFFu << sh)) | (uint32_t)v << sh;
        }
    }
    GX_SetNumChans(1);
    GX_SetNumTexGens(0);
    GX_SetNumTevStages(1);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    tev_in(0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_RASC, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_RASA);
    GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    set_proj(1);
    GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
    {
        static const int order[4] = { 0, 1, 3, 2 };
        for (i = 0; i < 4; i++) {
            int q = order[i];
            uint32_t cc = c[q];
            GX_Position3f32((x[q] - 320.0f) * (1.0f / 320.0f), (240.0f - y[q]) * (1.0f / 240.0f), 0.0f);
            GX_Color4u8((u8)(cc >> 16), (u8)(cc >> 8), (u8)cc, 255);
            GX_Color4u8(0, 0, 0, 0);
            GX_TexCoord2f32(0.0f, 0.0f);
        }
    }
    GX_End();
    cur_list = -1;
    ff_key = ~0u;
}

void rd_gx_init(GXRModeObj* rm) {
    static const u8 sharp[7] = { 0, 0, 21, 22, 21, 0, 0 };
    u8 vf[7];
    Mtx pm;
    f32 yscale;
    u32 xfbh;

    if (inited) {
        return;
    }
    mode = rm;
    gp_fifo = memalign(32, FIFO_SIZE);
    memset(gp_fifo, 0, FIFO_SIZE);
    GX_Init(gp_fifo, FIFO_SIZE);
    GX_SetCopyClear((GXColor){ 0, 0, 0, 255 }, 0x00FFFFFF);
    GX_SetViewport(0, 0, rm->fbWidth, rm->efbHeight, 0, 1);
    yscale = GX_GetYScaleFactor(rm->efbHeight, rm->xfbHeight);
    xfbh = GX_SetDispCopyYScale(yscale);
    GX_SetScissor(0, 0, rm->fbWidth, rm->efbHeight);
    GX_SetDispCopySrc(0, 0, rm->fbWidth, rm->efbHeight);
    GX_SetDispCopyDst(rm->fbWidth, (u16)xfbh);
    memcpy(vf, sharp, 7);
    GX_SetCopyFilter(GX_FALSE, rm->sample_pattern, GX_FALSE, vf);
    GX_SetFieldMode(rm->field_rendering, rm->viHeight == 2 * rm->xfbHeight ? GX_ENABLE : GX_DISABLE);
    GX_SetPixelFmt(GX_PF_RGB8_Z24, GX_ZC_LINEAR);
    GX_SetCullMode(GX_CULL_NONE);
    GX_SetDispCopyGamma(GX_GM_1_0);
    GX_SetColorUpdate(GX_TRUE);
    GX_SetAlphaUpdate(GX_FALSE);

    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_CLR1, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR1, GX_CLR_RGBA, GX_RGBA8, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
    /* vertex colours straight through, on both channels */
    GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_VTX, GX_SRC_VTX, 0, GX_DF_NONE, GX_AF_NONE);
    GX_SetChanCtrl(GX_COLOR1A1, GX_DISABLE, GX_SRC_VTX, GX_SRC_VTX, 0, GX_DF_NONE, GX_AF_NONE);
    guMtxIdentity(pm);
    GX_LoadPosMtxImm(pm, GX_PNMTX0);
    GX_SetCurrentMtx(GX_PNMTX0);

    tlut_pool = memalign(32, TLUT_POOL);
    inited = 1;
    host_log("rd_gx: GX ready, %dx%d (efb %d), fifo %d KB", rm->fbWidth, rm->xfbHeight, rm->efbHeight, FIFO_SIZE / 1024);
}

static void gx_wait_public(void);

/* ---- a snapshot: the frame's EFB copied by the GPU into an RGBA8 texture before the display copy ---- */
static uint8_t* cap_buf;
static int cap_req, cap_ready, cap_w, cap_h;

void rd_gx_capture(void) {
    cap_req = 1;
}

/* once the GPU is done with the frame asked for: its pixels as 0xRRGGBB words, w by h, into out (NULL: none) */
int rd_gx_captured(uint32_t* out, int* w, int* h) {
    int x, y;
    if (!cap_ready) {
        return 0;
    }
    gx_wait_public();
    cap_ready = 0;
    DCInvalidateRange(cap_buf, (u32)cap_w * cap_h * 4);
    for (y = 0; y < cap_h; y++) {
        for (x = 0; x < cap_w; x++) {
            const uint8_t* blk = cap_buf + ((size_t)(y >> 2) * (cap_w >> 2) + (x >> 2)) * 64;
            int i = ((y & 3) << 2 | (x & 3)) * 2;
            out[y * cap_w + x] = (uint32_t)blk[i + 1] << 16 | (uint32_t)blk[32 + i] << 8 | blk[32 + i + 1];
        }
    }
    *w = cap_w, *h = cap_h;
    return 1;
}

/* ---- the frames in flight: drawn by the GPU while the game makes the next, shown at the retrace after ---- */
static void* volatile gx_shown;     /* on screen, or set to be at the next retrace */
static void* volatile gx_ready;     /* finished by the GPU: put on screen at the next retrace */
static void* gx_drawing;            /* the frame buffer the GPU is drawing */
static volatile int gx_final;       /* the next draw-done is the frame's last (not a TLUT wait's) */
static int gx_pending, gx_hooked;

static void gx_done_cb(void) {
    if (gx_final) {
        gx_final = 0;
        gx_ready = gx_drawing;
    }
}

static void gx_retrace_cb(u32 count) {
    (void)count;
    if (gx_ready != NULL) {
        VIDEO_SetNextFramebuffer(gx_ready);
        VIDEO_Flush();
        gx_shown = gx_ready;
        gx_ready = NULL;
    }
}

static unsigned long long pt_gxwait;     /* us the CPU stood waiting for the GPU at a frame's start: the GPU is the slower of the two when this is large */

static void gx_wait(void) {
    if (gx_pending) {
        unsigned long long t0 = gettime();
        GX_WaitDrawDone();
        pt_gxwait += ticks_to_microsecs(gettime() - t0);
        gx_pending = 0;
    }
}

static void gx_wait_public(void) {
    gx_wait();
}

/* the GPU done with the frame just sent: its frame buffer (NULL before the first) */
void* rd_gx_finish(void) {
    gx_wait();
    return gx_drawing;
}

void rd_gx_stop(void* xfb) {
    gx_wait();
    if (gx_hooked) {
        VIDEO_SetPreRetraceCallback(NULL);
        GX_SetDrawDoneCallback(NULL);
        gx_hooked = 0;
    }
    gx_ready = NULL;
    VIDEO_SetNextFramebuffer(xfb);
    VIDEO_Flush();
    gx_shown = xfb;
}

/* where a frame's drawing time goes: averages over 600 frames, logged as "rd_gx time" */
static unsigned long long pt_sum[6];
static unsigned long long pt_tris[3];
static int pt_n;
static unsigned long long pt_last;
static void pt_mark(int slot) {
    unsigned long long now = ticks_to_microsecs(gettime());
    if (slot >= 0) {
        pt_sum[slot] += now - pt_last;
    }
    pt_last = now;
}

void rd_gx_present(void** xfbs, int nxfb) {
    void* xfb = NULL;
    int l, i;
    float lo = 1e30f, hi = 0.0f, range;
    unsigned tris = 0;

    if (!inited || tlut_pool == NULL) {
        return;
    }
    /* the last frame's GPU work done: its textures, TLUTs and frame buffer free to be used again */
    gx_wait();
    tlut_used = 0;
    if (!gx_hooked) {
        gx_shown = xfbs[0];
        GX_SetDrawDoneCallback(gx_done_cb);
        VIDEO_SetPreRetraceCallback(gx_retrace_cb);
        gx_hooked = 1;
    }
    for (i = 0; i < nxfb; i++) {
        if (xfbs[i] != gx_shown && xfbs[i] != gx_ready) {
            xfb = xfbs[i];
            break;
        }
    }
    if (xfb == NULL) {
        return;                 /* never with three: at most two are taken */
    }
    tex_midflush_done = 0;
    if (tex_failed) {
        tex_flush_all();
        tex_failed = 0;
    }
    pt_mark(-1);
    clip_far_tris(&lo, &hi);
    pt_mark(0);
    diag_beam();
    /* the frame's 1/w, so that depth can be spread over it (lo and hi came with the clip) */
    for (l = 0; l < RD_LISTS; l++) {
        tris += (unsigned)rd_frame->ntris[l];
    }
    if (lo > hi) {
        lo = 0.5f, hi = 1.0f;
    }
    range = hi - lo;
    if (range < lo * 1e-4f + 1e-9f) {
        range = lo * 1e-4f + 1e-9f;
    }
    /* a margin so that the nearest and farthest are inside the depth range, not on its edges */
    zlo = lo - range * 0.002f;
    zrange = range * 1.004f;
    {   /* diagnostic: a frame whose depth range is very wide (a polygon cut at the near plane) leaves the rest few depth steps */
        static unsigned wide;
        if (hi > lo * 300.0f && wide++ < 40) {
            host_log("diag: frame 1/w from %g to %g (x%.0f), %d trans tris", (double)lo, (double)hi, (double)(hi / lo),
                     rd_frame->ntris[RD_TRANS]);
        }
    }
    memset(persp, 0, sizeof persp);
    memset(ortho, 0, sizeof ortho);
    persp[0][0] = 1.0f;
    persp[1][1] = 1.0f;
    persp[2][2] = -zlo / zrange;
    persp[2][3] = -1.0f / zrange;
    persp[3][2] = -1.0f;
    ortho[0][0] = 1.0f;
    ortho[1][1] = 1.0f;
    ortho[2][2] = 1.0f / zrange;
    ortho[3][3] = 1.0f;
    cur_proj = -1;
    cur_list = cur_state = -1;
    ff_key = ~0u;
    last_pal_base = -1;

    GX_InvVtxCache();
    GX_InvalidateTexAll();
    GX_SetCullMode(GX_CULL_NONE);
    GX_SetColorUpdate(GX_TRUE);
    GX_SetAlphaUpdate(GX_FALSE);
    pt_mark(1);
    draw_background();
    draw_list_plain(RD_OPAQUE);
    draw_list_plain(RD_PUNCH);
    pt_mark(2);
#if 0   /* the pre-pass made layers at one depth come out by the last bits of their depth: off (see NOTES.md) */
    {   /* the translucent list's solid texels, depth only (see TRANS_PRE) */
        const RD_TRI* tris = rd_frame->tris[RD_TRANS];
        int n = rd_frame->ntris[RD_TRANS], i0 = 0;
        GX_SetColorUpdate(GX_FALSE);
        while (i0 < n) {
            int j0 = i0 + 1, st = tris[i0].state;
            while (j0 < n && tris[j0].state == st) {
                j0++;
            }
            if (st < rd_frame->nstates && apply_state(&rd_frame->states[st], TRANS_PRE, st)) {
                draw_run(&rd_frame->states[st], tris, NULL, i0, j0);
            }
            i0 = j0;
        }
        GX_SetColorUpdate(GX_TRUE);
        cur_list = cur_state = -1;
        ff_key = ~0u;
    }
#endif
    draw_list_sorted(RD_TRANS);
    pt_mark(3);
    pt_tris[0] += (unsigned)rd_frame->ntris[RD_OPAQUE], pt_tris[1] += (unsigned)rd_frame->ntris[RD_PUNCH], pt_tris[2] += (unsigned)rd_frame->ntris[RD_TRANS];
    if (++pt_n == 600) {
        host_log("rd_gx split (us a frame): translucent sort %llu, counting runs %llu, sending vertices %llu (counting+sending: every list)",
                 (unsigned long long)ticks_to_microsecs(pt_sort) / 600, (unsigned long long)ticks_to_microsecs(pt_cnt) / 600, (unsigned long long)ticks_to_microsecs(pt_snd) / 600);
        host_log("rd_gx sort parts (us a frame): keys+facts %llu, groups %llu (%llu a frame), radix %llu",
                 (unsigned long long)ticks_to_microsecs(rd_order_ticks[0]) / 600, (unsigned long long)ticks_to_microsecs(rd_order_ticks[1]) / 600,
                 rd_order_groups / 600, (unsigned long long)ticks_to_microsecs(rd_order_ticks[2]) / 600);
        rd_order_ticks[0] = rd_order_ticks[1] = rd_order_ticks[2] = 0, rd_order_groups = 0;
        host_log("rd_gx states (a frame): %llu applied in %llu us; %llu textures converted (%llu texels) in %llu us; tile slabs: %u found, %u made",
                 pt_napply / 600, (unsigned long long)ticks_to_microsecs(pt_apply) / 600, pt_nconv / 600, pt_bytes / 600,
                 (unsigned long long)ticks_to_microsecs(pt_conv) / 600, slab_hits / 600, slab_miss / 600);
        slab_hits = slab_miss = 0;
        pt_apply = pt_napply = pt_conv = pt_nconv = pt_bytes = pt_same = 0;
        pt_sort = pt_cnt = pt_snd = 0;
        host_log("rd_gx time (us a frame): clip %llu, depth range+setup %llu, opaque+punch %llu, translucent %llu, waiting for the GPU %llu | tris a frame: opaque %llu punch %llu trans %llu",
                 pt_sum[0] / 600, pt_sum[1] / 600, pt_sum[2] / 600, pt_sum[3] / 600, pt_gxwait / 600, pt_tris[0] / 600, pt_tris[1] / 600, pt_tris[2] / 600);
        memset(pt_sum, 0, sizeof pt_sum), memset(pt_tris, 0, sizeof pt_tris), pt_n = 0, pt_gxwait = 0;
    }

    /* the copy clears the colour and depth: both must be writable */
    GX_SetZMode(GX_TRUE, GX_ALWAYS, GX_TRUE);
    GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    GX_SetColorUpdate(GX_TRUE);
    if (cap_req) {
        extern void* host_mem2_alloc(size_t bytes);
        cap_req = 0;
        cap_w = mode->fbWidth, cap_h = mode->efbHeight;
        if (cap_buf == NULL) {
            void* m = host_mem2_alloc(640u * 528u * 4u + 32);
            cap_buf = m ? (uint8_t*)(((uintptr_t)m + 31) & ~(uintptr_t)31) : NULL;
        }
        if (cap_buf != NULL) {
            GX_SetTexCopySrc(0, 0, (u16)cap_w, (u16)cap_h);
            GX_SetTexCopyDst((u16)cap_w, (u16)cap_h, GX_TF_RGBA8, GX_FALSE);
            GX_CopyTex(cap_buf, GX_FALSE);
            GX_PixModeSync();
            cap_ready = 1;
        }
    }
    GX_CopyDisp(xfb, GX_TRUE);
    gx_drawing = xfb;
    gx_final = 1;
    GX_SetDrawDone();           /* not waited for here: at the next frame's start */
    gx_pending = 1;
    (void)tris;
}
