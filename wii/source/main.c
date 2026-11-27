/*
 * main.c  MvC2 Wii port: skeleton
 *
 * Milestone 1: boots, shows a text console, counts frames against the system clock (the game must run at
 * NTSC's 59.94 Hz), reads the GameCube pad and the Wii remote, and looks for the SD card and a game folder.
 * Nothing of the game yet.
 *
 * Video: starts in the Wii menu's mode (480i or 480p). Pad Y or remote 2 switches to 240p (640x240, progressive,
 * "double strike": the 240-line mode of older consoles) and back. 240p may be the mode the game's 60 fps needs on
 * real hardware, since it halves the frame the GPU copies out (not measured yet).
 *
 * Quit: hold the pad's START, or press the remote's HOME.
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

enum { MODE_NORMAL, MODE_240P, MODES };

static GXRModeObj *rmode = NULL;
static void *xfbs[MODES];      /* one framebuffer a mode, made when it is first used */
static int mode = MODE_NORMAL;
static int sd_ok;

/* the Wii menu's mode, or 240p at 60 Hz (a PAL console gets EuRGB60, so the rate stays 60) */
static GXRModeObj *mode_object(int m) {
	if (m == MODE_NORMAL) {
		return VIDEO_GetPreferredMode(NULL);
	}
	return VIDEO_GetCurrentTvMode() == VI_PAL ? &TVEurgb60Hz240Ds : &TVNtsc240Ds;
}

static void wait_vsync(void) {
	VIDEO_WaitVSync();
	if (rmode->viTVMode & VI_NON_INTERLACE) {
		VIDEO_WaitVSync();
	}
}

/* put the screen into mode m, with the console on that mode's framebuffer */
static void video_set(int m) {
	mode = m;
	rmode = mode_object(m);
	if (xfbs[m] == NULL) {
		xfbs[m] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));
	}
	VIDEO_SetBlack(true);
	VIDEO_Flush();
	VIDEO_WaitVSync();
	VIDEO_Configure(rmode);
	console_init(xfbs[m], 20, 20, rmode->fbWidth, rmode->xfbHeight, rmode->fbWidth * VI_DISPLAY_PIX_SZ);
	VIDEO_SetNextFramebuffer(xfbs[m]);
	VIDEO_SetBlack(false);
	VIDEO_Flush();
	wait_vsync();
}

/* what the game's folder holds, so we know the SD card is read (a few rows: 240p has few) */
static void show_game_dir(void) {
	DIR *d = opendir(GAME_DIR);
	struct dirent *e;
	int n = 0;
	if (d == NULL) {
		printf("%s: not found\n", GAME_DIR);
		return;
	}
	printf("%s:\n", GAME_DIR);
	while ((e = readdir(d)) != NULL && n < 3) {
		if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0) {
			printf("  %s\n", e->d_name);
			n++;
		}
	}
	closedir(d);
}

static void draw_screen(void) {
	printf("\x1b[1;0H");
	printf("MvC2 Wii port - skeleton\n");
	printf("Video: %dx%d %s%s\n", rmode->fbWidth, rmode->xfbHeight,
	       (rmode->viTVMode & VI_NON_INTERLACE) ? "progressive" : "interlaced",
	       mode == MODE_240P ? " (240p)" : "");
	printf("SD card: %s\n", sd_ok ? "ok" : "not found");
	if (sd_ok) {
		show_game_dir();
	}
	printf("\x1b[9;0H");
	printf("Pad Y / remote 2: 240p on/off\n");
	printf("Pad START / remote HOME: quit\n");
}

int main(int argc, char **argv) {
	u32 frames = 0, frames_at_mark = 0;
	u64 mark;

	VIDEO_Init();
	PAD_Init();
	WPAD_Init();

	video_set(MODE_NORMAL);
	sd_ok = fatInitDefault();
	draw_screen();

	mark = gettime();
	while (SYS_MainLoop()) {
		u32 wdown, pdown, held;
		u64 now;

		PAD_ScanPads();
		WPAD_ScanPads();
		wdown = WPAD_ButtonsDown(0);
		pdown = PAD_ButtonsDown(0);
		held = PAD_ButtonsHeld(0);
		if ((wdown & WPAD_BUTTON_HOME) || (held & PAD_BUTTON_START)) {
			exit(0);
		}
		if ((wdown & WPAD_BUTTON_2) || (pdown & PAD_BUTTON_Y)) {
			video_set(mode == MODE_NORMAL ? MODE_240P : MODE_NORMAL);
			draw_screen();
			mark = gettime();
			frames_at_mark = frames;
		}

		VIDEO_WaitVSync();
		frames++;

		now = gettime();
		if (diff_msec(mark, now) >= 1000) {
			u32 ms = diff_msec(mark, now);
			u32 n = frames - frames_at_mark;
			/* frames per second *100, from the clock, not the nominal rate */
			u32 fps100 = (u32)((u64)n * 100000ULL / ms);
			printf("\x1b[12;0H");
			printf("frames %-8u %u.%02u frames/s  pad %04x  \n", frames, fps100 / 100, fps100 % 100,
			       (unsigned)held);
			mark = now;
			frames_at_mark = frames;
		}
	}
	return 0;
}
