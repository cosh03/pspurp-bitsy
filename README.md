<p align="center"><a href="https://github.com/cosh03/pspurp"><img src="https://raw.githubusercontent.com/cosh03/pspurp/main/assets/brand/pspurp-logo-horizontal-2x.png" width="568" alt="PSPURP – PSP Ultimate Revival Project"></a></p>

# PSPURP – Bitsy Player for PSP

**Bitsy on PSP: a native Bitsy game player for custom firmware PSP homebrew – Bitsy 6.x, 7.x and 8.x games
with dialog, endings, exits, tunes, blips and MP3 music, written in C for the PSP.**

Website: https://pspurp.quire-studio.com · App: [cosh03/pspurp](https://github.com/cosh03/pspurp)

## What it is

A clean-room C reimplementation of the [Bitsy](https://bitsy.org) engine (C, pspsdk + sceGu, no SDL, no browser).
It reads the Bitsy game data that the Bitsy editor embeds in its HTML export. The PSPURP app extracts that data
from an `.html` file (also from itch.io "made with Bitsy" downloads) and the launcher starts it with the shared
player in `PSP/GAME/PSPURP/players/bitsy/`.

Behaviour follows the official Bitsy 6.1 and 8.7 engines, picked by `! VER_MAJ` / the version comment.

## How it works

Native PSP player for Bitsy games (C, pspsdk + sceGu, no SDL). Supports Bitsy 6.x and 7.x/8.x data
(behaviour follows the 6.1 and 8.7 engines respectively; chosen by `! VER_MAJ` / the version comment).

- `src/bitsy.c` core: world parser, movement, items, exits (+ exit dialogs, transition effects),
  endings, dialog script (6.x and 8.x parsers; `{pg}` `{exit}` `{end}` `{pal}` `{ava}` `{tune}` `{blip}`,
  closing effect tags, `{clr n}`, drawings in text `{drwt}` `{drws}` `{drwi}` / 6.x `{printTile}`
  `{printSprite}` `{printItem}`, `{property locked}` on exit and ending dialogs), `FONT` / `DEFAULT_FONT`
  custom fonts, `TEXT_DIRECTION RTL` (with Bitsy's Arabic shaping), the LOREZ text mode
  (`! TXT_MODE 1`), dialog box, tune + blip sound player and a 2-channel pulse synth.
  Renders 256x256.
- `psp/main.c` PSP front end (writes `bitsy.log`: audio status/underruns every 30 s);
  `psp/audio.c`: decoder thread streams optional `music.mp3` through sceMp3 into a 2 s PCM ring, output
  thread (above the game) mixes the Bitsy synth on top and feeds the SRC channel in 2048-frame blocks.
- Start modes: standalone (game files next to the EBOOT) or the PSPURP launch protocol: argv[1] = game
  folder (`game.bitsy`, `font.txt` else the player's `fonts/<DEFAULT_FONT>.txt` or `fonts/ascii_small.txt`
  (a `FONT` block in the game data needs no file), `music.mp3`, `psp.ini` else
  the player's, `bitsy.log` written there), argv[2] = EBOOT to chain-load on quit (`psp/psp_exec.c`,
  kernel_functions.prx; "none" = XMB). Quit = HOME or L + R + Start.
  `tools/chaintest/` is a launcher stand-in for testing that chain (see its README).
- `psp.ini` next to the EBOOT (optional): `hold_delay_ms` (PSP default = repeat time, i.e. continuous
  walking; Bitsy's own value is 500), `hold_repeat_ms` (150),
  `music_volume` (70), `sound_volume` (100).
- `host/host_main.c` headless harness (scripted input, PPM shots, WAV of the synth, PPSSPP step lists).
- `tools/extract.py game.html outdir` writes `game.bitsy` + `font.txt` (+ `music.mp3` when the page
  autoplays an MP3). Game data, fonts and music are not part of this repo (`data/` is ignored).
- `tools/route.sh` (In the Pines) and `tools/route-mountain.sh` (The Mountain) play test routes.
  `test/tune-test.bitsy` is a tiny own test game with a tune.

## Part of PSPURP

PSPURP (PSP Ultimate Revival Project) turns a custom-firmware PSP into a home for indie and retro games: the
desktop app imports games, converts them for the PSP and syncs them to the Memory Stick; the PSP side is a cover
launcher plus one player per engine. Website: **https://pspurp.quire-studio.com**

| Component | Repo |
|---|---|
| Desktop app (Windows/Linux) | [cosh03/pspurp](https://github.com/cosh03/pspurp) |
| PSP cover launcher | [cosh03/pspurp-launcher](https://github.com/cosh03/pspurp-launcher) |
| HOME-menu plugin (PRO/ARK) | [cosh03/pspurp-menu](https://github.com/cosh03/pspurp-menu) |
| RPG Maker 2000/2003 (EasyRPG Player fork) | [cosh03/pspurp-easyrpg, branch psp-pspurp](https://github.com/cosh03/pspurp-easyrpg/tree/psp-pspurp) |
| PICO-8 (FAKE-08 fork) | [cosh03/pspurp-pico8, branch psp](https://github.com/cosh03/pspurp-pico8/tree/psp) |
| TIC-80 | [cosh03/pspurp-tic80](https://github.com/cosh03/pspurp-tic80) |
| LÖVE (love2d) | [cosh03/pspurp-love](https://github.com/cosh03/pspurp-love) |
| Bitsy | [cosh03/pspurp-bitsy](https://github.com/cosh03/pspurp-bitsy) |
| Adventure Game Studio (AGS fork) | [cosh03/pspurp-ags, branch psp](https://github.com/cosh03/pspurp-ags/tree/psp) |
| GBA/GB/GBC/NES via RetroArch | [cosh03/pspurp-retro](https://github.com/cosh03/pspurp-retro) |
| PSPLink fork (USB debugging) | [cosh03/pspurp-psplink, branch pspurp](https://github.com/cosh03/pspurp-psplink/tree/pspurp) |
| Community backend | [cosh03/pspurp-community](https://github.com/cosh03/pspurp-community) |

Most people never build this repo themselves: the [PSPURP app](https://github.com/cosh03/pspurp/releases) ships a
tested binary and installs it on the Memory Stick.

## Status and compatibility

- **Real hardware (PSP Street E1000):** "In the Pines" (Bitsy 6.x) plays from title to ending; "The Mountain"
  (Bitsy 8.x, MP3 music) plays with music after the audio-thread rework; sleep/resume keeps the music.
- **Emulator:** full scripted playthroughs in PPSSPP (`tools/route.sh`, `tools/route-mountain.sh`).
- Bitsy is a big family of hand-edited HTML exports and hacks: games that rely on JavaScript hacks (not the
  Bitsy data) will not behave as in the browser.

- Feature test games in `test/` (`feat8.bitsy`, `feat8-lorez.bitsy`, `feat6.bitsy`, `font8.bitsy`): drawings in
  text, locked exits/endings, LOREZ, a custom 8x10 font with CHAR_SIZE/OFFSET/SPACING, RTL + Arabic shaping.

Sprite `walkingPath` (6.x `moveSprites`) is not ported: the 6.x engine never fills it (left over from an old
click-to-walk feature), so no game data can drive it.

## Building

Requirements: the [pspdev toolchain](https://github.com/pspdev/pspdev) and Python 3.

```sh
export PSPDEV=/path/to/pspdev PATH=$PSPDEV/bin:$PATH
./build.sh            # EBOOT.PBP + import-table check (ICON0=<png> for a custom icon)
```

`./sync.sh` is the maintainer's wrapper that builds on a separate Linux build host. `tools/kit.sh` builds one EBOOT
per game in `data/<game>/` (your own extracted games; `data/` is git-ignored).

## Testing

- **Host harness** (`host/host_main.c`): headless runs with scripted input, PPM screenshots, WAV of the synth and
  PPSSPP step lists; `tools/route.sh` finds a full route through a game by BFS.
- **PPSSPP:** the route scripts write a PPSSPP step list (`out/route.steps`) that an xdotool-driven PPSSPP rig
  replays; `tools/chaintest/` is a launcher stand-in that checks the start/return chain.
- **Real hardware:** `bitsy.log` in the game folder (audio status and underruns every 30 s, exit reason);
  `./build.sh SUSPEND_TEST=1` adds a fake-suspend combo for sleep tests.

## Based on / credits

- [**Bitsy**](https://bitsy.org) by Adam Le Doux – the game maker and engine this player reimplements
  ([source](https://github.com/le-doux/bitsy), MIT). No Bitsy source code is copied; the official 6.1 and 8.7
  engines were used as the behaviour reference. Bitsy's default font (`ascii_small`) is installed by the app.
- [pspdev / PSPSDK](https://github.com/pspdev/pspsdk) (BSD); MP3 decoding by the PSP's own `sceMp3` library.
- Games belong to their authors: none are included here, and `tools/extract.py` is for games you have the right to
  play.

## License

MIT – see [LICENSE](LICENSE). Copyright (c) 2026 PSPURP contributors.
