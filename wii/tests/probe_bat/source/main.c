/* Prints the Wii's BAT registers, then tries to map 32 MB of MEM2 at virtual 0x0C000000 (where the game keeps its
   RAM) with the first free-looking data BAT, and checks that a write there shows up in MEM2. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <gccore.h>
#include <wiiuse/wpad.h>

#define MFSPR(n) ({ unsigned v_; __asm__ volatile("mfspr %0," #n : "=r"(v_)); v_; })

static void *xfb;
static GXRModeObj *rmode;

static void dump(void) {
    unsigned hid4 = MFSPR(1011);
    printf("HID4 %08x (SBE bit 0x02000000: %s)\n\n", hid4, (hid4 & 0x02000000) ? "extra BATs on" : "off");
    printf("DBAT0 %08x %08x   IBAT0 %08x %08x\n", MFSPR(536), MFSPR(537), MFSPR(528), MFSPR(529));
    printf("DBAT1 %08x %08x   IBAT1 %08x %08x\n", MFSPR(538), MFSPR(539), MFSPR(530), MFSPR(531));
    printf("DBAT2 %08x %08x   IBAT2 %08x %08x\n", MFSPR(540), MFSPR(541), MFSPR(532), MFSPR(533));
    printf("DBAT3 %08x %08x   IBAT3 %08x %08x\n", MFSPR(542), MFSPR(543), MFSPR(534), MFSPR(535));
    printf("DBAT4 %08x %08x   IBAT4 %08x %08x\n", MFSPR(568), MFSPR(569), MFSPR(560), MFSPR(561));
    printf("DBAT5 %08x %08x   IBAT5 %08x %08x\n", MFSPR(570), MFSPR(571), MFSPR(562), MFSPR(563));
    printf("DBAT6 %08x %08x   IBAT6 %08x %08x\n", MFSPR(572), MFSPR(573), MFSPR(564), MFSPR(565));
    printf("DBAT7 %08x %08x   IBAT7 %08x %08x\n", MFSPR(574), MFSPR(575), MFSPR(566), MFSPR(567));
}

/* DBAT7: virtual 0x0C000000, 32 MB (BL 0x1FF), supervisor+user valid, to physical 0x10000000 (MEM2), cached */
static void map_ram(void) {
    unsigned u = 0x0C000000 | (0x0FF << 2) | 3;      /* BEPI | BL (32 MB = 0x0FF with 128 KB units) | Vs | Vp */
    unsigned l = 0x10000000 | 0x02 | 0x10;           /* BRPN | PP=rw | M (coherent) */
    __asm__ volatile("mtspr 575,%0\n mtspr 574,%1\n isync\n sync" :: "r"(l), "r"(u));
}

int main(void) {
    VIDEO_Init();
    WPAD_Init();
    rmode = VIDEO_GetPreferredMode(NULL);
    xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));
    console_init(xfb, 20, 20, rmode->fbWidth, rmode->xfbHeight, rmode->fbWidth * VI_DISPLAY_PIX_SZ);
    VIDEO_Configure(rmode);
    VIDEO_SetNextFramebuffer(xfb);
    VIDEO_SetBlack(FALSE);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    printf("\x1b[2;0H");
    printf("BAT probe\n\n");
    dump();
    printf("\nmapping DBAT7 -> 0x0C000000, 32 MB of MEM2\n");
    map_ram();
    volatile unsigned *v = (volatile unsigned *)0x0C000000;
    volatile unsigned *p = (volatile unsigned *)(0x90000000 + 0x03E00000);   /* MEM2 near its top, via the stock map */
    *v = 0x12345678;
    printf("wrote 0x0C000000, read back %08x\n", *v);
    printf("(a spare MEM2 word at 0x93E00000 reads %08x)\n", *p);
    printf("last word of the 32 MB: ");
    v[(0x02000000 / 4) - 1] = 0xCAFEF00D;
    printf("%08x\n", v[(0x02000000 / 4) - 1]);
    printf("\nHOME to exit\n");
    while (1) {
        WPAD_ScanPads();
        if (WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME) exit(0);
        VIDEO_WaitVSync();
    }
}
