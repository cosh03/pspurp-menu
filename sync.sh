#!/bin/bash
# laptop: rsync to moonfall, build + host tests there, fetch the PRX and test renders back
set -e
R=$(cd "$(dirname "$0")" && pwd)
H=moonfall@10.77.0.2; D=psp-easyrpg/pspurp-menu
rsync -az --delete --exclude .git --exclude '*.o' --exclude '*.elf' --exclude '*.prx' --exclude out "$R/" $H:$D/
ssh $H "bash -c 'cd ~/$D && SELFTEST=1 ./build.sh'" 2>&1 | tail -40
rsync -az $H:$D/pspurp_menu*.prx "$R/"
mkdir -p "$R/out" && rsync -az $H:$D/out/ "$R/out/"
