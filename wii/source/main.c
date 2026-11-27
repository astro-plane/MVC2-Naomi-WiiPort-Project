/*
 * main.c  MvC2 Wii port: skeleton
 *
 * Milestone 1: boots, shows a text console, counts frames against the system clock (the game must run at
 * NTSC's 59.94 Hz), reads the GameCube pad and the Wii remote, and looks for the SD card and a game folder.
 * Nothing of the game yet. Hold the pad's START (or press the remote's HOME) to quit.
 */

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fat.h>
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <wiiuse/wpad.h>

#define GAME_DIR "sd:/mvc2"

static void *xfb = NULL;
static GXRModeObj *rmode = NULL;

static void video_start(void) {
	VIDEO_Init();
	rmode = VIDEO_GetPreferredMode(NULL);
	xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));
	console_init(xfb, 20, 20, rmode->fbWidth, rmode->xfbHeight, rmode->fbWidth * VI_DISPLAY_PIX_SZ);
	VIDEO_Configure(rmode);
	VIDEO_SetNextFramebuffer(xfb);
	VIDEO_SetBlack(false);
	VIDEO_Flush();
	VIDEO_WaitVSync();
	if (rmode->viTVMode & VI_NON_INTERLACE) {
		VIDEO_WaitVSync();
	}
}

/* what the game's folder holds, so we know the SD card is read */
static void show_game_dir(void) {
	DIR *d = opendir(GAME_DIR);
	struct dirent *e;
	int n = 0;
	if (d == NULL) {
		printf("%s: not found (put the game's data there)\n", GAME_DIR);
		return;
	}
	printf("%s:\n", GAME_DIR);
	while ((e = readdir(d)) != NULL && n < 8) {
		if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0) {
			printf("  %s\n", e->d_name);
			n++;
		}
	}
	closedir(d);
}

int main(int argc, char **argv) {
	u32 frames = 0, frames_at_mark = 0;
	u64 mark;
	int sd_ok;

	video_start();
	PAD_Init();
	WPAD_Init();

	printf("\x1b[2;0H");
	printf("MvC2 Wii port - skeleton\n");
	printf("Video: %dx%d, %s\n", rmode->fbWidth, rmode->efbHeight,
	       (rmode->viTVMode & VI_NON_INTERLACE) ? "progressive" : "interlaced");

	sd_ok = fatInitDefault();
	printf("SD card: %s\n", sd_ok ? "ok" : "not found");
	if (sd_ok) {
		show_game_dir();
	}
	printf("\nHold START (pad) or press HOME (remote) to quit.\n");

	mark = gettime();
	while (SYS_MainLoop()) {
		u32 down, held;
		u64 now;

		PAD_ScanPads();
		WPAD_ScanPads();
		down = WPAD_ButtonsDown(0);
		held = PAD_ButtonsHeld(0);
		if ((down & WPAD_BUTTON_HOME) || (held & PAD_BUTTON_START)) {
			exit(0);
		}

		VIDEO_WaitVSync();
		frames++;

		now = gettime();
		if (diff_msec(mark, now) >= 1000) {
			u32 ms = diff_msec(mark, now);
			u32 n = frames - frames_at_mark;
			/* frames per second *100, from the clock, not the nominal rate */
			u32 fps100 = (u32)((u64)n * 100000ULL / ms);
			printf("\x1b[14;0H");
			printf("frames %-8u  %u.%02u frames/s   pad buttons %04x   \n", frames, fps100 / 100, fps100 % 100,
			       (unsigned)held);
			mark = now;
			frames_at_mark = frames;
		}
	}
	return 0;
}
