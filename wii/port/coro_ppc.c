/*
 * coro_ppc.c  Coroutines for 32-bit big-endian PowerPC (Wii, Broadway): coro_swap saves r14-r31, f14-f31, LR and CR
 * and swaps stacks. Same interface as upstream port/sys/coro.h. AGPL-3.0, like the rest of the project.
 *
 * Frame, 240 bytes (16-byte aligned):  0 back chain | 8 LR | 12 CR | 16..87 r14-r31 | 96..239 f14-f31
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>

#include "coro.h"

#define STACK_FILL 0xA5A5A5A5u
#define FRAME_BYTES 240

struct coro {
    void* sp;
    void* stack;
    unsigned stack_size;
    void (*fn)(void*);
    void* arg;
};

static coro main_coro;
static coro* current;

void mvc2_coro_swap(void** save_sp, void* load_sp);

__asm__(
    ".text\n"
    ".globl mvc2_coro_swap\n"
    ".type mvc2_coro_swap,@function\n"
    "mvc2_coro_swap:\n"
    "    mflr 0\n"
    "    stwu 1,-240(1)\n"
    "    stw 0,8(1)\n"
    "    mfcr 0\n"
    "    stw 0,12(1)\n"
    "    stmw 14,16(1)\n"
    "    stfd 14,96(1)\n  stfd 15,104(1)\n  stfd 16,112(1)\n  stfd 17,120(1)\n  stfd 18,128(1)\n  stfd 19,136(1)\n"
    "    stfd 20,144(1)\n stfd 21,152(1)\n  stfd 22,160(1)\n  stfd 23,168(1)\n  stfd 24,176(1)\n  stfd 25,184(1)\n"
    "    stfd 26,192(1)\n stfd 27,200(1)\n  stfd 28,208(1)\n  stfd 29,216(1)\n  stfd 30,224(1)\n  stfd 31,232(1)\n"
    "    stw 1,0(3)\n"
    "    mr 1,4\n"
    "    lfd 14,96(1)\n  lfd 15,104(1)\n  lfd 16,112(1)\n  lfd 17,120(1)\n  lfd 18,128(1)\n  lfd 19,136(1)\n"
    "    lfd 20,144(1)\n lfd 21,152(1)\n  lfd 22,160(1)\n  lfd 23,168(1)\n  lfd 24,176(1)\n  lfd 25,184(1)\n"
    "    lfd 26,192(1)\n lfd 27,200(1)\n  lfd 28,208(1)\n  lfd 29,216(1)\n  lfd 30,224(1)\n  lfd 31,232(1)\n"
    "    lmw 14,16(1)\n"
    "    lwz 0,8(1)\n"
    "    mtlr 0\n"
    "    lwz 0,12(1)\n"
    "    mtcr 0\n"
    "    addi 1,1,240\n"
    "    blr\n"
    ".size mvc2_coro_swap,.-mvc2_coro_swap\n");

static void coro_start(void) {
    current->fn(current->arg);
    abort();                                            /* a coroutine never returns */
}

coro* coro_self(void) {
    if (current == NULL) {
        current = &main_coro;
    }
    return current;
}

/* as if it had switched away at the start of coro_start */
static void start_on_stack(coro* c, void (*fn)(void*), void* arg) {
    uint32_t* w = c->stack;
    uint8_t* top;
    uint32_t* frame;
    unsigned i;
    c->fn = fn;
    c->arg = arg;
    for (i = 0; i < c->stack_size / 4; i++) {
        w[i] = STACK_FILL;
    }
    top = (uint8_t*)(((uintptr_t)c->stack + c->stack_size) & ~(uintptr_t)15);
    top -= 16;                                          /* the first real frame's header: back chain 0 */
    memset(top, 0, 16);
    frame = (uint32_t*)(top - FRAME_BYTES);
    memset(frame, 0, FRAME_BYTES);
    frame[0] = (uint32_t)(uintptr_t)top;                /* back chain */
    frame[2] = (uint32_t)(uintptr_t)coro_start;         /* the LR coro_swap returns to */
    c->sp = frame;
}

coro* coro_create(void (*fn)(void*), void* arg, unsigned stack_size) {
    coro* c = calloc(1, sizeof(coro));
    coro_self();
    if (c != NULL) {
        c->stack = memalign(16, stack_size);
    }
    if (c == NULL || c->stack == NULL) {
        fprintf(stderr, "coro_create: no memory for a %u byte stack\n", stack_size);
        abort();
    }
    c->stack_size = stack_size;
    start_on_stack(c, fn, arg);
    return c;
}

void coro_restart(coro* c, void (*fn)(void*), void* arg) {
    if (c != current && c != &main_coro) {
        start_on_stack(c, fn, arg);
    }
}

void coro_delete(coro* c) {
    if (c != NULL && c != current && c != &main_coro) {
        free(c->stack);
        free(c);
    }
}

void coro_switch(coro* to) {
    coro* from = coro_self();
    if (to != from) {
        current = to;
        mvc2_coro_swap(&from->sp, to->sp);
    }
}
