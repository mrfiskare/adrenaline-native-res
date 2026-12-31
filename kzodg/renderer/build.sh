#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds KZODG M1's replay app: build/kzodg_m1.vpk, or with FOR_VITA3K=1
# build/kzodg_m1_vita3k.vpk. Arguments: recordings (KZM1) for the PC tests.
set -eu
DIR="$(cd "$(dirname "$0")" && pwd)"
OUT="$DIR/build"
PROBE="$DIR/../probes/app"
mkdir -p "$OUT"
gcc -std=c11 -O2 -Wall -Wextra -Werror "$DIR/test_host.c" "$DIR/kz_texfast.c" "$DIR/texconv.c" -o "$OUT/test_host" -lm
"$OUT/test_host" "$@"
python3 "$DIR/gen_shaders.py" "$DIR/shaders" "$OUT/kz_shaders.h"
# M0.7's pictures once more, for the hang: the same code without its recorder.
GXM="$DIR/../../../ge-gxm"
python3 "$PROBE/gen_shaders.py" "$DIR/../../vita/shaders" "$GXM/shaders" "$PROBE/shaders" "$OUT/probe_shaders.h"
sed 's/__real_//g' "$PROBE/probe_pipe.c" > "$OUT/hunt.c"
export VITASDK="${VITASDK:-/usr/local/vitasdk}"
export PATH="$VITASDK/bin:$PATH"
if [ "${FOR_VITA3K:-0}" = 1 ]; then NAME=kzodg_m1_vita3k; DEFS="-DFOR_VITA3K_BUILD=1 -DPROBE_HEAP_BYTES=0x4800000"; else NAME=kzodg_m1; DEFS=; [ "${LIVE_TEST:-0}" = 1 ] && DEFS="-DPROBE_HEAP_BYTES=0x4800000"; fi
MAIN="$DIR/main.c"
if [ "${LIVE_TEST:-0}" = 1 ]; then MAIN="$DIR/live_test.c $DIR/kz_live.c $DIR/kz_mem.c"; NAME="${NAME}_live"; DEFS="$DEFS -DKZ_LIVE_LIBC -DKZ_PHASES"; fi
# Codex's texture converter, with the flags its instruction counts were made with. It is ARM
# code and memset is Thumb: a jump there instead of a call goes through a piece of code the
# linker makes, and some linkers put an address into it that nothing corrects when the Vita
# loads the program elsewhere.
arm-vita-eabi-gcc -std=c11 -O3 -fno-optimize-sibling-calls -fno-tree-vectorize -mcpu=cortex-a9 -marm -mfpu=neon -Wall -Wextra -Werror -DKZ_TEX_NEON -c "$DIR/texconv.c" -o "$OUT/texconv.o"
FLAGS="-std=gnu11 -O2 -ftree-vectorize -mcpu=cortex-a9 -mfpu=neon -Wall -Wextra -Werror $DEFS ${M1_DEFS:-} -DKZ_HANG_HUNT"
OBJECTS= ; JOBS=
for f in $MAIN "$DIR/kz_render.c" "$DIR/kz_texfast.c" "$PROBE/probe_common.c" "$OUT/hunt.c"; do # side by side: one of them takes most of a minute
    o="$OUT/$NAME.$(basename "$f" .c).o"; OBJECTS="$OBJECTS $o"
    # shellcheck disable=SC2086
    arm-vita-eabi-gcc $FLAGS -I"$DIR" -I"$OUT" -I"$PROBE" -I"$GXM/include" -c "$f" -o "$o" &
    JOBS="$JOBS $!"
done
for j in $JOBS; do wait "$j"; done
# shellcheck disable=SC2086
arm-vita-eabi-gcc $OBJECTS "$OUT/texconv.o" -Wl,-q -Wl,--defsym,__sce_headroom=0x2000 -o "$OUT/$NAME.elf" \
    -lSceGxm_stub -lSceDisplay_stub -lSceCtrl_stub -lSceLibKernel_stub -lSceSysmem_stub -lSceKernelThreadMgr_stub -lSceIofilemgr_stub \
    -lScePower_stub -lSceProcessmgr_stub -lSceKernelDmacMgr_stub -lm
if arm-vita-eabi-nm "$OUT/$NAME.elf" | grep -E '_from_arm$|_veneer$'; then echo "jumps through the linker's own code, see above" >&2; exit 1; fi
vita-elf-create "$OUT/$NAME.elf" "$OUT/$NAME.velf"
vita-make-fself -c "$OUT/$NAME.velf" "$OUT/eboot.bin"
vita-mksfoex -s TITLE_ID=KZODG0001 -s APP_VER=01.00 'KZODG M1' "$OUT/param.sfo"
vita-pack-vpk -s "$OUT/param.sfo" -b "$OUT/eboot.bin" -a "$DIR/../../LICENSE=LICENSE" "$OUT/$NAME.vpk"
sha256sum "$OUT/$NAME.vpk"
