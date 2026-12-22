#!/bin/sh
# Replays frames a GE_ORACLE build recorded (ge-frame-NN.bin) on this PC and
# prints what they draw: scripts/ge-frame-replay.sh [-v] [-p DIR] FRAME.bin...
# Needs cargo and cc, no Vita SDK. The frames hold game memory: keep them out
# of the repository.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
(cd "$root" && python3 scripts/ge-gxm-dependency.py host >&2)
source=$root/target/ge-gxm/source
cc -std=c11 -O2 -Wall -Wextra -Werror -I"$source/include" "$root/vita/ge-gxm/tests/frame_replay.c" \
  "$source/build/rust/release/libgefront.a" -lm -lpthread -ldl -o "$source/build/frame-replay"
exec "$source/build/frame-replay" "$@"
