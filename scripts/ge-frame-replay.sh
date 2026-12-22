#!/bin/sh
# Replays frames a GE_ORACLE build recorded (ge-frame-NN.bin) on this PC and
# prints what they draw: scripts/ge-frame-replay.sh [-v] [-q] [-c] [-e] [-n TIMES] [-p DIR] [-m MIB] FRAME.bin...
# -c lists what the frame's pixels are drawn with, -n replays each frame more
# than once, what it drew before still there, -e draws as ge-gxm's exact mode,
# -q leaves the sketches out.
# -m is the memory for buffers, 16 as in the plugin; 0 has room for all.
# Needs cargo and cc, no Vita SDK. The frames hold game memory: keep them out
# of the repository.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
(cd "$root" && python3 scripts/ge-gxm-dependency.py host >&2)
source=$root/target/ge-gxm/source
cc -std=c11 -O2 -Wall -Wextra -Werror -I"$source/include" "$root/vita/ge-gxm/tests/frame_replay.c" \
  "$source/build/rust/release/libgefront.a" -lm -lpthread -ldl -o "$source/build/frame-replay"
exec "$source/build/frame-replay" "$@"
