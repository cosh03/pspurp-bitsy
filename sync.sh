#!/bin/bash
# Laptop side: rsync to moonfall, build there, fetch EBOOT back. Never build or emulate on the laptop.
set -e
R=$(cd "$(dirname "$0")" && pwd)
H=moonfall@10.77.0.2; D=psp-easyrpg/bitsy-psp
rsync -az --exclude .git --exclude '*.o' --exclude '*.d' --exclude '*.elf' --exclude '*.PBP' --exclude .chk --exclude out "$R/" $H:$D/
ssh $H "bash -c 'cd ~/$D && ./build.sh VERSION=$(git -C $R rev-parse --short HEAD)+ $*'" 2>&1 | grep -v '^psp-gcc' | tail -30
rsync -az $H:$D/EBOOT.PBP $H:$D/bitsy.elf "$R/"
