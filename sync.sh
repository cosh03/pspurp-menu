#!/bin/bash
# laptop: rsync to the build host (BUILD_HOST in local.env), build + host tests there, fetch the PRX and test renders back
set -e
ROOT=$(cd "$(dirname "$0")" && pwd)
[ -f "$ROOT/local.env" ] && . "$ROOT/local.env"
R=$ROOT
[ -n "$BUILD_HOST" ] || { echo "sync.sh: BUILD_HOST is not set (copy local.env.example to local.env)" >&2; exit 1; }
H=$BUILD_HOST; D=${BUILD_DIR:-${REMOTE_WORKSPACE:-pspurp}/pspurp-menu}
rsync -az --delete --exclude .git --exclude '*.o' --exclude '*.elf' --exclude '*.prx' --exclude out "$R/" $H:$D/
ssh $H "bash -c 'cd ~/$D && SELFTEST=1 ./build.sh'" 2>&1 | tail -40
rsync -az $H:$D/pspurp_menu*.prx "$R/"
mkdir -p "$R/out" && rsync -az $H:$D/out/ "$R/out/"
