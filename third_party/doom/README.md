# Doom on LeptOS

The Doom engine as **doomgeneric** (<https://github.com/ozkl/doomgeneric>,
GPL-2.0: `LICENSE`), unmodified: its platform code is six functions, and
LeptOS's are in `src/user/apps/doom`. The other platforms' files are left
out. `src/user/mk/doom.mk` builds it, `src/packs/doom` packs it.

**The game data (a WAD file) is not in this repository, nor in the ISO.**
It is not under the engine's licence. Whoever plays puts their own file in
`~/.local/share/doom` (or `/usr/local/share/doom`, for every user):
`doom1.wad` (id Software's shareware episode), `doom.wad`, `doom2.wad`,
`plutonia.wad`, `tnt.wad`, or Freedoom's `freedoom1.wad`, `freedoom2.wad`
or `freedm.wad`. With several there, the first of `wads[]` in `doom.c` is
played; `applaunch doom -iwad FILE` takes another.
