/* The music read ahead on a thread of its own, and the lock between that thread and the game's on the disc image.
   An SD card read costs the game's thread about 15 ms for each 32 KB of the music (the music wants one every half
   second or so, and a frame has 16.7 ms); on this thread the game goes on while the card works. Same interface as the
   PSP's and the MiSTer's (psp_reader.c, mister_reader.c): dc_adx.c asks for the next piece, and takes it when it is in. */
#include <gccore.h>
#include <malloc.h>
#include <ogc/mutex.h>
#include <ogc/semaphore.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include "naomi_host.h"

#define READER_STACK (64 * 1024)

static mutex_t disc_mutex;
static int disc_mutex_ready;

/* the disc image's reads, one at a time (dc_image.c) */
void host_disc_lock(int on) {
    if (!disc_mutex_ready) {
        LWP_MutexInit(&disc_mutex, true);
        disc_mutex_ready = 1;
    }
    if (on) {
        LWP_MutexLock(disc_mutex);
    } else {
        LWP_MutexUnlock(disc_mutex);
    }
}

static struct {
    DC_FILE* f;
    long off;
    uint8_t* to;
    size_t want;
} music;
static volatile int music_busy;
static sem_t wake;
static lwp_t reader;
static int started;                 /* 1 running, -1 could not be started */

static void* reader_main(void* arg) {
    (void)arg;
    for (;;) {
        LWP_SemWait(wake);
        if (__atomic_load_n(&music_busy, __ATOMIC_ACQUIRE)) {
            size_t got = dc_file_read(music.f, music.off, music.to, music.want);
            memset(music.to + got, 0, music.want - got);
            __atomic_store_n(&music_busy, 0, __ATOMIC_RELEASE);
        }
    }
    return NULL;
}

static int reader_make(void) {
    void* stack;
    if (started) {
        return started > 0;
    }
    host_disc_lock(1);
    host_disc_lock(0);              /* the lock made before the thread can need it */
    stack = memalign(32, READER_STACK);
    if (stack == NULL || LWP_SemInit(&wake, 0, 1) != 0 ||
        LWP_CreateThread(&reader, reader_main, NULL, stack, READER_STACK, 40) != 0) {
        started = -1;
        host_log("reader: the music's reader thread could not be made; the music is read on the game's thread");
        return 0;
    }
    started = 1;
    host_log("reader: the music is read ahead on a thread of its own");
    return 1;
}

/* want bytes from off in the open file f, what is past its end cleared, read to to on the reader; 0 when it can't be.
   Only the reader uses f until host_music_busy is 0 */
int host_music_start(DC_FILE* f, long off, void* to, size_t want) {
    if (!reader_make() || __atomic_load_n(&music_busy, __ATOMIC_ACQUIRE)) {
        return 0;
    }
    music.f = f;
    music.off = off;
    music.to = to;
    music.want = want;
    __atomic_store_n(&music_busy, 1, __ATOMIC_RELEASE);
    LWP_SemPost(wake);
    return 1;
}

int host_music_busy(void) {
    return __atomic_load_n(&music_busy, __ATOMIC_ACQUIRE);
}

void host_music_wait(void) {
    while (host_music_busy()) {
        usleep(300);                /* the reader is below the game's thread: it runs while this one sleeps */
    }
}
