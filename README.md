# MVC2-Naomi-WiiPort-Project
A port of *Marvel vs. Capcom 2* to the Nintendo Wii.

This builds on [gibletto/mvc2-naomi-dc](https://github.com/gibletto/mvc2-naomi-dc), an AGPL-3.0 decompilation of the game
with PC, 3DS, PSP and MiSTer ports. That project is included here, unmodified, as the git submodule `upstream/`; the
work in this repository is the Wii port around it (see "What is mine" below).

## Getting it

    git clone --recurse-submodules https://github.com/astro-plane/MVC2-Naomi-WiiPort-Project.git
    # or, in an existing clone:  git submodule update --init

## Game data

No game data is included or ever committed (ROMs, disc images, assets, Sega SDK files). You need your own copy of the
game, as upstream describes. `.gitignore` keeps common ROM and disc formats out of git.

## Status

Playable on a real Wii from the USA Dreamcast disc: fights, menus, sound and music. Fights run at or near 60 fps (in
the last measured logs, 1 to 4 frames in 600 went over budget, in the heaviest supers). Findings are in
[NOTES.md](NOTES.md), the renderer's design in [DESIGN_RENDERER.md](DESIGN_RENDERER.md).

## Building

### What you need

- macOS or Linux with `git`, `cmake` (3.20 or newer), `ninja` and `python3`.
- [devkitPro](https://devkitpro.org/wiki/Getting_Started) with the Wii tools installed in `/opt/devkitpro`:
  `sudo dkp-pacman -S wii-dev` (devkitPPC, libogc, libfat).
- Your own *Marvel vs. Capcom 2* USA Dreamcast disc, dumped as `.cue` + `.bin`.

### Disc version used

Developed and tested with the **USA Dreamcast release**, dumped as *Marvel vs. Capcom 2 (USA)* (`.cue` + `.bin`, the
Redump name). Its `1ST_READ.BIN` is 1,809,817 bytes, which the game's log prints at start
(`1ST_READ.BIN in the image: found, lba 548116, 1809817 bytes`). Other regions and revisions are untested: the port's
patches and tables are made for this one.
- An SD card (FAT32) and a Wii with the Homebrew Channel.

### Build for a real Wii

    git clone --recurse-submodules https://github.com/astro-plane/MVC2-Naomi-WiiPort-Project.git
    cd MVC2-Naomi-WiiPort-Project
    bash wii/tools/wiibuild.sh

The script updates the checkout, applies the patches in `wii/patches/` to `upstream/`, builds in `build-wii-real/`, and
puts `boot.dol`, `meta.xml` and `icon.png` in `~/mvc2-wii/wii-sd/apps/mvc2/`. If an SD card named `WII SD` is mounted
(macOS), it copies them to the card too. It prints `built <commit>` when done. The first build takes a while; later
ones only rebuild what changed. On a failure it prints the first error.

`bash wii/tools/run.sh` builds the same thing for the Dolphin emulator instead.

### SD card layout

    apps/mvc2/boot.dol, meta.xml, icon.png     (from the build)
    mvc2/disc/Marvel vs. Capcom 2 (USA).cue     (your disc dump, with its .bin files beside it)
    mvc2/mvc2.cfg                               (optional settings, below)

Start it from the Homebrew Channel. The game writes `mvc2/mvc2.log` each run (useful when reporting a problem).

### Controls

Classic Controller or GameCube pad. HOME (or L+R+START on the pad) quits. Z on the pad, or 1+2 on the remote, adds a
coin. MINUS on the Classic Controller (L+R+Z on the pad) saves a snapshot (`snapNN.bmp`) beside the log.

### mvc2.cfg

One `key = value` per line; all optional.

| Key | Effect |
|---|---|
| `video = 240p` | 240p output instead of 480i/480p |
| `snapshots = off` | turns the snapshot button off |
| `sndnative = 0` | runs the sound driver on the emulated ARM CPU instead of as native C (slower; for comparison) |
| `reader = off` | reads the disc on the game's thread instead of a background thread |

### Profiling build

    WII_PROFILE=ON bash wii/tools/wiibuild.sh
    # play a minute, copy mvc2/mvc2.log from the card to ~/mvc2-wii/, then:
    bash wii/tools/profsyms.sh

samples the game's functions every millisecond and names the busiest ones. It runs a little slower; build again
without `WII_PROFILE=ON` for the normal version.

## What is mine, and what is not

- Not mine: everything under `upstream/` (the decompilation, the ports, the tools), by its author, and the game itself
  and its names, which belong to Capcom and Marvel.
- Mine: `wii/` (Wii front end), `tools/` (the spike scripts), `NOTES.md`, `DESIGN_RENDERER.md`.
- AI help: this project was worked on with Claude (Anthropic), and upstream says it was written with Claude too.
  Say so in any report, and check the course's policy.

## License

AGPL-3.0, the same as upstream (see `LICENSE`). If you distribute this or let others use it over a network, you must
offer the corresponding source under the same license.
