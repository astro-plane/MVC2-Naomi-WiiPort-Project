/*
 * start_wii.c  The Wii's side of what upstream's front ends supply: the memory map for the game's RAM, which game to
 * run (the Dreamcast's only), settings, saves, and the allocation hooks. AGPL-3.0, like the rest of the project.
 */

#include <dirent.h>
#include <fcntl.h>
#include <gccore.h>
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

/* mvc2.cfg's fightloop: seconds per attract fight, 0 for the game's own attract (patch 0045, s_play.c) */
int wii_fightloop;
int wii_holdtitle;
#include <string.h>
#include <sys/stat.h>

#include "naomi_host.h"
#include "rd.h"
#include "wii_front.h"

/* ---- the game's RAM at its own address: MEM2's first MVC2_RAM_SIZE bytes through a spare data BAT ---- */
/* (checked in Dolphin by tests/probe_bat: DBAT7 was free, and the words at both ends read back) */
int naomi_map_ram(void) {
    unsigned size = NAOMI_RAM_SIZE;
    unsigned bl = (size >> 17) - 1;                  /* 128 KB units */
    unsigned u = (unsigned)NAOMI_RAM_BASE | (bl << 2) | 3;
    unsigned l = 0x10000000u | 0x02 | 0x10;          /* MEM2's start, read/write, coherent */
    volatile unsigned* a = (volatile unsigned*)(uintptr_t)NAOMI_RAM_BASE;
    __asm__ volatile("mtspr 575,%0\n mtspr 574,%1\n isync\n sync" : : "r"(l), "r"(u));
    /* MEM2 below this is the game's: libogc must not hand it out */
    /* the program only ever writes the first 16 MB (the log's check of the rest found no word ever written); it
       reads past that, so the window stays 32 MB, but libogc's memory starts at 16 MB: what is read there is
       ours, not zeros */
    SYS_SetArena2Lo((void*)(0x90000000u + 0x01000000u));
    a[0] = 0x12345678;
    a[(size / 4) - 1] = 0xCAFEF00D;
    if (a[0] != 0x12345678 || a[(size / 4) - 1] != 0xCAFEF00D) {
        return 0;
    }
    memset((void*)a, 0, size);
    return 1;
}

/* ---- allocation: libogc's heap (MEM1), then MEM2 above the game's RAM, which is never given back ---- */
/* MEM2 blocks carry a 32-byte header with their size; free() (wrapped) puts them on a list that later asks reuse */
typedef struct M2 {
    size_t size;                /* the block's bytes after the header */
    struct M2* next;            /* in the free list */
    uint32_t pad[6];
} M2;
static M2* m2_free_list;
static uintptr_t m2_lo, m2_hi;  /* the range the bump has handed out of */

static void* mem2_alloc(size_t bytes) {
    size_t n = (bytes + 31) & ~(size_t)31;
    M2 **pp, *b;
    uintptr_t lo;
    {
        /* the smallest freed block that fits; a big remainder is split off and stays free */
        M2 **best = NULL;
        for (pp = &m2_free_list; (b = *pp) != NULL; pp = &b->next) {
            if (b->size >= n && (best == NULL || b->size < (*best)->size)) {
                best = pp;
            }
        }
        if (best != NULL) {
            b = *best;
            *best = b->next;
            b->pad[0] = 0x55534544;         /* "USED" */
            if (b->size >= n + sizeof(M2) + 4096) {
                M2* r = (M2*)((uint8_t*)(b + 1) + n);
                r->size = b->size - n - sizeof(M2);
                r->pad[0] = 0x46524545;     /* "FREE" */
                r->next = *best;            /* the list stays in address order: r takes b's place */
                *best = r;
                b->size = n;
            }
            return (void*)(b + 1);
        }
    }
    lo = ((uintptr_t)SYS_GetArena2Lo() + 31) & ~(uintptr_t)31;
    if (lo > (uintptr_t)SYS_GetArena2Hi() || n + sizeof(M2) > (uintptr_t)SYS_GetArena2Hi() - lo) {   /* not lo + n: that wraps */
        return NULL;
    }
    SYS_SetArena2Lo((void*)(lo + sizeof(M2) + n));
    if (m2_lo == 0 || lo < m2_lo) {
        m2_lo = lo;
    }
    if (lo + sizeof(M2) + n > m2_hi) {
        m2_hi = lo + sizeof(M2) + n;
    }
    b = (M2*)lo;
    b->size = n;
    b->next = NULL;
    b->pad[0] = 0x55534544;
    return (void*)(b + 1);
}

/* words in the game's RAM above 16 MB that are not zero: 0 means the program never writes there */
unsigned host_upper_ram_used(void) {
    const volatile uint32_t* a = (const volatile uint32_t*)(uintptr_t)(NAOMI_RAM_BASE + 0x01000000u);
    unsigned i, n = 0, words = (NAOMI_RAM_SIZE - 0x01000000u) / 4;
    for (i = 0; i < words; i++) {
        n += a[i] != 0;
    }
    return n;
}

/* for blocks that must not come out of the libc heap (the GX texture pool) */
void* host_mem2_alloc(size_t bytes) { return mem2_alloc(bytes); }

extern void __real_free(void* p);
void __wrap_free(void* p) {
    uintptr_t a = (uintptr_t)p;
    if (m2_lo != 0 && a >= m2_lo + sizeof(M2) && a < m2_hi) {
        M2* b = (M2*)p - 1;
        static unsigned bad;
        if (b->pad[0] != 0x55534544) {
            if (bad++ < 20) {
                host_log("free of a MEM2 block that is not in use (%p, size %u, tag %08x): ignored", p, (unsigned)b->size, (unsigned)b->pad[0]);
            }
            return;
        }
        b->pad[0] = 0x46524545;
        {   /* into the list in address order, joined to the free blocks beside it, and given back to the arena when
               it ends where the arena's free part starts: without that the blocks only get smaller, until a big
               texture finds no room anywhere */
            M2 *prev = NULL, *cur = m2_free_list;
            while (cur != NULL && cur < b) {
                prev = cur;
                cur = cur->next;
            }
            b->next = cur;
            if (prev != NULL) {
                prev->next = b;
            } else {
                m2_free_list = b;
            }
            if (cur != NULL && (uint8_t*)(b + 1) + b->size == (uint8_t*)cur) {
                b->size += sizeof(M2) + cur->size;
                b->next = cur->next;
            }
            if (prev != NULL && (uint8_t*)(prev + 1) + prev->size == (uint8_t*)b) {
                prev->size += sizeof(M2) + b->size;
                prev->next = b->next;
                b = prev;
            }
            if (b->next == NULL && (uintptr_t)((uint8_t*)(b + 1) + b->size) == (uintptr_t)SYS_GetArena2Lo()) {
                M2 *p2 = NULL, *c2 = m2_free_list;
                while (c2 != b) {
                    p2 = c2;
                    c2 = c2->next;
                }
                if (p2 != NULL) {
                    p2->next = NULL;
                } else {
                    m2_free_list = NULL;
                }
                SYS_SetArena2Lo((void*)b);
                if (m2_hi > (uintptr_t)b) {
                    m2_hi = (uintptr_t)b;
                }
            }
        }
        return;
    }
    __real_free(p);
}

void* host_try_malloc(size_t bytes) {
    void* p = malloc(bytes);
    if (p == NULL) {
        /* any size: after a match the libc heap was full and small textures (128 bytes up) went undrawn */
        p = mem2_alloc(bytes);
    }
    if (p == NULL) {
        static unsigned told;
        if (told++ < 8) {
            host_log("host_try_malloc: no room anywhere for %u bytes", (unsigned)bytes);
        }
    }
    return p;
}

void* host_try_calloc(size_t n, size_t size) {
    size_t bytes = n * size;
    void* p = host_try_malloc(bytes);
    if (p != NULL) {
        memset(p, 0, bytes);
    }
    return p;
}

void host_out_of_memory(const char* what, size_t bytes) {
    wii_stop("Out of memory", what, (unsigned long)bytes);
}

/* ---- files ---- */
const char* host_save_path(const char* name) {
    static char path[256];
    snprintf(path, sizeof path, WII_HOME "/%s", name);
    return path;
}

int sdl_save_later(const char* name, const void* data, int size) {
    (void)name, (void)data, (void)size;
    return 0;                                       /* written at once, by the game's thread */
}

int host_dir_list(const char* dir, void (*add)(const char* name, long size)) {
    DIR* d = opendir(dir);
    struct dirent* e;
    if (d == NULL) {
        return 0;
    }
    while ((e = readdir(d)) != NULL) {
        char path[512];
        struct stat st;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
            add(e->d_name, (long)st.st_size);
        }
    }
    closedir(d);
    return 1;
}

/* ---- settings: mvc2.cfg, "key = value" lines ---- */
#define CFG_KEYS 32
static struct {
    char key[32];
    char value[256];
} cfg[CFG_KEYS];
static int cfg_n;

static void cfg_keep(const char* key, const char* value) {
    int i;
    for (i = 0; i < cfg_n && strcmp(cfg[i].key, key) != 0; i++) {
    }
    if (i == CFG_KEYS) {
        return;
    }
    if (i == cfg_n) {
        cfg_n++;
        snprintf(cfg[i].key, sizeof cfg[i].key, "%s", key);
    }
    snprintf(cfg[i].value, sizeof cfg[i].value, "%s", value);
}

static void cfg_read(void) {
    char line[300];
    FILE* f = fopen(WII_HOME "/mvc2.cfg", "r");
    while (f != NULL && fgets(line, sizeof line, f) != NULL) {
        char* eq = strchr(line, '=');
        char *k, *v, *end;
        if (line[0] == '#' || eq == NULL) {
            continue;
        }
        *eq = 0;
        for (k = line; *k == ' ' || *k == '\t'; k++) {
        }
        for (end = eq; end > k && (end[-1] == ' ' || end[-1] == '\t'); end--) {
        }
        *end = 0;
        for (v = eq + 1; *v == ' ' || *v == '\t'; v++) {
        }
        v[strcspn(v, "\r\n")] = 0;
        cfg_keep(k, v);
    }
    if (f != NULL) {
        fclose(f);
    }
}

int wii_set_tiles = 1;
const char* config_get(const char* key) {
    int i;
    for (i = 0; i < cfg_n; i++) {
        if (strcmp(cfg[i].key, key) == 0) {
            return cfg[i].value[0] != 0 ? cfg[i].value : NULL;
        }
    }
    return NULL;
}

void config_set(const char* key, const char* value) {
    FILE* f;
    int i;
    cfg_keep(key, value);
    f = fopen(WII_HOME "/mvc2.cfg", "w");
    if (f == NULL) {
        return;
    }
    for (i = 0; i < cfg_n; i++) {
        fprintf(f, "%s = %s\n", cfg[i].key, cfg[i].value);
    }
    fclose(f);
}

/* ---- which game: the Dreamcast's, from an image or the files in WII_HOME/disc (or dc = in mvc2.cfg) ---- */
static char told[1500];
static int why;
static const char* disc;

int pick_why(void) {
    return why;
}

const char* pick_message(void) {
    return told;
}

const char* game_title(void) {
    return "Marvel vs. Capcom 2 (Dreamcast)";
}

/* what is in a folder, for the message when the disc is not found */
static int list_into(char* out, int n, int size, const char* dir) {
    DIR* d = opendir(dir);
    struct dirent* e;
    int count = 0;
    n += snprintf(out + n, size - n, "\n%s:", dir);
    if (d == NULL) {
        return n + snprintf(out + n, size - n, " cannot be opened");
    }
    while ((e = readdir(d)) != NULL && count < 8 && n < size - 80) {
        n += snprintf(out + n, size - n, "\n  %.60s", e->d_name);
        count++;
    }
    if (count == 0) {
        n += snprintf(out + n, size - n, " empty");
    }
    closedir(d);
    return n;
}

int pick_game(int argc, char** argv) {
    const char* missing;
    (void)argc, (void)argv;
    why = PICK_QUIT;
    told[0] = 0;
    cfg_read();
    disc = config_get("dc") != NULL ? config_get("dc") : WII_HOME "/disc";
    missing = dc_disc_check(disc);
    if (missing != NULL) {
        why = PICK_NO_DC;
        snprintf(told, sizeof told,
                 "The Dreamcast disc was not found.\n\nPut an image of your USA disc (.cue with its .bin files, .gdi,\n"
                 ".iso or .chd), or its files, in\n  %s\non the SD card (or set dc = in " WII_HOME "/mvc2.cfg).\n\n%s is missing or the wrong size.",
                 disc, missing);
        {
            int n = (int)strlen(told);
            n = list_into(told, n, sizeof told, "sd:/");
            n = list_into(told, n, sizeof told, WII_HOME);
            list_into(told, n, sizeof told, disc);
        }
        host_log("%s", told);
        return 0;
    }
    host_log("dreamcast mode, from %s", disc);
    return 1;
}

static void unpack_progress(uint32_t done, uint32_t total) {
    static unsigned shown = ~0u;
    unsigned pct = total > 0 ? (unsigned)((uint64_t)done * 100 / total) : 0;
    if (pct / 5 != shown) {
        shown = pct / 5;
        wii_say("Unpacking the disc's files: %u%%", pct);
    }
}

int dc_image_file(const char* name, uint32_t* lba, uint32_t* bytes);   /* dc_image.c */

/* does a seek far into a big file work on this SD card library? (logged; the disc's track 3 is 1.18 GB) */
static void seek_test(void) {
    DIR* d = opendir(disc);
    struct dirent* e;
    char path[512];
    static const long long offs[] = { 0x1000, 0x10000000LL, 0x30000000LL, 0x40000000LL, 0x46000000LL, 0x46800000LL };
    unsigned i;
    FILE* f;
    host_log("seek test: off_t is %d bytes, long %d", (int)sizeof(off_t), (int)sizeof(long));
    path[0] = 0;
    while (d != NULL && (e = readdir(d)) != NULL) {
        if (strstr(e->d_name, "(Track 3).bin") != NULL) {
            snprintf(path, sizeof path, "%s/%s", disc, e->d_name);
        }
    }
    if (d != NULL) {
        closedir(d);
    }
    f = path[0] ? fopen(path, "rb") : NULL;
    if (f == NULL) {
        host_log("seek test: cannot open track 3");
        return;
    }
    for (i = 0; i < sizeof offs / sizeof offs[0]; i++) {
        unsigned char b[16];
        int r = fseeko(f, (off_t)offs[i], SEEK_SET);
        size_t n = r == 0 ? fread(b, 1, sizeof b, f) : 0;
        host_log("seek test: %lld: seek %d, read %d, tell %lld", offs[i], r, (int)n, (long long)ftello(f));
    }
    {
        long long lo = 0x10000000LL, hi = 0x30000000LL;   /* reads work at lo, fail at hi */
        unsigned char b[16];
        while (hi - lo > 4096) {
            long long mid = (lo + hi) / 2;
            fseeko(f, (off_t)mid, SEEK_SET);
            if (fread(b, 1, sizeof b, f) == sizeof b) lo = mid; else hi = mid;
        }
        host_log("seek test: reads stop between %lld and %lld (0x%llx)", lo, hi, hi);
        fseeko(f, 0, SEEK_END);
        host_log("seek test: end at %lld", (long long)ftello(f));
    }
    fclose(f);
}

int start_game(void) {
    setenv("MVC2_TRACE_GD", "1", 1);
    {   /* the sound CPU's driver as C (upstream's snd_drv.c) instead of the ARM interpreter: "sndnative = 0" in mvc2.cfg for
           the interpreter, 1 for its timer interrupt only */
        const char* v = config_get("sndnative");
        setenv("MVC2_SNDNATIVE", v != NULL ? v : "3", 1);
        host_log("sound driver: %s", v != NULL && strcmp(v, "0") == 0 ? "ARM interpreter (mvc2.cfg)" : v != NULL ? v : "native C (3)");
    }
    {   /* the disc read on the reader's thread while the game's frames go on (wii_reader.c): "reader = off" in mvc2.cfg for none */
        const char* r = config_get("reader");
        if (r == NULL || strcmp(r, "off") != 0) {
            setenv("MVC2_GD_ASYNC", "1", 1);    /* the game's requested reads (the loads behind the menus and fights) */
            setenv("MVC2_GD_AHEAD", "1", 1);    /* a models file's textures read ahead */
            setenv("MVC2_GD_NEXT", "1", 1);     /* the menus' big textures read ahead after the files before them */
        } else {
            setenv("MVC2_ADX_AHEAD", "0", 1);
        }
        host_log("disc reader: %s", r != NULL && strcmp(r, "off") == 0 ? "off (mvc2.cfg)" : "on");
    }
    {   /* the software renderer's quality words (half, fast, nofog, nosort, lite): "quality=exact" in mvc2.cfg for none */
        const char* q = config_get("quality");
        rd_quality(q != NULL ? q : "half fast");
        host_log("renderer quality: %s", q != NULL ? q : "half fast");
    }
    {   /* "settiles = off" in mvc2.cfg: small set sprites go the old way again (patch 0051) */
        const char* st = config_get("settiles");
        wii_set_tiles = !(st != NULL && (strcmp(st, "off") == 0 || strcmp(st, "0") == 0));
        host_log("set sprites through tiles: %s", wii_set_tiles ? "on" : "off (mvc2.cfg)");
    }
    {   /* "holdtitle" (on unless "holdtitle = off" in mvc2.cfg): no attract cycle; the title waits for Start */
        const char* ht = config_get("holdtitle");
        wii_holdtitle = !(ht != NULL && (strcmp(ht, "off") == 0 || strcmp(ht, "0") == 0));
        if (wii_holdtitle) host_log("holdtitle: the title waits for Start");
    }
    {   /* "loopfights = 35" in mvc2.cfg: the attract skips its logo, opening, title and ranking, and plays a new fight of that many seconds with the next six fighters each time (off unless set; the old key "fightloop" is ignored) */
        const char* fl = config_get("loopfights");
        wii_fightloop = fl != NULL ? atoi(fl) : 0;
        if (wii_fightloop < 0 || wii_fightloop > 600) wii_fightloop = 0;
        if (wii_fightloop) host_log("loopfights: a fight of %d s each", wii_fightloop);
    }
    const char* unlock = config_get("unlock");
    host_unlock = unlock == NULL || strcmp(unlock, "all") == 0;   /* everything open unless mvc2.cfg says "unlock = none" */
    host_freeplay = config_get("freeplay") != NULL && strcmp(config_get("freeplay"), "on") == 0;
    if (!dc_gd_mount(disc) && dc_disc_missing(disc) != NULL) {
        const char* err = dc_image_unpack(disc, unpack_progress);
        if (err != NULL || dc_disc_missing(disc) != NULL) {
            snprintf(told, sizeof told, "The disc image could not be used: %s", err != NULL ? err : dc_disc_missing(disc));
            host_log("%s", told);
            why = PICK_BAD_DISC;
            return 0;
        }
    }
    {
        uint32_t lba = 0, bytes = 0;
        int found = dc_image_file("1ST_READ.BIN", &lba, &bytes);
        host_log("1ST_READ.BIN in the image: %s, lba %lu, %lu bytes", found ? "found" : "NOT found", (unsigned long)lba,
                 (unsigned long)bytes);
    }
    seek_test();
    host_keep_program(&dc_program);
    {
        int ok = dc_init(&dc_program, disc);
        host_log("dc_init gave %d", ok);
        return ok;
    }
}

int switch_game(void) {
    return 1;                                       /* one game only */
}

/* a memcpy of an absurd size stops here and says who asked (the linker's --wrap=memcpy) */
void* __real_memcpy(void* to, const void* from, size_t n);
void* __wrap_memcpy(void* to, const void* from, size_t n) {
    if (n >= 0x04000000u) {
        void* caller = __builtin_return_address(0);
        printf("\nmemcpy: %lu bytes\n to %p from %p\n called from %p\n", (unsigned long)n, to, from, caller);
        host_log("memcpy: %lu bytes to %p from %p, called from %p", (unsigned long)n, to, from, caller);
        wii_stop("Bad memcpy", "see the addresses above", (unsigned long)n);
    }
    return __real_memcpy(to, from, n);
}
