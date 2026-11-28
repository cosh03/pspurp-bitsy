# bitsy-psp

Native PSP player for Bitsy 6.x games (C, pspsdk + sceGu, no SDL). Early/quick version.

- `src/bitsy.c` core (world parser, movement, items, exits, endings, dialog script subset,
  dialog box, renders 256x256), behaviour follows the Bitsy 6.1 engine.
- `psp/main.c` PSP front end; `host/host_main.c` headless harness (scripted input, PPM shots).
- `tools/extract.py game.html outdir` writes `game.bitsy` + `font.txt` (put next to EBOOT.PBP).
  Game data and fonts are not part of this repo.
- Build: `./sync.sh` (laptop: rsync to the build host + `build.sh` there, import-table check).
- `tools/route.sh` plays a test route in the harness and writes a PPSSPP step list.

Missing: exit transition effects, sprite paths, drawings in text, RTL text, custom fonts
beyond the BITSY FONT text format, sound/tunes (Bitsy 7+), Bitsy 7/8 features.
