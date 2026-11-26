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
