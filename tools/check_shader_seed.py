#!/usr/bin/env python3
"""Fail when the shader cache bundled in the APK is not one this runtime reads.

A seed whose version differs from kCacheVersion (runtime/gpu/vulkan/renderer_pipelines.cpp)
is ignored at start-up ("is not a shader cache for this build"), so a fresh install compiles
every pipeline in the middle of its first match and skips the draws that wait for one. To grow
the seed, play on a phone and run tools/update_shader_seed.sh.
"""
import re
import struct
import sys
from pathlib import Path

root = Path(__file__).resolve().parent.parent
source = (root / "runtime/gpu/vulkan/renderer_pipelines.cpp").read_text()
version = int(re.search(r"kCacheVersion\s*=\s*(\d+)", source).group(1))
seed = root / "android/app/src/main/assets/shader_cache.bin"
data = seed.read_bytes()
magic, have, n_shaders, n_pipelines = struct.unpack("<4I", data[:16])
if magic != 0x32574D53 or have != version:
    sys.exit(f"{seed}: cache version {have}, runtime reads {version}; "
             "record a new seed with tools/update_shader_seed.sh")

# The whole file must parse the way PrewarmFromCache reads it: every shader
# payload present, every recipe naming shaders the seed carries, no
# duplicates wasting prewarm time.
offset = 16
hashes = set()
for _ in range(n_shaders):
    shader_hash, _is_pixel, words = struct.unpack("<QII", data[offset:offset + 16])
    if shader_hash in hashes:
        sys.exit(f"{seed}: shader {shader_hash:#x} recorded twice")
    hashes.add(shader_hash)
    offset += 16 + words * 4
if offset + n_pipelines * 48 != len(data):
    sys.exit(f"{seed}: {len(data)} bytes does not match its header "
             f"({n_shaders} shaders, {n_pipelines} pipelines)")
recipes = set()
for i in range(n_pipelines):
    recipe = data[offset + i * 48: offset + (i + 1) * 48]
    if recipe in recipes:
        sys.exit(f"{seed}: pipeline recipe {i} recorded twice")
    recipes.add(recipe)
    vertex, pixel = struct.unpack("<QQ", recipe[:16])
    if vertex not in hashes or pixel not in hashes:
        sys.exit(f"{seed}: recipe {i} names a shader the seed does not carry")
print(f"ok: shader seed v{have}, {n_shaders} shaders, {n_pipelines} pipelines")
