#!/usr/bin/env bash
# Host-side test build for native/music-synth.c. The synth is platform-free
# C, so gcc on the build host compiles and runs the exact translation unit
# that also goes into the Windows client. Writes listenable WAVs into
# native/build/ for a human timbre sanity check.
set -euo pipefail

native_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
build_dir="$native_dir/build"

mkdir -p "$build_dir"

cc -std=gnu99 -O2 -Wall -Wextra \
    -o "$build_dir/test-music-synth" \
    "$native_dir/test-music-synth.c" \
    "$native_dir/music-synth.c" \
    -lm

"$build_dir/test-music-synth" "$build_dir"
