/*
 * main_wii.c  The Wii front end: video (the software renderer's frame as YCbCr), controllers, and the game's loop.
 * Audio and the GX renderer come later. AGPL-3.0, like the rest of the project.
 */

#include <fat.h>
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <ogc/mutex.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wiiuse/wpad.h>
#include <tuxedo/ppc/exception.h>

#include "naomi_host.h"
#include "naomi_input.h"
#include "rd.h"
#include "wii_front.h"
#ifdef WII_GX
#include "rd_gx.h"
#include "frame_log.h"
#endif

static void* xfb[3];
static GXRModeObj* rmode;
static int cur;
static uint32_t* frame;
static HOST_INPUT input;
#ifdef WII_GX
#define GX_TEX_BYTES() rd_gx_tex_bytes()
#else
#define GX_TEX_BYTES() 0
#endif
static unsigned presented;
int wii_p1_dir = 1;
int wii_macro_fire = 0;
static int quit_req;

/* ---- messages ---- */
void wii_say(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
}

/* Dolphin's Stop, or the console's power button, asks the game to leave: quit_req ends the main loop */
static void power_cb(void) { quit_req = 1; }
void host_log_flush(void);
void host_log(const char* fmt, ...);

/* leaving for good: back to the Homebrew Channel on a console; Dolphin has no loader to return to, so there the emulated
   console is powered off, which ends the emulation (without this the emulator sat on a blank screen) */
static void leave_now(void) {
    host_log_flush();
    if (IOS_Open("/dev/dolphin", 0) >= 0) {
        SYS_ResetSystem(SYS_POWEROFF, 0, 0);
    }
    exit(0);
}

static void wait_home(void) {
    for (;;) {
        WPAD_ScanPads();
        PAD_ScanPads();
        if ((WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME) || (PAD_ButtonsDown(0) & PAD_BUTTON_START)) {
            break;
        }
        VIDEO_WaitVSync();
    }
}

/* the log: host_log is ours (upstream's, in naomi_board.c, is renamed away at compile time): each line goes to
   sd:/mvc2/mvc2.log and the last few KB stay in memory, for the error screen */
static FILE* log_file;
static char ring[6144];
static size_t ring_n;

static void ring_add(const char* buf, size_t n) {
    if (n >= sizeof ring) {
        buf += n - (sizeof ring - 1);
        n = sizeof ring - 1;
    }
    if (ring_n + n >= sizeof ring) {
        size_t drop = ring_n + n - (sizeof ring - 1);
        memmove(ring, ring + drop, ring_n - drop);
        ring_n -= drop;
    }
    memcpy(ring + ring_n, buf, n);
    ring_n += n;
    ring[ring_n] = 0;
}

/* The lines are written by a thread of their own, every half second: a write opened and closed on the game's thread cost
   a card access (the directory's size updated at each close, and a wait for the music reader's read when it held the
   card), a hitch each time the heartbeat and the rest were logged. Before that thread exists, and from wii_stop and the
   end, they go straight to the card. */
static char pend[16384];
static size_t pend_n;
static mutex_t log_mutex;
static int log_async;

static void log_write(const char* buf, size_t n) {
    /* opened and closed for every write: libfat records the size at close, and a long-open handle went stale */
    FILE* f = fopen(WII_HOME "/mvc2.log", "a");
    if (f != NULL) {
        fwrite(buf, 1, n, f);
        fclose(f);
    }
}

void host_log_flush(void) {
    static char out[sizeof pend];
    size_t n;
    if (log_file == NULL || !log_async) {
        return;
    }
    LWP_MutexLock(log_mutex);
    n = pend_n;
    memcpy(out, pend, n);
    pend_n = 0;
    LWP_MutexUnlock(log_mutex);
    if (n > 0) {
        log_write(out, n);
    }
}

void host_log(const char* fmt, ...) {
    char line[400];
    int n;
    va_list ap;
    va_start(ap, fmt);
    n = vsnprintf(line, sizeof line - 1, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if (n > (int)sizeof line - 2) {
        n = (int)sizeof line - 2;
    }
    line[n++] = '\n';
    ring_add(line, (size_t)n);
    if (log_file != NULL) {
        if (!log_async) {
            log_write(line, (size_t)n);
        } else {
            LWP_MutexLock(log_mutex);
            if (pend_n + (size_t)n <= sizeof pend) {
                memcpy(pend + pend_n, line, (size_t)n);
                pend_n += (size_t)n;
            }
            LWP_MutexUnlock(log_mutex);
        }
    }
}

/* the game's call chain, kept by -finstrument-functions, for the watchdog */
static void* wd_stack[64];
static volatile int wd_depth;
static volatile unsigned loop_count;
void __cyg_profile_func_enter(void* fn, void* cs) __attribute__((no_instrument_function));
void __cyg_profile_func_exit(void* fn, void* cs) __attribute__((no_instrument_function));
void __cyg_profile_func_enter(void* fn, void* cs) {
    int d = wd_depth;
    if (d >= 0 && d < 64) {
        wd_stack[d] = fn;
    }
    wd_depth = d + 1;
}
void __cyg_profile_func_exit(void* fn, void* cs) {
    wd_depth--;
}

static void* log_main(void* arg) {
    unsigned last = 0, same = 0, told = 0;
    (void)arg;
    for (;;) {
        usleep(500000);
        if (loop_count > 0 && loop_count == last) {
            if (++same >= 4 && !told) {
                int i, d = wd_depth, n = d < 64 ? d : 64;
                char b[700];
                int o = snprintf(b, sizeof b, "WATCHDOG: frame %u never ended, call depth %d:", loop_count, d);
                for (i = 0; i < n && o < (int)sizeof b - 12; i++) {
                    o += snprintf(b + o, sizeof b - o, " %p", wd_stack[i]);
                }
                host_log("%s", b);
                told = 1;
            }
        } else {
            same = 0;
            told = 0;
        }
        last = loop_count;
        host_log_flush();
    }
    return NULL;
}

#ifdef WII_PROFILE
/* ---- the sampling profiler: a thread above the game's wakes each millisecond and notes the game function running (the
   top of the instrumented call chain) and every function on the chain (inclusive); every 10 seconds the top ones are
   logged as addresses, named afterwards with wii/tools/profsyms.sh ---- */
#define PROF_SLOTS 4096
typedef struct { void* fn; unsigned self, incl; } PSLOT;
static PSLOT pslot[PROF_SLOTS];
static unsigned prof_total, prof_host;

static PSLOT* pslot_get(void* fn) {
    unsigned h = (unsigned)(((uintptr_t)fn >> 2) * 2654435761u) & (PROF_SLOTS - 1), k;
    for (k = 0; k < PROF_SLOTS; k++, h = (h + 1) & (PROF_SLOTS - 1)) {
        if (pslot[h].fn == fn) return &pslot[h];
        if (pslot[h].fn == NULL) {
            pslot[h].fn = fn;
            return &pslot[h];
        }
    }
    return NULL;
}

static int pslot_cmp_self(const void* a, const void* b) { return (int)((const PSLOT*)b)->self - (int)((const PSLOT*)a)->self; }
static int pslot_cmp_incl(const void* a, const void* b) { return (int)((const PSLOT*)b)->incl - (int)((const PSLOT*)a)->incl; }

static void prof_report(void) {
    static PSLOT sorted[PROF_SLOTS];
    int i, n = 0;
    char b[900];
    for (i = 0; i < PROF_SLOTS; i++) if (pslot[i].fn != NULL) sorted[n++] = pslot[i];
    host_log("gprof: %u samples, %u outside the game's code (renderer, sound, waiting)", prof_total, prof_host);
    qsort(sorted, (size_t)n, sizeof *sorted, pslot_cmp_self);
    {
        int o = snprintf(b, sizeof b, "gprof self:");
        for (i = 0; i < n && i < 30; i++) o += snprintf(b + o, sizeof b - o, " %p=%u", sorted[i].fn, sorted[i].self);
        host_log("%s", b);
    }
    qsort(sorted, (size_t)n, sizeof *sorted, pslot_cmp_incl);
    {
        int o = snprintf(b, sizeof b, "gprof incl:");
        for (i = 0; i < n && i < 30; i++) o += snprintf(b + o, sizeof b - o, " %p=%u", sorted[i].fn, sorted[i].incl);
        host_log("%s", b);
    }
    memset(pslot, 0, sizeof pslot);
    prof_total = prof_host = 0;
}

static void* prof_main(void* arg) {
    unsigned ticks = 0;
    (void)arg;
    for (;;) {
        int d, i, n;
        void* st[64];
        usleep(1000);
        d = wd_depth;
        prof_total++;
        if (d <= 0) {
            prof_host++;
        } else {
            n = d < 64 ? d : 64;
            memcpy(st, wd_stack, sizeof(void*) * (size_t)n);
            {
                PSLOT* p = pslot_get(st[n - 1]);
                if (p) p->self++;
            }
            for (i = 0; i < n; i++) {
                int j;
                for (j = 0; j < i && st[j] != st[i]; j++) {
                }
                if (j == i) {
                    PSLOT* p = pslot_get(st[i]);
                    if (p) p->incl++;
                }
            }
        }
        if (++ticks % 10000 == 0) prof_report();
    }
    return NULL;
}

static void prof_thread_start(void) {
    static lwp_t th;
    void* stack = memalign(32, 16384);
    if (stack != NULL && LWP_CreateThread(&th, prof_main, NULL, stack, 16384, 100) == 0) {
        host_log("gprof: sampling the game's functions each ms");
    }
}
#endif

/* after the log is started: its lines are written from now on by the log thread */
static void log_thread_start(void) {
    static lwp_t th;
    void* stack = memalign(32, 16384);
    if (log_file == NULL || stack == NULL) {
        return;
    }
    LWP_MutexInit(&log_mutex, true);
    if (LWP_CreateThread(&th, log_main, NULL, stack, 16384, 20) == 0) {
        log_async = 1;
    }
}

static void log_start(void) {
    log_file = fopen(WII_HOME "/mvc2.log", "w");      /* truncated; each line is then appended */
    if (log_file != NULL) {
        fclose(log_file);
        log_file = (FILE*)1;                          /* only "the log is on" */
    }
}

static void show_log_tail(int lines) {
    const char* p = ring + ring_n;
    while (p > ring && lines > 0) {
        p--;
        if (*p == '\n' && p != ring + ring_n - 1) {
            lines--;
        }
    }
    printf("\n--- mvc2.log ---\n%s", *p == '\n' ? p + 1 : p);
}


/* the log's last lines drawn over the picture (the SD log stops being written after the game's first big loads):
   libogc's own console font, 8x16, the top bit the left pixel; "overlay=off" in mvc2.cfg turns it off */
extern const unsigned char console_font_8x16[] __attribute__((weak));
static int snap_req, snap_save;
extern const char* config_get(const char* key);
/* snapshots write BMP files to the SD card (a stall of 0.3 s each) and were firing from a right-stick push in a fight: mvc2.cfg "snapshots = on" to use them */
static int snapshots_on(void) {
    static int on = -1;
    if (on < 0) {
        const char* v = config_get("snapshots");
        on = v == NULL || strcmp(v, "off") != 0;      /* on unless mvc2.cfg says "snapshots = off"; the chord is MINUS+ZL+ZR */
        printf("snapshots: %s (MINUS, or L+R+Z on a pad)\n", on ? "on" : "off");
    }
    return on;
}            /* a snapshot asked for: the next frame saved by both renderers */
static int overlay_on = 0;      /* ZL+ZR (Classic) or L+R+Z (GC pad) turns it on and off */


static void draw_text(uint32_t* f, int row, const char* t, size_t n) {
    size_t i;
    int y, x;
    for (y = 0; y < 16; y++) {
        uint32_t* p = f + (size_t)(row * 16 + y) * RD_WIDTH;
        for (x = 0; x < 80 * 8; x++) {
            p[x] = 0xFF000040u;
        }
        for (i = 0; i < n && i < 80; i++) {
            unsigned char bits = console_font_8x16[(unsigned char)t[i] * 16 + y];
            for (x = 0; x < 8; x++) {
                if (bits & (0x80 >> x)) {
                    p[i * 8 + x] = 0xFFFFFFFFu;
                }
            }
        }
    }
}

static void draw_overlay(uint32_t* f) {
    char head[96];
    const char* end = ring + ring_n;
    const char* start[8];
    int nl = 0, i;
    const char* p = end;
    if (!overlay_on || console_font_8x16 == NULL) {
        return;
    }
    snprintf(head, sizeof head, "loop %u  presented %u", loop_count, presented);
    draw_text(f, 0, head, strlen(head));
    /* the last 8 lines, oldest first */
    if (p > ring && p[-1] == '\n') {
        p--;
    }
    while (p > ring && nl < 8) {
        const char* q = p;
        while (q > ring && q[-1] != '\n') {
            q--;
        }
        start[nl++] = q;
        end = p;
        p = q > ring ? q - 1 : ring;
        (void)end;
        if (q == ring) {
            break;
        }
    }
    for (i = 0; i < nl; i++) {
        const char* a = start[nl - 1 - i];
        const char* b = a;
        while (b < ring + ring_n && *b != '\n') {
            b++;
        }
        draw_text(f, 1 + i, a, (size_t)(b - a));
    }
}

void wii_stop(const char* title, const char* what, unsigned long n) {
    host_log("%s: %s (%lu)", title, what, n);
    host_log_flush();
#ifdef WII_GX
    rd_gx_stop(xfb[0]);             /* the console's frame buffer back on screen */
#endif
    printf("\n%s: %s (%lu)\n", title, what, n);
    show_log_tail(14);
    printf("\nHOME to exit\n");
    wait_home();
    exit(1);
}

/* ---- video ---- */
static int fat_up;
static int fat_start(void) {
    if (!fat_up) {
        fat_up = fatInitDefault();
    }
    return fat_up;
}

/* "video = 240p" in sd:/mvc2/mvc2.cfg: 640x240, progressive, the 240-line mode of older consoles (half the lines to
   draw and send, and the scaling is the TV's own) */
static int want_240p(void) {
    char line[200];
    FILE* f;
    int yes = 0;
    if (!fat_start() || (f = fopen(WII_HOME "/mvc2.cfg", "r")) == NULL) {
        return 0;
    }
    while (fgets(line, sizeof line, f) != NULL) {
        if (line[0] != '#' && strstr(line, "video") != NULL && strstr(line, "240") != NULL) {
            yes = 1;
        }
    }
    fclose(f);
    return yes;
}

static void video_start(void) {
    VIDEO_Init();
    rmode = VIDEO_GetPreferredMode(NULL);
    if (VIDEO_GetCurrentTvMode() == VI_PAL) {
        rmode = &TVEurgb60Hz480IntDf;                /* the game runs at 60 */
    }
    if (want_240p()) {
        rmode = VIDEO_GetCurrentTvMode() == VI_PAL ? &TVEurgb60Hz240Ds : &TVNtsc240Ds;
    }
    xfb[0] = SYS_AllocateFramebuffer(rmode);
    xfb[1] = SYS_AllocateFramebuffer(rmode);
    xfb[2] = SYS_AllocateFramebuffer(rmode);    /* GX: one on screen, one waiting for the retrace, one being drawn */
    VIDEO_Configure(rmode);
    VIDEO_ClearFrameBuffer(rmode, xfb[0], COLOR_BLACK);
    VIDEO_ClearFrameBuffer(rmode, xfb[1], COLOR_BLACK);
    VIDEO_ClearFrameBuffer(rmode, xfb[2], COLOR_BLACK);
    console_init(xfb[0], 20, 20, rmode->fbWidth, rmode->xfbHeight, rmode->fbWidth * VI_DISPLAY_PIX_SZ);
    VIDEO_SetNextFramebuffer(xfb[0]);
    VIDEO_SetBlack(FALSE);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (rmode->viTVMode & VI_NON_INTERLACE) {
        VIDEO_WaitVSync();
    }
    printf("\x1b[2;0H");
}

/* a frame of ARGB pixels (640x480) as YCbCr 4:2:2, Y0 Cb Y1 Cr to a word (BT.601) */
static void to_xfb(const uint32_t* src, uint32_t* dst, int w, int h, int dst_words_per_line) {
    int x, y;
    for (y = 0; y < h; y++) {
        const uint32_t* s = src + y * RD_WIDTH;
        uint32_t* d = dst + y * dst_words_per_line;
        for (x = 0; x < w; x += 2) {
            uint32_t a = s[x], b = s[x + 1];
            int r0 = a >> 16 & 255, g0 = a >> 8 & 255, b0 = a & 255;
            int r1 = b >> 16 & 255, g1 = b >> 8 & 255, b1 = b & 255;
            int y0 = ((66 * r0 + 129 * g0 + 25 * b0 + 128) >> 8) + 16;
            int y1 = ((66 * r1 + 129 * g1 + 25 * b1 + 128) >> 8) + 16;
            int r = (r0 + r1) >> 1, g = (g0 + g1) >> 1, bl = (b0 + b1) >> 1;
            int cb = ((-38 * r - 74 * g + 112 * bl + 128) >> 8) + 128;
            int cr = ((112 * r - 94 * g - 18 * bl + 128) >> 8) + 128;
            d[x >> 1] = (uint32_t)y0 << 24 | (uint32_t)cb << 16 | (uint32_t)y1 << 8 | (uint32_t)cr;
        }
    }
}

static void read_input(void);

/* ---- snapshots: a frame as GX drew it and as the software renderer draws it, as BMP files beside the log ---- */
static void bmp_write(const char* path, int w, int h, void (*row)(int y, uint8_t* bgr, void* arg), void* arg) {
    uint8_t hdr[54] = { 'B', 'M' };
    uint32_t stride = ((uint32_t)w * 3 + 3) & ~3u, size = 54 + stride * (uint32_t)h;
    uint8_t* line = malloc(stride);
    FILE* f = fopen(path, "wb");
    int y;
    if (f == NULL || line == NULL) {
        host_log("snapshot: %s could not be written", path);
        if (f != NULL) fclose(f);
        free(line);
        return;
    }
#define PUT32(o, v) (hdr[o] = (uint8_t)(v), hdr[o + 1] = (uint8_t)((v) >> 8), hdr[o + 2] = (uint8_t)((v) >> 16), hdr[o + 3] = (uint8_t)((v) >> 24))
    PUT32(2, size); PUT32(10, 54); PUT32(14, 40); PUT32(18, (uint32_t)w); PUT32(22, (uint32_t)h);
    hdr[26] = 1; hdr[28] = 24; PUT32(34, stride * (uint32_t)h);
#undef PUT32
    fwrite(hdr, 1, 54, f);
    memset(line, 0, stride);
    for (y = h - 1; y >= 0; y--) {
        row(y, line, arg);
        fwrite(line, 1, stride, f);
    }
    fflush(f);
    fsync(fileno(f));      /* the card keeps the file, not just the log */
    fclose(f);
    free(line);
}

static int snap_w = RD_WIDTH;
static void soft_row(int y, uint8_t* bgr, void* arg) {
    const uint32_t* s = (const uint32_t*)arg + y * snap_w;
    int x;
    for (x = 0; x < snap_w; x++) {
        bgr[x * 3] = (uint8_t)s[x], bgr[x * 3 + 1] = (uint8_t)(s[x] >> 8), bgr[x * 3 + 2] = (uint8_t)(s[x] >> 16);
    }
}

static int clamp255(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

static void xfb_row(int y, uint8_t* bgr, void* arg) {
    const uint32_t* s = (const uint32_t*)arg + y * (rmode->fbWidth / 2);
    int x;
    for (x = 0; x < rmode->fbWidth / 2; x++) {
        uint32_t v = s[x];
        int y0 = (int)(v >> 24) - 16, cb = (int)(v >> 16 & 255) - 128, y1 = (int)(v >> 8 & 255) - 16, cr = (int)(v & 255) - 128, k;
        for (k = 0; k < 2; k++) {
            int yy = (k ? y1 : y0) * 298;
            uint8_t* d = bgr + (x * 2 + k) * 3;
            d[2] = (uint8_t)clamp255((yy + 409 * cr + 128) >> 8);
            d[1] = (uint8_t)clamp255((yy - 100 * cb - 208 * cr + 128) >> 8);
            d[0] = (uint8_t)clamp255((yy + 516 * cb + 128) >> 8);
        }
    }
}

/* the frame just drawn by GX, copied by the GPU itself (rd_gx_capture), saved as a BMP beside the log */
extern int rd_gx_dump_trans(const char* path);
extern void rd_gx_frame_done(void);
static void snap_frame(void) {
    static int n;
    char path[64];
    int w, h;
    if (!rd_gx_captured(frame, &w, &h) || w > RD_WIDTH || h > RD_HEIGHT) {
        host_log("snapshot: nothing captured");
        return;
    }
    n++;
    snprintf(path, sizeof path, WII_HOME "/snap%02d.bmp", n);
    snap_w = w;
    {   /* the frame's translucent triangles and groups, for studying the sort offline (before the soft render below touches anything) */
        char tp[64];
        snprintf(tp, sizeof tp, WII_HOME "/trans%02d.bin", n);
        if (!rd_gx_dump_trans(tp)) host_log("snapshot: %s could not be written", tp);
    }
    bmp_write(path, w, h, soft_row, frame);
    host_log("snapshot %d: frame %u saved (snap%02d.bmp)", n, presented, n);
}

/* "renderer = soft" in mvc2.cfg: the software renderer (rd_soft.c) instead of GX, to tell the GPU's faults from the game's */
extern const char* config_get(const char* key);
static int use_soft(void) {
    static int soft = -1;
    if (soft < 0) {
        const char* r = config_get("renderer");
        soft = r != NULL && strcmp(r, "soft") == 0;
        host_log("renderer: %s", soft ? "software (mvc2.cfg)" : "GX");
    }
    return soft;
}

/* where a frame's time goes: the game's own work, the disc reads inside it, the sound, the drawing, the wait for the screen
   (logged every 600 frames: average and worst, in microseconds) */
typedef struct { uint64_t sum, worst; } PROF;
static PROF pf_game, pf_gd, pf_snd, pf_draw, pf_wait;
static unsigned pf_n, pf_over, pf_hist[5];     /* the frames' cycles: to 18, to 25, to 40, to 80, over 80 ms */
static void pf_add(PROF* p, uint64_t us) {
    p->sum += us;
    if (us > p->worst) p->worst = us;
}

void host_present(void) {
    u64 t_in = gettime(), t_snd, t_draw, t_end;
    static u64 t_last;
    static uint64_t gd_last;
    static u64 prev_wait;
    static unsigned slow_logged;
    uint64_t gd_now = fl.gd_ns, game_us, gd_us;
    presented++;
    if (presented % 120 == 0) {
        host_log("present: %u frames", presented);
    }
    if (presented == 400 || presented == 1200) {
        host_stub_report();
    }
    read_input();                   /* also while the game waits inside one frame */
    t_snd = gettime();
#ifdef WII_SOUND
    wii_audio_frame();              /* the sound of this game frame: made, and queued for the audio interface */
#endif
    t_draw = gettime();
    if (rd_discard) {
        rd_begin_frame();
        rd_gx_frame_done();
        return;
    }
#ifdef WII_GX
    if (!use_soft()) {
        rd_gx_present(xfb, 3);     /* shown by the retrace once the GPU is done (rd_gx.c) */
        /* a snapshot on the button: this frame is copied by the GPU, saved once it is drawn (next frame) */
        if (snap_save) {
            snap_save = 0;
            snap_frame();
        }
        if (snap_req) {
            snap_req = 0;
            rd_gx_capture();
            snap_save = 1;
        }
        rd_gx_frame_done();
    } else
#endif
    {
        rd_end_frame(frame, RD_WIDTH);
        draw_overlay(frame);
        to_xfb(frame, xfb[cur], RD_WIDTH, RD_HEIGHT, rmode->fbWidth / 2);
        DCFlushRange(xfb[cur], VIDEO_GetFrameBufferSize(rmode));
        VIDEO_SetNextFramebuffer(xfb[cur]);
        VIDEO_Flush();
        cur ^= 1;
    }
    t_end = gettime();
    VIDEO_WaitVSync();
    {
        u64 t_wait = gettime();
        game_us = t_last ? ticks_to_microsecs(t_in - t_last) : 0;
        gd_us = (gd_now - gd_last) / 1000u;
        gd_last = gd_now;
        if (t_last) {
            uint64_t work = game_us + ticks_to_microsecs(t_end - t_in);
            pf_add(&pf_game, game_us);
            pf_add(&pf_gd, gd_us);
            pf_add(&pf_snd, ticks_to_microsecs(t_draw - t_snd));
            pf_add(&pf_draw, ticks_to_microsecs(t_end - t_draw));
            pf_add(&pf_wait, ticks_to_microsecs(t_wait - t_end));
            if (work > 16700) pf_over++;
            {
                uint64_t cycle = ticks_to_microsecs(t_wait - prev_wait);
                pf_hist[cycle <= 18000 ? 0 : cycle <= 25000 ? 1 : cycle <= 40000 ? 2 : cycle <= 80000 ? 3 : 4]++;
                if (cycle > 25000 && presented > 2400 && slow_logged < 160) {
                    slow_logged++;
                    host_log("slow: frame %u cycle %u us = game %u + sound %u + draw %u + wait %u (disc reads %u)", presented,
                             (unsigned)cycle, (unsigned)game_us, (unsigned)ticks_to_microsecs(t_draw - t_snd),
                             (unsigned)ticks_to_microsecs(t_end - t_draw), (unsigned)ticks_to_microsecs(t_wait - t_end),
                             (unsigned)gd_us);
                }
            }
            if (++pf_n == 600) {
                host_log("prof: per frame, average/worst us: game %u/%u (of it disc reads %u/%u), sound %u/%u, drawing %u/%u, waiting %u/%u; %u of 600 frames' work over 16.7 ms",
                         (unsigned)(pf_game.sum / 600), (unsigned)pf_game.worst, (unsigned)(pf_gd.sum / 600), (unsigned)pf_gd.worst,
                         (unsigned)(pf_snd.sum / 600), (unsigned)pf_snd.worst, (unsigned)(pf_draw.sum / 600), (unsigned)pf_draw.worst,
                         (unsigned)(pf_wait.sum / 600), (unsigned)pf_wait.worst, pf_over);
                memset(&pf_game, 0, sizeof pf_game), memset(&pf_gd, 0, sizeof pf_gd), memset(&pf_snd, 0, sizeof pf_snd);
                memset(&pf_draw, 0, sizeof pf_draw), memset(&pf_wait, 0, sizeof pf_wait);
                host_log("prof: cycles: %u to 18 ms, %u to 25, %u to 40, %u to 80, %u over 80", pf_hist[0], pf_hist[1], pf_hist[2], pf_hist[3], pf_hist[4]);
                memset(pf_hist, 0, sizeof pf_hist);
                pf_n = pf_over = 0;
            }
        }
        prev_wait = t_wait;
        t_last = t_wait;
    }
    rd_begin_frame();
}

/* ---- controllers: a GameCube pad, or a Wii Remote held sideways ---- */
const HOST_INPUT* host_input(void) {
    return &input;
}

static void read_input(void) {
    uint32_t bits = 0;
    u32 pad, wp;
    int coin = 0;
    static u32 last_pad, last_wp;
    PAD_ScanPads();
    WPAD_ScanPads();
    pad = PAD_ButtonsHeld(0);
    wp = WPAD_ButtonsHeld(0);
    if (pad & PAD_BUTTON_UP) bits |= JVS_UP;
    if (pad & PAD_BUTTON_DOWN) bits |= JVS_DOWN;
    if (pad & PAD_BUTTON_LEFT) bits |= JVS_LEFT;
    if (pad & PAD_BUTTON_RIGHT) bits |= JVS_RIGHT;
    if (pad & PAD_BUTTON_A) bits |= JVS_B1;
    if (pad & PAD_BUTTON_B) bits |= JVS_B2;
    if (pad & PAD_BUTTON_X) bits |= JVS_B3;
    if (pad & PAD_BUTTON_Y) bits |= JVS_B4;
    if (pad & PAD_TRIGGER_R) bits |= JVS_B5;
    if (pad & PAD_TRIGGER_L) bits |= JVS_B6;
    if (pad & PAD_BUTTON_START) bits |= JVS_START;
    /* the remote sideways, 1 and 2 under the right thumb: its pad turned a quarter */
    if (wp & WPAD_BUTTON_RIGHT) bits |= JVS_UP;
    if (wp & WPAD_BUTTON_LEFT) bits |= JVS_DOWN;
    if (wp & WPAD_BUTTON_UP) bits |= JVS_LEFT;
    if (wp & WPAD_BUTTON_DOWN) bits |= JVS_RIGHT;
    if (wp & WPAD_BUTTON_2) bits |= JVS_B1;
    if (wp & WPAD_BUTTON_1) bits |= JVS_B2;
    if (wp & WPAD_BUTTON_B) bits |= JVS_B3;
    if (wp & WPAD_BUTTON_A) bits |= JVS_B4;
    if (wp & WPAD_BUTTON_PLUS) bits |= JVS_B5;
    if (wp & WPAD_BUTTON_MINUS) bits |= JVS_B6;
    /* a Classic Controller, if one is plugged into the remote: like the GC pad */
    if (wp & WPAD_CLASSIC_BUTTON_UP) bits |= JVS_UP;
    if (wp & WPAD_CLASSIC_BUTTON_DOWN) bits |= JVS_DOWN;
    if (wp & WPAD_CLASSIC_BUTTON_LEFT) bits |= JVS_LEFT;
    if (wp & WPAD_CLASSIC_BUTTON_RIGHT) bits |= JVS_RIGHT;
    if (wp & WPAD_CLASSIC_BUTTON_A) bits |= JVS_B1;
    if (wp & WPAD_CLASSIC_BUTTON_B) bits |= JVS_B2;
    if (wp & WPAD_CLASSIC_BUTTON_X) bits |= JVS_B3;
    if (wp & WPAD_CLASSIC_BUTTON_Y) bits |= JVS_B4;
    if (wp & (WPAD_CLASSIC_BUTTON_FULL_R | WPAD_CLASSIC_BUTTON_ZR)) bits |= JVS_B5;
    if (wp & (WPAD_CLASSIC_BUTTON_FULL_L | WPAD_CLASSIC_BUTTON_ZL)) bits |= JVS_B6;
    if (wp & WPAD_CLASSIC_BUTTON_PLUS) bits |= JVS_START;
    if ((wp & WPAD_CLASSIC_BUTTON_MINUS) && !(last_wp & WPAD_CLASSIC_BUTTON_MINUS)) coin = 1;
    if ((wp & WPAD_CLASSIC_BUTTON_HOME) ||
        ((wp & (WPAD_CLASSIC_BUTTON_PLUS | WPAD_CLASSIC_BUTTON_MINUS)) == (WPAD_CLASSIC_BUTTON_PLUS | WPAD_CLASSIC_BUTTON_MINUS))) quit_req = 1;
    /* a coin: Z, or the remote's - and + together are buttons, so HOME... : Z only on the pad, the remote's 1+2 */
    if ((pad & PAD_TRIGGER_Z) && !(last_pad & PAD_TRIGGER_Z)) coin = 1;
    if ((wp & WPAD_BUTTON_1) && (wp & WPAD_BUTTON_2) && !((last_wp & WPAD_BUTTON_1) && (last_wp & WPAD_BUTTON_2))) coin = 1;
    last_pad = pad;
    last_wp = wp;
    {   /* the overlay: a chord, on its press */
        static int chord_was;
        /* MINUS alone (Classic Controller) */
        int chord = (wp & WPAD_CLASSIC_BUTTON_MINUS) != 0 ||
                    ((pad & (PAD_TRIGGER_L | PAD_TRIGGER_R | PAD_TRIGGER_Z)) == (PAD_TRIGGER_L | PAD_TRIGGER_R | PAD_TRIGGER_Z));
        if (chord && !chord_was && snapshots_on()) snap_req = 1;     /* MINUS (Classic) or L+R+Z (pad): a snapshot (the overlay isn't drawn with GX) */
        chord_was = chord;
    }
    /* leaving: HOME, or L, R and START on the pad */
    if ((wp & WPAD_BUTTON_HOME) ||
        ((pad & (PAD_TRIGGER_L | PAD_TRIGGER_R | PAD_BUTTON_START)) == (PAD_TRIGGER_L | PAD_TRIGGER_R | PAD_BUTTON_START))) {
        quit_req = 1;
    }
    {   /* "macro = hurricane" in mvc2.cfg: a press of the heavy punch (B) plays Guile's Sonic Hurricane motion (down, down+forward,
           forward, forward+punch), turned the way player 1 faces (wii_p1_dir, from patch 0053) */
        static int mode = -1, held_was;
        static unsigned last_frame;
        if (mode < 0) {
            const char* m = config_get("macro");
            mode = m != NULL && strcmp(m, "hurricane") == 0;
            host_log("macro: cfg value \"%s\" -> %s", m != NULL ? m : "(none)", mode ? "on" : "off");
        }
        if (mode) {
            int pressed = (bits & JVS_B2) != 0;
            if (pressed && !held_was) {
                wii_macro_fire = 30;
                host_log("macro: fire requested");
            }
            held_was = pressed;
            bits &= ~(uint32_t)JVS_B2;      /* B is the hotkey alone: a heavy punch would start first and hold the check off */
            if (presented != last_frame) {
                last_frame = presented;
                if (wii_macro_fire > 0) wii_macro_fire--;
            }
        }
    }
    input.player[0] = bits;
    input.player[1] = 0;
    input.coin = coin;
    input.test = 0;
    input_opposites(&input);
}

/* a crash: its place and the callers above it go to the log, before the system's own screen */
static int stack_ok(u32 a) {
    return (a & 3) == 0 && ((a >= 0x80000000u && a < 0x81800000u) || (a >= 0x90000000u && a < 0x94000000u));
}

/* An exception: run on a stack of our own (the game's may be the fault), and park what happened in registers where a
   paused Dolphin shows it: r20 pc, r21 lr, r22 dar, r23 dsisr, r24 the stack pointer at the fault, r25 the exception
   number, r26 ctr, r27 r3, r28 the caller of the caller (back chain's lr), r29 srr1. No I/O: the SD card needs
   interrupts, which an exception handler doesn't have. */
unsigned char crash_stack[8192] __attribute__((aligned(16)));
void* crash_stack_top = crash_stack + sizeof crash_stack - 32;

void crash_c(unsigned exid, PPCContext* c) {
    register u32 pc __asm__("r20") = (u32)c->pc;
    register u32 lr __asm__("r21") = (u32)c->lr;
    register u32 dar __asm__("r22");
    register u32 dsisr __asm__("r23");
    register u32 sp __asm__("r24") = (u32)c->gpr[1];
    register u32 id __asm__("r25") = exid;
    register u32 ctr __asm__("r26") = (u32)c->ctr;
    register u32 r3 __asm__("r27") = (u32)c->gpr[3];
    register u32 up __asm__("r28") = 0;
    register u32 msr __asm__("r29") = (u32)c->msr;
    __asm__ volatile("mfspr %0, 19" : "=r"(dar));
    __asm__ volatile("mfspr %0, 18" : "=r"(dsisr));
    if (stack_ok(sp)) {
        u32 next = *(volatile u32*)sp;
        if (stack_ok(next)) {
            up = *(volatile u32*)(next + 4);
        }
    }
    __asm__ volatile("" : : "r"(pc), "r"(lr), "r"(dar), "r"(dsisr), "r"(sp), "r"(id), "r"(ctr), "r"(r3), "r"(up), "r"(msr));
    for (;;) {
        __asm__ volatile("");
    }
}

__asm__(".text\n.globl crash_tramp\ncrash_tramp:\n"
        "lis 12, crash_stack_top@ha\n lwz 12, crash_stack_top@l(12)\n"
        "li 0, 0\n stw 0, 0(12)\n mr 1, 12\n b crash_c\n");
extern void crash_tramp(unsigned exid, PPCContext* c);

int main(int argc, char** argv) {
    char* args[2] = { argc > 0 ? argv[0] : "mvc2", NULL };
    video_start();
#ifdef WII_GX
    rd_gx_init(rmode);
#endif
    printf("Marvel vs. Capcom 2 for the Wii\n\n");
    PAD_Init();
    WPAD_Init();
    SYS_SetPowerCallback(power_cb);
    WPAD_SetPowerButtonCallback((WPADShutdownCallback)power_cb);
    WPAD_SetDataFormat(WPAD_CHAN_0, WPAD_FMT_BTNS_ACC_IR);   /* with the expansion's buttons (Classic Controller) */
    if (!fat_start()) {
        wii_stop("No SD card", "could not mount it", 0);
    }
    mkdir(WII_HOME, 0777);
    log_start();
    log_thread_start();
#ifdef WII_PROFILE
    prof_thread_start();
#endif
    PPCExcptCurPanicFn = crash_tramp;
#ifdef MVC2_BUILD_ID
    host_log("build %s", MVC2_BUILD_ID);
#endif
    host_log("Wii: video %dx%d, arena2 %p-%p", rmode->fbWidth, rmode->xfbHeight, SYS_GetArena2Lo(), SYS_GetArena2Hi());
    if (!naomi_map_ram()) {
        wii_stop("Memory", "the game's RAM could not be mapped at 0x0C000000", 0);
    }
    host_divzero_install();
#ifdef WII_SOUND
    wii_audio_open();
#endif
    if (!pick_game(1, args)) {
        printf("%s\n", pick_message());
        wait_home();
        return 1;
    }
    frame = memalign(32, (size_t)RD_WIDTH * RD_HEIGHT * 4);
    if (frame == NULL) {
        wii_stop("Memory", "no room for a frame", RD_WIDTH * RD_HEIGHT * 4);
    }
    host_keep_start();
    rd_begin_frame();
    printf("starting the game...\n");
    if (!start_game()) {
        wii_stop("The game could not start", pick_message()[0] ? pick_message() : "see mvc2.log on the SD card", 0);
    }
    {
        unsigned n = 0;
        u64 t0 = gettime();
        while (!quit_req) {
            loop_count = n;
            read_input();
            naomi_run_frame();
            if (n == 600 || n == 1500) {
                host_stub_report();
            }
            if (n % 300 == 0) {
                struct mallinfo mi = mallinfo();
                host_log("memory: heap %u KB used, %u KB free in it; arena1 %u KB left; arena2 %u KB left; GX textures %u KB", (unsigned)(mi.uordblks >> 10),
                         (unsigned)(mi.fordblks >> 10), (unsigned)(((u32)SYS_GetArena1Hi() - (u32)SYS_GetArena1Lo()) >> 10),
                         (unsigned)(((u32)SYS_GetArena2Hi() - (u32)SYS_GetArena2Lo()) >> 10), (unsigned)(GX_TEX_BYTES() >> 10));
            }
            if (++n % 60 == 0 || n < 5) {
                host_log("heartbeat: loop %u, presented %u, %u ms", n, presented, (unsigned)ticks_to_millisecs(gettime() - t0));
            }
        }
    }
    host_stub_report();
    host_log("exit after %u frames", presented);
    host_log("Stopped (quit pressed) after %u frames", presented);
#ifdef WII_GX
    rd_gx_stop(xfb[0]);
#endif
    leave_now();
    return 0;
}
