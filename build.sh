#!/bin/bash
# build host: build pspurp_menu.prx, run the host tests
set -e
cd "$(dirname "$0")"
ROOT=$(cd "$(dirname "$0")" && pwd)
[ -f "$ROOT/local.env" ] && . "$ROOT/local.env"
export PSPDEV=${PSPDEV:-/usr/local/pspdev}
export PATH=$PSPDEV/bin:$PATH
make -s clean >/dev/null 2>&1 || true
make -s 2>&1 | grep -v "^psp-" || true
test -f pspurp_menu.prx || { echo "BUILD FAILED"; exit 1; }
ls -l pspurp_menu.prx
psp-prxtool -f pspurp_menu.prx 2>/dev/null | grep -E "^Import|^ *0x" | head -0 || true
tests/run.sh
# self-test variant for PSPLink (opens the menu by itself 12 s after start, closes it 5 s later)
if [ "${SELFTEST:-0}" = 1 ]; then
  cp pspurp_menu.prx pspurp_menu.release.prx
  make -s clean >/dev/null; make -s CFLAGS_EXTRA=-DMENU_SELFTEST 2>&1 | grep -v "^psp-" || true
  mv pspurp_menu.prx pspurp_menu_selftest.prx; mv pspurp_menu.release.prx pspurp_menu.prx; ls -l pspurp_menu_selftest.prx
fi
