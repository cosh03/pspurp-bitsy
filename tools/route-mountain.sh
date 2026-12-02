#!/bin/bash
# Full playthrough of The Mountain (Bitsy 8.7) in the host harness; writes out/route-mountain.steps
# (PPSSPP step list for tools/play.sh) and out/mountain.wav (the synth output). Run on the build host.
cd "$(dirname "$0")/.." && gcc -O1 -g -Wall -Wno-misleading-indentation -fsanitize=address,undefined -o host/bitsy-host host/host_main.c src/bitsy.c -lm && mkdir -p out/mountain
export ASAN_OPTIONS=detect_leaks=0 BITSY_EMU_STEPS=out/route-mountain.steps BITSY_WAV=out/mountain.wav
./host/bitsy-host data/mountain/game.bitsy data/mountain/font.txt out/mountain \
  w:2600 s:01-title a a w:800 s:02-first-room \
  T:3 w:2500 s:03-dialog-pg a w:2500 a w:2500 a w:2500 a w:2500 a w:2500 a w:2500 a w:3500 untiltr w:700 s:04-wave-transition skip w:500 s:05-sky \
  t:4 w:300 s:06-home1 t:6 \
  T:5 w:300 s:07-computer-blip w:900 s:08-computer-dialog skip \
  T:8 w:2500 s:09-phone-locked skip t:7 t:8 w:300 s:10-phone \
  t:9 t:b t:a t:c t:d w:300 s:11-outside t:e w:300 s:12-act2 \
  t:f t:g w:300 s:13-act2-home t:i \
  go:12,12 w:300 s:14-act2-outside t:j t:k w:300 s:15-act3-sky t:m \
  w:300 s:16-hearts t:n t:o t:p t:q w:300 s:17-act3-home \
  go:12,12 t:l t:t t:u t:v t:w t:x w:300 s:18-act4-home go:12,12 t:z t:10 w:300 s:19-act5-sky \
  t:11 t:12 w:300 s:20-act6 T:13 w:2600 s:21-last-dialog \
  a w:3000 s:22-last-page pressuntil w:500 s:23-ending-screen a w:2800 s:24-title-again
