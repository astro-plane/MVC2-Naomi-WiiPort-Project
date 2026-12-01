# Findings so far (unverified where marked)

## Approach
Add `port/wii/` beside `port/ctr` (3DS) and `port/psp`, built with devkitPPC + libogc. 3DS port holds 60 fps on a
268 MHz ARM11, so Wii CPU (729 MHz) should be fine (not measured).

## Endianness (main risk)
All existing hosts are little-endian; Wii is big-endian.
- PPC little-endian mode: likely a trap (address munging, clashes with libogc/GX). Not tested.
- Raw pointer casts (~93, crude grep) are mostly in Sega hardware/lib code the port replaces (nlsystem, sh4tmr, kdapi, syhw).
- Program initialised data is ~272 KB (arcade); pointers.tsv lists ~54.6k pointer words (~15.7k in that section).
- Character data (moves/hitboxes/AI) comes from data/*.c, packed by tools/chrpack.py (LE 16-bit words, Capcom LZ),
  unpacked by lz_unpack16 (src/pl_char.c:401).
  Idea: build the .bin parts with a big-endian PPC compiler and pack with a `>H` chrpack -> Wii-native blob, no swapping.
- Textures/pictures also go through lz_unpack16: keep LE bytes, let the renderer read LE. Sound banks go to the emulated AICA (port/snd).

## To verify
1. lz_unpack16 is purely word-based?
2. Cross-compile data/*.c for BE PPC; check Ryu's tables.
3. Audit direct reads of texture/sound data by game logic; vms.c, ranking.c, ef05_card.c, test_mode.c.
4. GX renderer (start from port/render/rd_gl1.c); texture conversion to GX tiled formats.
5. AICA ARM7 interpreter speed on Broadway (no JIT).

## Milestones
Spike (endianness) -> game loop in Dolphin w/ placeholder renderer -> GX renderer -> input/audio/SD loading.

## Spike result 1 (done)
`tools/spike_be_chardata.py`: all 531 data/*.c compile for big-endian PowerPC (clang 18) and every symbol's size matches
the little-endian build. Checked sizes only, with clang not devkitPPC GCC, not against ROM bytes. Section order differs
from SHC's, so offsets inside a part differ from the original ROM; fine if nothing hard-codes offsets inside parts (unchecked).
lz_unpack16 (src/pl_char.c:401) is purely 16-bit-word based, so a BE-packed blob (chrpack with `>H`) should round-trip. Not yet tested.
Next: BE chrpack variant, run lz_unpack16 on it, link parts at 0 and check offset tables.

## Spike result 2 (done)
Built Ryu's (char 00) nine parts for big-endian PPC (clang, linker script placing everything in one section at 0),
packed them with `tools/chrpack_be.py` (upstream's LZ packer, big-endian words), then ran upstream's real `lz_unpack16`
(extracted from src/pl_char.c, compiled for BE PPC) in the Unicorn emulator (PPC32 big-endian).
Result: the 37,568-byte unpacked blob matches the expected bytes exactly, and atck00_tbl reads as sane big-endian offsets.
Conclusion: the character-data path (moves, hitboxes, AI) works on big-endian with no runtime swapping.
Caveats: one character of 59; clang, not devkitPPC GCC; the game's other readers of that data (via DATA_ADRS/FILE_PART
macros) not yet compiled for BE; textures, sound banks and the ROM-resident program data still to do.
Note: the Wii build must load this blob instead of the ROM region at 0x250000 (a hook in the port's ROM layer).

## Spike result 3 (done): program data left in place
Compiled all 669 arcade `src/*.c` for 32-bit with clang (-std=gnu89 and a few warnings off; 668 compile, shl23_00.c needs
the port's override) and listed every symbol the game uses but no file defines (211): 196 are Sega library routines
(code the port reimplements or stubs), 7 are fixed buffers after the data section (LightFragmentBuffer, ScreenVertexBuffer,
nlaJAMMA*, unk_0D852038), 8 are host/port names. **None** lies in the arcade program's initialised-data range
(0x0C227460-0x0C269AF4). So the game's own tables are all compiled C (native endianness on the Wii), and the raw SH-4 program
image that board_start()/load_program() copies into RAM looks unnecessary for the game's data on a big-endian host.
Caveats: arcade main sources only (not src/lib/ modules compiled separately, not the Dreamcast program); names matched
through symbols.txt; clang not GCC; the port's host_reloc table (pointers.tsv, 54.6k entries) still has to be understood:
it may exist for reasons beyond data-in-place (not checked).
Remaining endianness work: textures/pictures (lz_unpack16 streams to the renderer), sound banks -> AICA emulation (port/snd), save data
(vms.c, ranking.c), stream_tbl/ROM header reads in naomi_board.c (memcpy of LE words: swap there).

## Toolchain and skeleton (done)
Built on an Intel iMac: devkitPro pacman .pkg, `dkp-pacman -S wii-dev` (devkitPPC 16.2.0). Starter project copied from
/opt/devkitpro/examples/wii/templates/makefile/application into `wii/`. `wii/source/main.c` is the milestone-1 skeleton:
video + console, frame counter against the system clock, GameCube pad and Wii remote, SD card and `sd:/mvc2` folder listing.
Verified in Dolphin: 640x480 interlaced, SD found, 59.94 frames/s measured over 301 frames.
240p mode added (pad Y / remote 2 toggles; TVNtsc240Ds, or TVEurgb60Hz240Ds on a PAL console): verified in Dolphin as
640x240 progressive, 59.88 frames/s over 1095 frames. Not yet tried on real hardware.
Build: `cd wii && make`, run: `open -a Dolphin wii.dol`.

## Game data on this machine (not in git; see .gitignore)
- Arcade dump: a single 143,242,752-byte .dat with a NAOMI header; upstream wants MAME chip files or a 0x8800000-byte image,
  and its first 4 MB did not match epr-23085a.ic11 / epr-23062a.ic22. Layout still to be worked out (slice hashes pending).
- Dreamcast USA disc as a Redump-style CUE + 3 BINs: a format upstream reads directly. Possible easier first target.

## Spike result 4 (done): the Dreamcast game compiles for big-endian PowerPC
`tools/spike_ppc_compile.py`: all 737 Dreamcast-program sources (src/*.c with src/dc/ replacing namesakes, minus strt2.c,
plus port/game/*_host.c) compile for powerpc-unknown-eabi with clang 18 and upstream's flags (-std=gnu89 -fwrapv
-fno-strict-aliasing -fsigned-char -fno-short-enums -include port_prefix.h). **-fsigned-char matters: PowerPC's char is
unsigned by default, the SH-4's is signed.** clang needed two relaxations (incompatible-function-pointer-types and
return-type errors off); GCC in gnu89 mode only warns. Not linked, not run; real build will use devkitPPC GCC 16.2.
What the platform must provide (undefined across all objects): 233 symbols - 127 nl* (Sega NAOMI library: math, matrices,
sprites, display), 26 sy* (Shinobi system), 18 bu* (backup/save), 12 gd* (GD-ROM), ADXT_* (music), pd* (peripherals/VMU),
libc, a few buffers. Upstream's port/ (naomi/, dc/, snd/, render/) already implements these for other hosts.
Next: compile upstream's port/ layers for PPC, write port/wii front end, link with devkitPPC.

## Spike result 5 (done): upstream's port layers compile for PowerPC against the real Wii headers
`tools/spike_ppc_port.py` (needs the devkitPro headers copied out: libogc/include and devkitPPC/powerpc-eabi/include, kept
outside git in ~/mvc2-wii/sdk). 33 files: board (naomi_board/rom/zip/m1, nl_am), Sega library layer (nl_*), software
renderer (rd.c, rd_soft.c), sound (arm7, aica, aica_dsp_jit, snd_drv, snd_nl, s3l), Dreamcast parts (dc_board, dc_gd,
dc_shinobi, dc_adx, dc_vmu, dc_image), fmac_int, nlmath, nlproj. All 33 compile for powerpc with clang -DHW_RVL (libogc's
gctypes.h needs HW_RVL or __wii__). Findings:
- nlmath.c / nlproj.c need the game's flags (-include port_prefix.h -std=gnu89); rd_soft.c needs rd_sys.h's single-thread
  branch, which upstream selects with `__3DS__ || __PSP__`. rd_list.h uses the same macros to pick a smaller triangle pool
  (all render files must agree on it). The Wii needs a way to select these without editing the submodule: build from a
  patched copy (`wii/patches/*.patch`), as upstream's own build rewrites files with fmac.py.
- Still to write for the Wii: coroutine switch (port/sys/coro_*.c has arm, i386, psp, win32 only), divide-by-zero handler
  (SHC gives 0, port/sys/divzero_*.c), the front end (port/wii: video, input, audio, SD/disc reading), libchdr/disc image
  reading, and the generated glue (gen_host.py) run on PowerPC objects.
- A software-rendered first picture is possible before any GX work: rd_end_frame565() fills an RGB565 frame that can be
  converted to the Wii's YCbCr XFB.

## Spike 6: PowerPC system pieces (wii/port)
- coro_ppc.c: coroutines saving r14-r31, f14-f31, LR, CR (240-byte frame). Checked in Unicorn (big-endian PPC32):
  three round trips keep integer and double state in the caller and in the coroutine.
- divzero_as.py: PPC divw/divwu do not trap and are undefined for a zero divisor, so each one is rewritten at
  assembly time to give 0 (cmpwi cr7 / divw / bne / li). Game has 52 such sites (45 divw, 7 divwu in 24 files).
  Verified in Unicorn. Known limit: a remainder by zero (divw, mullw, subf) gives the dividend, not 0; if
  host_check.c ever logs one, handle that pattern too.


## Finding: game RAM address vs. Wii memory
Upstream keeps the game's RAM at a fixed host address (MVC2_RAM_BASE, default 0x0C000000, baked into the game's
C; CMake insists it is below 0x80000000, and am_load.c etc. use bit 31 of an address as a flag). Wii RAM starts at
0x80000000, so the plan is to map 32 MB of MEM2 at virtual 0x0C000000 with a spare data BAT. Then no game address
changes. wii/tests/probe_bat prints the BATs and tries the mapping (DBAT7 first); result pending from Dolphin.
Also: rd_sys.h can be bypassed without a patch by force-including a header that defines RD_SYS_H first.

### BAT probe result (Dolphin, 2026-11-26)
HID4 SBE on; DBAT0/1/4/5 and IBAT0/4 used by libogc; DBAT2, 3, 6, 7 free. Mapping DBAT7 (upper 0x0C0007FF|3, lower
0x10000012) put MEM2's first 32 MB at virtual 0x0C000000: first and last words read back correctly. So the game's
RAM can stay at its SH-4 address, no game address changes.
To do: (1) that window is MEM2's first 32 MB, so tell libogc not to hand it out (raise the MEM2 arena low mark,
SYS_SetArena2Lo, before any malloc); (2) check on real hardware if available; (3) leaves ~32 MB of MEM2 for the
rest (textures, ROM data), and the Dreamcast build only needs 16 MB of the window (MVC2_RAM_SIZE=0x01000000).

## Spike 7: the build pipeline on PowerPC (wii/CMakeLists.txt)
Reproduces upstream's recipe for the Dreamcast program (fmac.py rewrite, compile, gen_host.py, ld -r, objcopy) without
editing upstream. Checked with clang cross-compiling (wii/cmake/clang-ppc-check.cmake, -DWII_PIPELINE_ONLY=ON):
all game, port and host sources compile; gen_host.py runs on the PowerPC objects (1486 relocations, 26 stubbed
routines, 4 fixed buffers); dc.o exports only dc_program and mvc2dc_host.o builds. rd_sys.h needs no patch
(wii/port/rd_sys_wii.h is force-included and defines its guard). Not yet run: the devkitPPC gcc build, the final link.
What the front end (wii/port/main_wii.c) must provide: host_input, host_present, host_save_path, host_out_of_memory,
host_try_malloc/host_try_calloc, host_keep_block (restart.c has it), sdl_save_later; plus libchdr for chd_*; the
rest is libc/libgcc. dc.* names (sys_font_thd, LightFragmentBuffer, ...) come from host_defsyms.rsp at link time.

## Front end v0 (wii/port)
main_wii.c: video (software renderer's ARGB frame -> YCbCr XFB, 640x480, vsync paced), GameCube pad and sideways
Wii Remote input, the loop. start_wii.c: game picking (Dreamcast only; disc in sd:/mvc2/disc or `dc =` in mvc2.cfg),
the BAT mapping of game RAM (naomi_map_ram, renamed away in upstream's naomi_board.c at compile time), MEM2 fallback
allocator, saves in sd:/mvc2, host_dir_list. All compile for PowerPC; the symbols still unresolved are libc, libogc,
libgcc (the final link is not run here). No audio yet. Untested on the real toolchain or Dolphin.
Controls: pad A/B/X/Y/R/L = B1-B6, Start, Z = coin, L+R+Start quits; remote sideways 2/1/B/A/+/- = B1-B6, 1+2 coin, HOME quits.

## First boot in Dolphin (2026-11-26)
Disc image found on the SD card and the game started; first crash: reads at 0x0D000000, +4, +8 (one past the 16 MB
window), PC 0x8038d454. Window raised to 32 MB (MVC2_RAM_SIZE 0x02000000); to find what reads there, run
powerpc-eabi-addr2line -f -e build-wii/mvc2wii.elf 0x8038d454 if it still happens.

## Where the first boot stopped: byte order in the host layer (2026-11-26)
Disc found, game started, then nlsndInit (snd_nl.c:284) did memcpy(aica_ram, d, size) with size read by
memcpy(&size, d + 0x54, 4): the driver blob is little-endian, the Wii big-endian, so size came out as
0x80E70000 (real: 0x0000E780). My --wrap=memcpy guard caught it (caller 0x802fe220); the old Dolphin "invalid read"
dialogs were the same copy running off the end of memory.
Disabling sound would not avoid it: nlsndInit parses the header before looking at snd_enabled().

This is the byte-order work flagged earlier: the game's own C and data tables are native on PowerPC, but data read
off the disc by the port layer is little-endian (SH-4 / x86 / ARM). Sites to audit and make endian-aware:
- memcpy(&v, ptr, 2|4) reads of disc/ROM data: snd/snd_nl.c (9), snd/aica.c, snd/arm7.c, snd/arm7_jit*.c,
  snd/snd_drv.c, nl/nl_obj.c (6), nl/nl_tex.c (3), render/rd*.c, naomi/naomi_board.c (3).
- pointer-cast reads of 16/32-bit values from game or disc data, and bit-field/struct overlays on such data.
- the AICA sound RAM and ARM7 interpreter, which assume host little-endian memory for the sound CPU's RAM.
- texel/vertex layouts in nl_tex.c and the renderers (RGB565/ARGB4444 words from the disc are LE).
Suggested approach: one helper header (le16/le32 loads, byte-swapping where the data is consumed), applied site by
site, checked by running to the next failure in Dolphin. Sound can be stubbed first (skip nlsndInit's parsing when
sound is off) to reach graphics sooner.
Also fixed this round: the MEM2 fallback allocator's room check wrapped around (lo + n); RAM window raised to 32 MB.

## Sound off for now (2026-11-28)
The AICA/ARM7 emulation is ~8000 lines that assume little-endian sound RAM, so the Wii build leaves it out
(WII_SOUND=OFF) and links wii/port/snd_silent.c: upstream's snd.h interface and the game's nlsnd* calls, all
silent no-ops. Sound comes back later with a byte-order pass over snd/*.c (see the audit list above).

## Fix log, 2026-11-30 (patches 0050-0063 and the build)
Status: pushed, built by Rob in Dolphin; "verified" marks what he saw fixed on screen.

### The big one: divide-by-zero rewrite clobbered cr7 (commit 4a1a5d6)
wii/port/divzero_as.py rewrites every divw/divwu as `cmpwi 7,rB,0 / divw / bne+ 7,1f / li rD,0` so a zero divisor
gives 0 as on the SH-4. It assumed gcc never holds a compare in cr7 across a division; gcc does. The inserted cmpwi
overwrote the held result, so branches next to divisions went the wrong way anywhere in the program. Found through
the font: twiddle_axes() took `w > h` as false for 256x128 (second square at 0) and `w != h` as true for 256x256.
Fix: `-ffixed-cr7` for every file built through the rewrite (wii/CMakeLists.txt). Needs a clean build.
Expected to touch: wide/tall twiddled textures (font halves, beams, plasma, sonic boom), tile math, timers, AI.
Not yet verified.

### Byte order: helpers that assumed a little-endian CPU
- 0056 HI_BYTE/LO_BYTE (player.h): picked the wrong byte of cg_rival etc. on big-endian. Guile's Sonic Strike flip
  waited for a flag that never came; throws read their grip from the wrong byte. Verified: grapples fixed, Guile's
  leftover sprite now disappears.
- 0057 CHAR_NO union (grp/no byte order, so char_no.w == 0x1403-style checks match), BACK_COL (argb byte order),
  Lunch Rush piece counts (word constants read as bytes).
- 0058 unswapped disc reads: pl_rot_ofs_set (rotated held player: table offsets and frame_box_no), Captain America's
  shield frames (SHL0B_00_FRAME), Silver Samurai's effect spots (ef_pos_tbl). Verified with 0056: "fixed a ton".
- 0059 texture header lists straight off the disc (system font and sprites, loading pictures, keyboard): swapped
  by thd_list_swap() in thd_load.c, with a log of each header. The pause menu now has its font.
- 0060 palettes: col_work now holds colours native (swapped in from disc in col_set/pl_char.c copies, back out to
  nlSetPaletteData). Fixes colour sums: darkening (trans_flag 2), the red flash 0xff00 (was transparent),
  alpha tricks in s_pl08/s_pl12/s_pl19/pls14_02, Amingo's appear table.
- 0061 STrPrint/STrPrint2: the board's stack-walking VA_START replaced by stdarg on PowerPC ("0P PAUSE" -> "1P").

### Float to unsigned (0064)
The SH-4 turns a float into an unsigned through a signed int, so a negative value wraps to a huge one; PowerPC gcc
gives 0. Three range checks relied on the wrap: Wolverine's and Bone Wolverine's throw position snap
(`( Uint32 )( dx + 1.0f ) > 2`, s_pl07/s_pl39) and Abyss 3's win check (s_pl1a). Now cast through Sint32.
-Wfloat-conversion found no implicit ones.

### Audited and found fine
Effect animations (EF_CG swaps), CPU tables (0025/0027), AI byte reads of tlocal (byte structs), model draw flags,
ef_no, BCD score, VMU, sound RAM (SND_LD* helpers), dc_adx/dc_gd/dc_image (byte-built values), nl_obj, nl_tex texels
and palettes, sprite-set buffers (built natively).

### Diagnostics added (remove when done)
0050 stuck line, 0052 cgraw, 0054 anim walk (whole animation of a stuck player), 0059 thd header log,
0062 font half check (tex check), 0063 twiddle table self-check. 0047 debug tile tints removed 2026-11-30.
Macro (`macro = hurricane` in mvc2.cfg, patch 0055 + main_wii.c): B fires Guile's Sonic Hurricane directly for
the human-controlled Guile with a bar; B no longer punches while it's on. Not yet seen working.

### Verified 2026-11-30 (build before the cr7 fix)
Toxic Blast (Cable) works; menus readable; Ryu's specials fixed; Ruby Heart's bugs gone.

### Memory after a match (2026-11-30)
Mode menu labels drawn as flat bars after quitting a match: "textures: no memory" even for 128-byte textures; MEM2
went from 29 MB at boot to 3 KB. host_try_malloc now falls back to MEM2 for any size (was 4096 up only), and the GX
texture pool is 8 MB (was 12; about 7 MB is the most seen in use). Not yet verified.

### Translucent layers drawn in the wrong order (2026-11-30)
The select screen's "Recommend!" bubble had its plate drawn over part of its text: the PowerVR sorts translucent
polygons per pixel, rd_gx per triangle by mean 1/w, and two parallel layers 0.1 apart cross over. rd_gx now draws a
depth-only pre-pass of the translucent list (normal alpha blend only, texels with alpha >= 248), so what is behind a
solid texel fails the depth test in the sorted pass. Additive blends and soft edges unchanged. Not yet verified;
costs a second submission of the translucent list.

Result: the plate no longer covered the text, but the letters came out dotted (screenshot 2026-11-30): the text sits
within a few depth steps of the plate, and the 24-bit depth (and the ortho vs perspective paths) decide those pixels
either way. Second change: translucent and punch-through triangles are drawn ZBIAS (2e-6 of the frame's depth range)
nearer than opaque ones, the pre-pass the same amount farther than the layers after it (zmode in rd_gx.c). The same
flicker is the suspect for a stage's hill (orange-haze overlay) changing between hazed, green and teal. Unverified.

Third attempt (the bias left the left half of "Recommend!" hidden, hill still changing): the plate and its text are at
one depth on the PowerVR and drawn in the order sent; rd_gx sorted by the exact mean 1/w, so float noise flipped
triangles of the plate in front of the text, and any depth pre-pass (which lets the noise decide too) made it worse.
Now the translucent sort key is the mean 1/w in steps of 5e-4 of the frame's range (same step = order sent), and the
pre-pass is compiled out (#if 0). The bias stays. The hill is probably two layers (hill, haze) flipping the same way.

### Verified 2026-11-30 (later)
Plasma balls work.

### Still open
- Cyclops's Mega Optic Blast (screenshots 2026-11-30): the beam drawn with rectangular pieces missing (stage shows through,
  or a lone white block), and the rank screen's plasma tunnel with a white "wall" where its near polygons should be. Both
  look like geometry not drawn. rd_gx.c diag_frame() and a wide-1/w-range log (lines starting "diag:") were added to see
  whether triangles are dropped (z <= 0 or off-screen numbers) or the frame's depth range collapses. Remove afterwards.
- Hill in an orange-sky stage with an arch: shows hazed, bright green, dark green or teal at different moments
  (long-standing). Suspected depth fighting with its haze layer (see above); if it persists, look at the palette line.
- Guile's stuck Sonic Hurricane: not re-tested since 0056.
- Disc-read stalls, Cyclops beam, ranking screens drawn twice, rare sound spike, round-3 crash, fog in rd_gx,
  remove seek_test from start_wii.c.
- Paused: channel WAD (wii/channel), CD-remaster music swap.

Verified 2026-11-30 (latest): rank-screen plasma tunnel fixed (near-clipped triangles were dropped by sane(); now cut to the screen edges in clip_far_tris, in doubles). Far hill colour flicker fixed (bucketed sort). Still open: Cyclops Mega Optic Blast beam pieces, Magneto's cape drawn over his body (try mvc2.cfg "zbias = 0").

2026-11-30: sprites drawn in the wrong order (Iron Man over his Proton Cannon, Magneto's cape over him, likely the Cyclops beam
and the Desert attract shapes) came from 97173da's sort buckets: zrange * 5e-4 is ~0.005 when a 3D stage is in the frame, while
sprite priorities are ~2e-4 apart in 1/w, so all sprites shared a bucket and went in submission order. Not byte order: prio is a
byte copied whole from the frame data. Fixed log buckets (2.6e-6) then split "Recommend!" again (the game steps layers 0.001 apart); now runs: depths within 0.5% of a run's first are one layer, in order sent (SORT_TOL).

2026-11-30: disc reads. The Wii reads every game file through track 3 of the .bin (1.18 GB), and it read them all through one
FILE. libfat seeks forward from a handle's cluster but walks the whole cluster chain from the file's start to seek back, so each
switch between the music stream and a load cost a walk of up to ~36k FAT links. Patch 0065: four unbuffered handles, each read
taking the one nearest behind it (a test of 100 interleaved reads: 3 seeks), and 128 KB steps under the lock (was 64 KB).
Untested on the Wii. Seen in the same log: frames that miss vsync are not disc (disc reads 0) but game ~5 + sound ~2.5 +
draw ~10 ms, just over 16.7.

2026-11-30: a5747a5's 0.5% runs brought Magneto's cape back over him: each part of a sprite is 0.001 farther on z than the one
before (sprite.c spr.z += 0.001), ~1e-5 of the depth at z ~100, so 0.5% merged body and cape into sent order. "Recommend!"
had only part of its text covered, so its plate and text are one depth apart by float noise. SORT_TOL is now 4e-6: noise
merges, sprite parts sort by depth. Unverified.
Wii test of 4e0aa00: cape right, "Recommend!" still wrong. The select screen's bubble is a model (obj_dm01), plate and text
coplanar layers on a tilted plane, so per-triangle mean 1/w differs by position (not float noise). Now two tolerances:
sprites 4e-6 (cape), model triangles 0.5% (Recommend, hill/haze). Unverified.
2026-11-30 (user): no round-3 crash since the early fix, and Guile's Sonic Hurricane no longer sticks in any playthrough. Both closed.
2026-11-30: user: depth and cape fixed (Wii). Builds since the depth work run slow on the Wii: drawing 6-9 ms a fight frame and
23-116 of 600 frames over budget, against 3.8 ms and 0-2 in the 02:40 log. draw_list_sorted now sorts by radix (3 passes of 11
bits) and a counting sort by layer on buffers made once, instead of two qsorts and a malloc a frame. If still slow, next
suspect: near-clipped stage triangles now drawn (were dropped before 6463cd6), GPU fill.
2026-11-30 (Wii log 18:45): the 300-400 ms "draw" frames at 3101-3133 were four snapshots (snap01-04.bmp: the right stick pushed during Ruby Heart's hyper triggers snap_req, BMP writes to the SD card). Snapshots are now off unless mvc2.cfg has "snapshots = on". The far-hill colour flicker came back with the relative sort (0.5% of a far hill's tiny 1/w is nothing; the old fix merged by 5e-4 of the frame range): model triangles now merge within max(0.5% of depth, 5e-4 of the frame range); sprites stay 4e-6 relative. Unverified.
2026-11-30 12:05: special attacks broken again by f3c093a/e0a98cf: effects are models drawn with the view matrix (RD_SCENE), and the 0.5% / frame-range tolerance merged them into sent order. Tolerance now by origin: sprites and scene models at character depth 4e-6 (by depth); only RD_FRONT models (lists 11, 13: the menus, "Recommend!") 0.5%; only RD_SCENE models farther than 1/w 4e-3 (the stage's hill and haze) the frame-range step.
2026-11-30 12:20 (Wii log, 8 x 600 frames): drawing per frame clip 0.4-0.8 ms, range+setup 0.3-0.7, opaque 0.4-1.9 (500-2100 tris), translucent 0.4-6.1 ms (300-3570 tris: 1.7-5 us a triangle). The state changes dominate: every tile of a sprite is its own texture. apply_state now sends TEV, depth, blend and alpha-test setup only when it differs from the last sent (ff_key); a new texture alone sends only the texture and palette.
2026-11-30 12:40: model groups. Patch 0066 marks each model group's triangles in nl_obj.c (rd_gx_group(1/0) around a group's primitives, Wii builds only); rd_gx.c keeps the translucent list's group ranges per frame. With mvc2.cfg "snapshots = on", the snapshot chord now also writes trans%02d.bin (rd_gx_dump_trans: the frame's translucent triangles, states, groups, big-endian) beside snap%02d.bmp, to study the sort offline against the exact per-pixel order before changing draw_list_sorted again. The sort itself is unchanged.
2026-11-30 12:45 (Wii log, 901bfab): translucent drawing unchanged at 5.4-6.1 ms for ~3200-3570 triangles, and 3.4-3.6 ms for ~450 (7-8 us each): not the GX setup, so likely the GPU's fill of large blended layers (the FIFO is 256 KB, a frame sends ~300 KB). The clip and 1/w-range passes are now one pass over the lists (clip_far_tris takes the range of what it leaves); rd_gx time lines also log "waiting for the GPU" (us the CPU blocked in GX_WaitDrawDone at a frame's start).
2026-11-30 13:20: the translucent sort, rebuilt from data. 27 frames dumped on the Wii (trans01-27.bin; select screen, fights, two stages) scored against the exact per-pixel order (wii/tools/trans_order.py, ties = sent order): sent order 361644 misordered pixels of 466894 multi-layer ones, the runs-of-depth rule (tolerances by origin) 65510, exact mean 1/w 12504, the new wii/port/rd_order.c 6249. The tolerance rule merged every triangle in a depth window into sent order, unrelated ones too; the new one keys each triangle by its largest on-screen 1/w and merges only model groups that are planar and coplanar (the plate and text of "Recommend!") into one key. What is left is mostly additive layers (order-free) and two crossing floor shadows. The last log also showed ZL+ZR was pressed in play (27 snapshots: each freezes the game, and 24 s stalls came late in that run); the snapshot chord should move off the game's buttons.
2026-11-30 17:05: user-confirmed on the real Wii (build 36d7318): "Recommend!", Ruby Heart's chest ghosts, Cosmic Smash, special attacks, stages and Magneto's cape all correct; no hitching felt in fights. Log: 0.3-3% of fight frames over 16.7 ms (single frames), average ~11 ms. The fight cost was ~120 sprite tile textures reconverted a frame (the game really rewrites them: a content hash never matched); whole-tile fast paths and dropping per-conversion logging fixed most of it. Left: per-texture fixed cost (~14 us each, unknown), diagnostic cleanup.
