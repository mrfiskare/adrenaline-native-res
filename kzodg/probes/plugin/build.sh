#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds kzodg_probe_plugin.suprx (M0 Probe 1) and runs its PC host unit test.
set -eu
DIR="$(cd "$(dirname "$0")" && pwd)"
OUT="$DIR/build"
mkdir -p "$OUT"

# 1. Host unit test
gcc -std=c11 -O2 -Wall -Wextra -Werror "$DIR/test_host.c" -o "$OUT/test_host"
"$OUT/test_host"

# 2. Vita user plugin (.suprx): strictly read-only, no hooks, no allocs, no GXM
export VITASDK="${VITASDK:-/usr/local/vitasdk}"
export PATH="$VITASDK/bin:$PATH"

arm-vita-eabi-gcc -std=gnu11 -O2 -Wall -Wextra -Werror "$DIR/main.c" \
    -Wl,-q -Wl,--defsym,__sce_headroom=0x2000 -nostartfiles -nostdlib -o "$OUT/kzodg_probe_plugin.elf" \
    -lSceDisplay_stub -lSceSysmem_stub -lScePower_stub -lSceLibKernel_stub \
    -lSceKernelThreadMgr_stub -lSceIofilemgr_stub -lgcc
vita-elf-create -e "$DIR/exports.yml" "$OUT/kzodg_probe_plugin.elf" "$OUT/kzodg_probe_plugin.velf"
vita-make-fself -c "$OUT/kzodg_probe_plugin.velf" "$OUT/kzodg_probe_plugin.suprx"
sha256sum "$OUT/kzodg_probe_plugin.suprx"
ls -la "$OUT/kzodg_probe_plugin.suprx"
