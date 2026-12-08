#!/usr/bin/env python3
"""Merge recorded shader caches into the bundled seed, as a union.

Usage: merge_shader_seed.py <cache.bin|archive.zip> [...]

Each input is a shader_cache.bin a phone recorded (or a zip holding one,
as players send their whole game folder). Inputs are unioned with the
current seed: shaders by hash, pipeline recipes by content, nothing
dropped. Order is kept -- the seed's entries first, then each input's new
ones in recorded order -- because prewarm builds the list front to back,
so menu and first-match pipelines stay at the front.

A cache of another format version is refused: the runtime ignores it, so
merging it in would only ship dead weight.
"""
import re
import struct
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SEED = ROOT / "android/app/src/main/assets/shader_cache.bin"
MAGIC = 0x32574D53  # 'SMW2'
HEADER = 16
ENTRY = 16
RECORD = 48


def runtime_version():
    source = (ROOT / "runtime/gpu/vulkan/renderer_pipelines.cpp").read_text()
    return int(re.search(r"kCacheVersion\s*=\s*(\d+)", source).group(1))


def parse(data, name):
    if len(data) < HEADER:
        sys.exit(f"{name}: too small to be a shader cache")
    magic, version, n_shaders, n_pipelines = struct.unpack("<4I", data[:HEADER])
    if magic != MAGIC:
        sys.exit(f"{name}: not a shader cache (magic {magic:#x})")
    shaders = {}
    offset = HEADER
    for _ in range(n_shaders):
        if offset + ENTRY > len(data):
            sys.exit(f"{name}: truncated shader table")
        shader_hash, _is_pixel, words = struct.unpack("<QII", data[offset:offset + ENTRY])
        end = offset + ENTRY + words * 4
        if end > len(data):
            sys.exit(f"{name}: truncated shader payload")
        shaders.setdefault(shader_hash, data[offset:end])
        offset = end
    if offset + n_pipelines * RECORD > len(data):
        sys.exit(f"{name}: truncated pipeline recipes")
    recipes = [data[offset + i * RECORD: offset + (i + 1) * RECORD]
               for i in range(n_pipelines)]
    return version, shaders, recipes


def read_input(path):
    if zipfile.is_zipfile(path):
        with zipfile.ZipFile(path) as archive:
            names = [n for n in archive.namelist()
                     if n.endswith("cache/shader_cache.bin")]
            if not names:
                names = [n for n in archive.namelist()
                         if n.endswith("shader_cache.bin")]
            if not names:
                sys.exit(f"{path}: no shader_cache.bin inside")
            # The cache beside the game is the live one; a copy at the
            # archive root may be an older snapshot of it.
            name = max(names, key=lambda n: archive.getinfo(n).file_size)
            return archive.read(name), f"{path}:{name}"
    return Path(path).read_bytes(), path


def main(argv):
    if not argv:
        sys.exit(__doc__)
    want = runtime_version()
    version, shaders, recipes = parse(SEED.read_bytes(), str(SEED))
    if version != want:
        sys.exit(f"seed is version {version}, runtime reads {want}; "
                 "record a fresh seed instead of merging into a stale one")
    seen = set(recipes)
    for path in argv:
        data, name = read_input(path)
        version, new_shaders, new_recipes = parse(data, name)
        if version != want:
            sys.exit(f"{name}: cache version {version}, runtime reads {want}")
        added_shaders = 0
        for shader_hash, entry in new_shaders.items():
            if shader_hash not in shaders:
                shaders[shader_hash] = entry
                added_shaders += 1
            elif shaders[shader_hash] != entry:
                sys.exit(f"{name}: shader {shader_hash:#x} differs from the "
                         "seed's copy; same hash, different code")
        added_recipes = 0
        for recipe in new_recipes:
            if recipe not in seen:
                seen.add(recipe)
                recipes.append(recipe)
                added_recipes += 1
        print(f"{name}: +{added_shaders} shaders, +{added_recipes} pipelines")

    missing = set()
    for recipe in recipes:
        vertex, pixel = struct.unpack("<QQ", recipe[:16])
        missing |= {h for h in (vertex, pixel) if h not in shaders}
    if missing:
        sys.exit(f"{len(missing)} recipes name shaders no input supplied")

    out = [struct.pack("<4I", MAGIC, want, len(shaders), len(recipes))]
    out += list(shaders.values())
    out += recipes
    SEED.write_bytes(b"".join(out))
    print(f"seed: {len(shaders)} shaders, {len(recipes)} pipelines, "
          f"{SEED.stat().st_size} bytes")


if __name__ == "__main__":
    main(sys.argv[1:])
