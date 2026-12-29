#!/bin/bash
# host tests (build host): gcc + ASan/UBSan build of the drawing code, PNG renders in out/
set -e
cd "$(dirname "$0")/.."
mkdir -p out
gcc -std=gnu99 -O1 -g -Wall -Wextra -fsanitize=address,undefined -o out/host_render -DPCTL_FILE_MAX=8192 tests/host_render.c src/ui.c src/pspurp_ctl_edit.c src/font8x8.c src/icons.c src/pspurp_controls.c
out/host_render
gcc -std=gnu99 -O1 -g -Wall -Wextra -fsanitize=address,undefined -o out/host_devtxt tests/host_devtxt.c
out/host_devtxt
gcc -std=gnu99 -O1 -g -Wall -Wextra -fsanitize=address,undefined -o out/host_xmem tests/host_xmem.c
out/host_xmem
gcc -std=gnu99 -O1 -g -Wall -Wextra -fsanitize=address,undefined -o out/host_powerquiet tests/host_powerquiet.c
out/host_powerquiet
gcc -std=gnu99 -O1 -g -Wall -Wextra -fsanitize=address,undefined -Itests/fakepsp -o out/host_cardio tests/host_cardio.c
out/host_cardio
python3 - <<'PY' 2>/dev/null || echo "(PIL missing: renders stay .ppm)"
import glob
from PIL import Image
for p in glob.glob("out/*.ppm"):
    Image.open(p).save(p[:-4] + ".png")
PY
