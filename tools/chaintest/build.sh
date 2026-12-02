#!/bin/bash
# Build host side: EBOOT.PBP + import-table check. From the laptop: ../../sync.sh first
# (rsyncs the repo), then on the build host: tools/chaintest/build.sh in its copy of the repo
set -e
cd "$(dirname "$0")"
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
[ -f "$ROOT/local.env" ] && . "$ROOT/local.env"
export PSPDEV=${PSPDEV:-/usr/local/pspdev}
export PATH=$PSPDEV/bin:$PATH
make
rm -rf .chk && mkdir .chk && (cd .chk && unpack-pbp ../EBOOT.PBP >/dev/null)
python3 ../check-imports.py .chk/DATA.PSP psp-objdump | tail -3
ls -l EBOOT.PBP
