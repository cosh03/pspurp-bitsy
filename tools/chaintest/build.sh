#!/bin/bash
# Build host side (moonfall): EBOOT.PBP + import-table check. From the laptop: ../../sync.sh first
# (rsyncs the repo), then ssh moonfall "bash -c 'cd ~/psp-easyrpg/bitsy-psp/tools/chaintest && ./build.sh'"
set -e
cd "$(dirname "$0")"
export PSPDEV=${PSPDEV:-$HOME/psp-easyrpg/tc/pspdev}
export PATH=$PSPDEV/bin:$PATH
make
rm -rf .chk && mkdir .chk && (cd .chk && unpack-pbp ../EBOOT.PBP >/dev/null)
python3 ../check-imports.py .chk/DATA.PSP psp-objdump | tail -3
ls -l EBOOT.PBP
