#!/bin/bash
# Build host side (BUILD_HOST): EBOOT.PBP + import-table check. Usage: build.sh [make args]
set -e
cd "$(dirname "$0")"
ROOT=$(cd "$(dirname "$0")" && pwd)
[ -f "$ROOT/local.env" ] && . "$ROOT/local.env"
export PSPDEV=${PSPDEV:-/usr/local/pspdev}
export PATH=$PSPDEV/bin:$PATH
ICON=; [ -f "${ICON0:-data/pines/ICON0.PNG}" ] && ICON="PSP_EBOOT_ICON=${ICON0:-data/pines/ICON0.PNG}"
nice -n 19 make -j${JOBS:-4} $ICON "$@"
rm -rf .chk && mkdir .chk && (cd .chk && unpack-pbp ../EBOOT.PBP >/dev/null)
python3 tools/check-imports.py .chk/DATA.PSP psp-objdump | tail -5
ls -l EBOOT.PBP
