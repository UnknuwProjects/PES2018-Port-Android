#!/usr/bin/env bash
# Grow the bundled shader seed from a cache a phone recorded. Play first
# (the cache grows with every pipeline a session needs and is written when
# the game is paused or closed), then either pass the recorded file -- or a
# zip of the game folder holding cache/shader_cache.bin -- or let this pull
# it from a connected phone. The merge is a union: the seed only grows.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
if [ "$#" -gt 0 ]; then
    python3 "$ROOT/tools/merge_shader_seed.py" "$@"
else
    # The cache lives beside the game, in the shared base's cache folder.
    TMP=$(mktemp)
    trap 'rm -f "$TMP"' EXIT
    adb pull /sdcard/Download/PES/cache/shader_cache.bin "$TMP"
    python3 "$ROOT/tools/merge_shader_seed.py" "$TMP"
fi
python3 "$ROOT/tools/check_shader_seed.py"
