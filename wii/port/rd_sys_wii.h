/*
 * rd_sys_wii.h  Force-included (-include) before upstream's port/render/rd_sys.h, whose guard it defines: the
 * render lists run on the one thread, as on the 3DS and PSP (libogc has no SDL or pthreads here).
 */
#ifndef RD_SYS_H
#define RD_SYS_H
#include <stdint.h>
#include <time.h>
typedef int RD_SEM;
#define rd_sem_wait(s) ((void)(s))
#define rd_sem_post(s) ((void)(s))
#define rd_cpu_count() 1
#define SDL_CreateSemaphore(n) ((RD_SEM*)NULL)
#define SDL_CreateThread(f, name, data) ((void)(f), (void*)NULL)
#define SDL_GetPerformanceCounter() ((uint64_t)clock())
#define SDL_GetPerformanceFrequency() ((uint64_t)CLOCKS_PER_SEC)
#endif
