#!/bin/bash
# Build-host side: one EBOOT per game (title + icon) into out/kit/PSP/GAME/<Folder>/ with its data.
# Usage: tools/kit.sh  (games: data/pines -> InThePines, data/mountain -> TheMountain)
set -e
cd "$(dirname "$0")/.."
build() { # dir folder title
	rm -f EBOOT.PBP PARAM.SFO
	ICON0=data/$1/ICON0.PNG ./build.sh PSP_EBOOT_TITLE="$3" | tail -2
	local G=out/kit/PSP/GAME/$2
	rm -rf "$G"; mkdir -p "$G"
	cp EBOOT.PBP data/$1/game.bitsy data/$1/font.txt "$G/"
	[ -f data/$1/music.mp3 ] && cp data/$1/music.mp3 "$G/"
	ls -la "$G"
}
build pines InThePines "In the Pines"
build mountain TheMountain "The Mountain"
