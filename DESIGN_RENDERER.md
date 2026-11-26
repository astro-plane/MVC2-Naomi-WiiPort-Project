# GX renderer design (draft)

Status: design from reading upstream's code, nothing built or run yet. Unverified claims are marked (?).

## Where it plugs in
Upstream's renderer is split in two. `port/render/rd.c` collects the frame: `rd_strip()`/`rd_quad()` store screen-space
triangles (`RD_VTX`: x, y in 640x480 pixels, z = 1/w, u, v, ARGB base + offset) in three lists (opaque, punch-through,
translucent), each triangle with an `RD_STATE` (blend factors, depth func, texture format/size/palette, fog, UV mode,
cull). A back end then draws the lists: `rd_gl1.c` (OpenGL 1 fixed function), `rd_gpu.c` (SDL_GPU), `rd_soft.c`
(software), `port/ctr/ctr_render.c` (3DS), `port/psp/psp_render.c` (PSP).
=> Write `port/wii/wii_render.c` as another back end, modelled on `rd_gl1.c` (state -> fixed-function mapping) and
`rd_list.h`'s shared triangle pool (upstream says the game sends at most ~3800 triangles a frame).
Start with `rd_gpu_tl = 0` (caller transforms models on the CPU); using the XF unit for models is a later optimisation.

## Mapping PowerVR2 state to GX
| RD_STATE            | GX |
|---------------------|----|
| blend src/dst       | `GX_SetBlendMode(GX_BM_BLEND, ...)`; PVR factors map to GX_BL_* one-to-one (?). Dest-alpha factors need an alpha-capable EFB format (`GX_PF_RGBA6_Z24`), at 6-bit colour |
| depth func, zwrite  | `GX_SetZMode` |
| punch-through       | `GX_SetAlphaCompare` |
| cull                | `GX_SetCullMode` (check winding after the y flip) |
| modulate / decal    | TEV stages |
| offset colour       | extra TEV stage (specular add) |
| fog (table/table2)  | PVR uses a 128-entry table: hardware `GX_SetFog` is a few fixed curves, so start with none, then a TEV ramp-texture lookup (?) |
| UV clamp/flip       | `GX_InitTexObj` wrap modes (clamp/repeat/mirror) |
| bilinear            | `GX_InitTexObjFilter` |
| triangles (x, y, 1/w) | 2D ortho is not enough for perspective-correct UVs: send clip-space vertices with w, as rd_gl1 does, and reuse its `layout_depth()` idea to map 1/w into the 24-bit Z range |

## Textures
`RD_TEXTURE` arrives untwiddled, formats ARGB1555 / RGB565 / ARGB4444 / PAL4 / PAL8, with a palette in `rd_palette[]`
(ARGB8888) and mip levels. GX wants tiled data: 4x4 blocks for 16-bit formats (RGB565, RGB5A3), 8x8 for CI4, 8x4 for CI8.
- ARGB1555 -> RGB5A3 (opaque pixels keep 5-5-5; alpha pixels lose precision (?)); RGB565 -> RGB565; ARGB4444 -> RGB5A3 (4-4-4 + 3-bit alpha: slight loss)
- PAL4/PAL8 -> CI4/CI8 with a TLUT (RGB5A3) rebuilt per palette; most of MvC2's sprites are paletted, and characters change palette per colour, so key the cache by (texture serial, palette hash) as `rd_gl1_tex.c` does
- Cache in MEM1 (24 MB) with eviction (TMEM is only 1 MB, so it is `GX_LoadTexObj` per draw, with the texture data staying in main memory); convert with the CPU once per upload, flush with `DCFlushRange`
- VQ/"unpack" textures: `RD_TEXTURE.unpack` already produces plain texels for the 3DS; reuse

## Frame and memory
- EFB 640x480 -> XFB each frame (`GX_CopyDisp`), 60 Hz via VIDEO vsync (NTSC 480i/480p). Two XFBs in MEM1
- Game RAM (32 MB arcade) in MEM2 (64 MB); ROM is 136 MB so stream from SD/USB through the port's block cache (`naomi_rom.c`, 64 KB blocks); 3DS port is the template
- **Risk:** Wii cached addresses start at 0x80000000, so pointers are negative as signed 32-bit. The decomp casts pointers to `Sint32`; any signed comparison of two pointers could misbehave. Needs a grep and a test (?)
- Coroutine: the port runs the game as a coroutine (`port/sys/coro_*.c`); the Wii needs a PowerPC version (libogc LWP threads, or hand-written context switch)

## Milestones
1. Wii skeleton boots in Dolphin, prints to the screen, SD card access works
2. Game loop runs headless (black screen), 60 Hz pacing, input from GameCube/Wii controller
3. Opaque flat-colour triangles from the lists (no textures) - proves the pipeline and the depth mapping
4. Textures (non-paletted), then paletted, blending, punch-through
5. Fog, then performance work (TEV stages, texture cache, models on XF)
6. Audio (AICA ARM7 interpreter; consider the 3DS port's "DSP off" setting first)
