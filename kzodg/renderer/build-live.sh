#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# The renderer's objects for the plugin (scripts/build-plugin.sh with KZODG=1), into $1.
set -eu
DIR="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$1"
OUT="$(cd "$1" && pwd)"
gcc -std=c11 -O2 -Wall -Wextra -Werror "$DIR/test_host.c" "$DIR/kz_texfast.c" "$DIR/texconv.c" -o "$OUT/test_host" -lm
"$OUT/test_host"
python3 "$DIR/gen_shaders.py" "$DIR/shaders" "$OUT/kz_shaders.h"
# texconv.c: see build.sh. The plugin has no C library, so no call may turn into one it lacks.
arm-vita-eabi-gcc -std=c11 -O3 -fno-optimize-sibling-calls -fno-tree-vectorize -mcpu=cortex-a9 -marm -mfpu=neon -Wall -Wextra -Werror -DKZ_TEX_NEON -c "$DIR/texconv.c" -o "$OUT/texconv.o"
# KZODG_FAST=1: without what only the numbers' file (kzodg.txt) needs.
if [ "${KZODG_FAST:-0}" = 1 ]; then MEASURE=-DKZ_UNMEASURED; else MEASURE=-DKZ_PHASES; fi
for f in kz_live kz_render kz_texfast kz_mem; do
    arm-vita-eabi-gcc -std=gnu11 -O2 -ftree-vectorize -mcpu=cortex-a9 -mfpu=neon -fno-math-errno -Wall -Wextra -Werror $MEASURE -I"$DIR" -I"$OUT" -I"$DIR/../probes/app" -c "$DIR/$f.c" -o "$OUT/$f.o"
done
