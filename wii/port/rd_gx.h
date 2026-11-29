/*
 * rd_gx.h  The Wii's GX back end for the render lists (rd.c's rd_frame): the frame drawn by the GPU.
 */
#ifndef RD_GX_H
#define RD_GX_H

#include <gccore.h>

/* once, after VIDEO_Configure: the GX pipe, and the frame buffer layout of rmode */
void rd_gx_init(GXRModeObj* rmode);
/* the lists the game filled this frame, drawn and copied into one of the n frame buffers (one neither on screen nor
   waiting for the screen). The call returns once the commands are sent: the GPU draws while the game makes the next
   frame, and the frame is put on screen at the first retrace after the GPU is done with it */
void rd_gx_present(void** xfbs, int n);
/* the GPU's work done and the screen left on xfb (the console's, for wii_stop) */
void rd_gx_stop(void* xfb);
/* the GPU done with the frame just sent; its frame buffer, for a snapshot */
void* rd_gx_finish(void);
/* a snapshot of the next frame drawn; once drawn, its pixels (0xRRGGBB, w by h) into out: 1 when there were */
void rd_gx_capture(void);
int rd_gx_captured(uint32_t* out, int* w, int* h);

size_t rd_gx_tex_bytes(void);                              /* what the GX texture cache holds */

#endif
