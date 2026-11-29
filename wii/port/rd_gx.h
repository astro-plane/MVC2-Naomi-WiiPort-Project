/*
 * rd_gx.h  The Wii's GX back end for the render lists (rd.c's rd_frame): the frame drawn by the GPU.
 */
#ifndef RD_GX_H
#define RD_GX_H

#include <gccore.h>

/* once, after VIDEO_Configure: the GX pipe, and the frame buffer layout of rmode */
void rd_gx_init(GXRModeObj* rmode);
/* the lists the game filled this frame, drawn and copied into xfb (the call returns when the GPU is done) */
void rd_gx_present(void* xfb);

size_t rd_gx_tex_bytes(void);                              /* what the GX texture cache holds */

#endif
