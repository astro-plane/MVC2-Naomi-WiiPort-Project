# MVC2-Naomi-WiiPort-Project

Class project (computer engineering): port *Marvel vs. Capcom 2* to the Nintendo Wii.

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

See [NOTES.md](NOTES.md) (findings and spikes) and [DESIGN_RENDERER.md](DESIGN_RENDERER.md) (GX renderer plan).
The Wii skeleton in `wii/` boots in Dolphin with video (480i/480p and 240p), controller input, SD card access and
frame timing. The game itself does not run yet.

## What is mine, and what is not

- Not mine: everything under `upstream/` (the decompilation, the ports, the tools), by its author, and the game itself
  and its names, which belong to Capcom and Marvel.
- Mine: `wii/` (Wii front end), `tools/` (the spike scripts), `NOTES.md`, `DESIGN_RENDERER.md`.
- AI help: this project was worked on with Claude (Anthropic), and upstream says it was written with Claude too.
  Say so in any report, and check the course's policy.

## License

AGPL-3.0, the same as upstream (see `LICENSE`). If you distribute this or let others use it over a network, you must
offer the corresponding source under the same license.
