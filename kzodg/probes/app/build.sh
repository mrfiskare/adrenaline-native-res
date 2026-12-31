#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds kzodg_probe (M0.7) and runs its PC host unit tests.
# Set FOR_VITA3K=1 to build build/kzodg_probe_vita3k.vpk for Vita3K 4691 only.
set -eu
DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$DIR/../../.." && pwd)"
GXM="$ROOT/../ge-gxm"
OUT="$DIR/build"
mkdir -p "$OUT"

# 1. Host unit tests (optional GEPF path as $1)
gcc -std=c11 -O2 -Wall -Wextra -Werror "$DIR/test_host.c" -o "$OUT/test_host"
gcc -std=c11 -O2 -Wall -Wextra -Werror "$DIR/test_pipe.c" -o "$OUT/test_pipe"
if [ "${1:-}" != "" ]; then
    "$OUT/test_host" "$1"
    "$OUT/test_pipe" "$1"
else
    "$OUT/test_host"
fi

# 2. Build ge-gxm libraries (libgegxm.a + libgefront.a) with matching Vita3K flag.
if [ "${FOR_VITA3K:-0}" = "1" ]; then
    (cd "$GXM" && FOR_VITA3K=1 sh tools/build.sh)
    VPK_NAME="kzodg_probe_vita3k.vpk"
    EXTRA_DEFS="-DFOR_VITA3K_BUILD=1"
    TAG="vita3k"
else
    (cd "$GXM" && sh tools/build.sh)
    VPK_NAME="kzodg_probe.vpk"
    EXTRA_DEFS=""
    TAG="vita"
fi

# 3. Generate embedded shader header from existing GXP assets + M0.5 shaders.
python3 "$DIR/gen_shaders.py" \
    "$ROOT/vita/shaders" \
    "$GXM/shaders" \
    "$DIR/shaders" \
    "$OUT/probe_shaders.h"

# 4. Compile and link kzodg_probe (Title ID: KZODG0001) with link-time SceGxm wrappers.
export VITASDK="${VITASDK:-/usr/local/vitasdk}"
export PATH="$VITASDK/bin:$PATH"
TARGET=armv7-sony-vita-newlibeabihf
WORK="$OUT/$TAG"
mkdir -p "$WORK"

WRAP_FLAGS="\
 -Wl,--wrap=sceGxmShaderPatcherRegisterProgram \
 -Wl,--wrap=sceGxmShaderPatcherUnregisterProgram \
 -Wl,--wrap=sceGxmShaderPatcherCreateVertexProgram \
 -Wl,--wrap=sceGxmShaderPatcherReleaseVertexProgram \
 -Wl,--wrap=sceGxmShaderPatcherCreateFragmentProgram \
 -Wl,--wrap=sceGxmShaderPatcherReleaseFragmentProgram \
 -Wl,--wrap=sceGxmBeginScene \
 -Wl,--wrap=sceGxmEndScene \
 -Wl,--wrap=sceGxmSetViewport \
 -Wl,--wrap=sceGxmSetCullMode \
 -Wl,--wrap=sceGxmSetRegionClip \
 -Wl,--wrap=sceGxmSetTwoSidedEnable \
 -Wl,--wrap=sceGxmSetFrontDepthFunc \
 -Wl,--wrap=sceGxmSetFrontDepthWriteEnable \
 -Wl,--wrap=sceGxmSetFrontStencilFunc \
 -Wl,--wrap=sceGxmSetFrontStencilRef \
 -Wl,--wrap=sceGxmSetVertexProgram \
 -Wl,--wrap=sceGxmSetFragmentProgram \
 -Wl,--wrap=sceGxmSetVertexStream \
 -Wl,--wrap=sceGxmSetVertexUniformBuffer \
 -Wl,--wrap=sceGxmReserveVertexDefaultUniformBuffer \
 -Wl,--wrap=sceGxmSetFragmentTexture \
 -Wl,--wrap=sceGxmReserveFragmentDefaultUniformBuffer \
 -Wl,--wrap=sceGxmSetFragmentUniformBuffer \
 -Wl,--wrap=sceGxmDraw"

arm-vita-eabi-gcc -std=gnu11 -O2 -Wall -Wextra -Werror $EXTRA_DEFS ${PROBE_DEFS:-} \
    -I"$DIR" -I"$OUT" -I"$GXM/include" \
    "$DIR/main.c" "$DIR/probe_common.c" "$DIR/probe_swap.c" "$DIR/probe_cpu.c" "$DIR/probe_pipe.c" "$DIR/probe2.c" "$DIR/probe3.c" \
    $WRAP_FLAGS -Wl,-q -Wl,--defsym,__sce_headroom=0x2000 \
    -o "$WORK/kzodg_probe.elf" \
    "$GXM/build/vita/libgegxm.a" "$GXM/build/rust/$TARGET/release/libgefront.a" \
    -lSceGxm_stub -lSceDisplay_stub -lSceCtrl_stub -lSceLibKernel_stub \
    -lSceSysmem_stub -lSceKernelThreadMgr_stub -lSceIofilemgr_stub \
    -lScePower_stub -lSceKernelDmacMgr_stub -lm

vita-elf-create "$WORK/kzodg_probe.elf" "$WORK/kzodg_probe.velf"
vita-make-fself -c "$WORK/kzodg_probe.velf" "$WORK/eboot.bin"
vita-mksfoex -s TITLE_ID=KZODG0001 -s APP_VER=01.00 'KZODG M0.7 Probe' "$WORK/param.sfo"
vita-pack-vpk -s "$WORK/param.sfo" -b "$WORK/eboot.bin" \
    -a "$GXM/THIRD_PARTY.md=THIRD_PARTY.md" \
    -a "$ROOT/LICENSE=LICENSE" \
    "$OUT/$VPK_NAME"

sha256sum "$OUT/$VPK_NAME"
ls -la "$OUT/$VPK_NAME"
