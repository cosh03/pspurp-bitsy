# bitsy-psp

Native PSP player for Bitsy games (C, pspsdk + sceGu, no SDL). Supports Bitsy 6.x and 7.x/8.x data
(behaviour follows the 6.1 and 8.7 engines respectively; chosen by `! VER_MAJ` / the version comment).

- `src/bitsy.c` core: world parser, movement, items, exits (+ exit dialogs, transition effects),
  endings, dialog script (6.x and 8.x parsers; `{pg}` `{exit}` `{end}` `{pal}` `{ava}` `{tune}` `{blip}`,
  closing effect tags, `{clr n}`), dialog box, tune + blip sound player and a 2-channel pulse synth.
  Renders 256x256.
- `psp/main.c` PSP front end (writes `bitsy.log`: audio status/underruns every 30 s);
  `psp/audio.c`: decoder thread streams optional `music.mp3` through sceMp3 into a 2 s PCM ring, output
  thread (above the game) mixes the Bitsy synth on top and feeds the SRC channel in 2048-frame blocks.
- Start modes: standalone (game files next to the EBOOT) or the PSPURP launch protocol: argv[1] = game
  folder (`game.bitsy`, `font.txt` else the player's `fonts/ascii_small.txt`, `music.mp3`, `psp.ini` else
  the player's, `bitsy.log` written there), argv[2] = EBOOT to chain-load on quit (`psp/psp_exec.c`,
  kernel_functions.prx; "none" = XMB). Quit = HOME or L + R + Start.
  `tools/chaintest/` is a launcher stand-in for testing that chain (see its README).
- `psp.ini` next to the EBOOT (optional): `hold_delay_ms` (PSP default = repeat time, i.e. continuous
  walking; Bitsy's own value is 500), `hold_repeat_ms` (150),
  `music_volume` (70), `sound_volume` (100).
- `host/host_main.c` headless harness (scripted input, PPM shots, WAV of the synth, PPSSPP step lists).
- `tools/extract.py game.html outdir` writes `game.bitsy` + `font.txt` (+ `music.mp3` when the page
  autoplays an MP3). Game data, fonts and music are not part of this repo (`data/` is ignored).
- Build: `./sync.sh` (laptop: rsync to the build host + `build.sh` there, import-table check);
  `tools/kit.sh` builds one EBOOT per game in `data/<game>/`.
- `tools/route.sh` (In the Pines) and `tools/route-mountain.sh` (The Mountain) play test routes.
  `test/tune-test.bitsy` is a tiny own test game with a tune.

Missing: drawings inside text (`{drwt}` ...), `{property}`/locked exits and endings, sprite walking
paths, right-to-left text, LOREZ text mode, custom fonts in the game data are untested.
