#!/bin/bash
# Full playthrough of In the Pines (title -> ending -> restart) in the host harness; also writes the
# matching PPSSPP step list to out/route.steps (for tools/play.sh). Run on the build host.
cd "$(dirname "$0")/.." && gcc -O1 -g -Wall -Wno-misleading-indentation -fsanitize=address,undefined -o host/bitsy-host host/host_main.c src/bitsy.c -lm && mkdir -p out/host
export ASAN_OPTIONS=detect_leaks=0 BITSY_EMU_STEPS=out/route.steps
./host/bitsy-host data/pines/game.bitsy data/pines/font.txt out/host \
  w:3600 s:01-title a a w:800 s:02-first-room \
  go:9,13:talk w:3000 s:03-dialog-dog skip \
  go:14,7 s:04-before-exit go:15,7 w:400 s:05-after-exit \
  go:14,5:talk w:1800 s:06-dialog-oldman skip \
  go:4,15 go:7,10:talk w:2500 s:07-dialog-frog skip \
  go:7,0 go:13,5 skip go:15,5 skip \
  go:10,12 go:11,12 go:12,12 go:13,12 go:14,12 go:15,12 s:08-horse \
  go:4,13 skip go:10,11 skip go:15,9 w:300 s:09-willie \
  go:7,9 skip go:8,9 skip w:300 s:10-dead-willie \
  go:9,9:talk w:3200 s:11-ending a w:600 s:12-after-ending a w:1500 s:13-title-again
