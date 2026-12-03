#!/usr/bin/env bash
# Writes tests/fixtures/render/: overlay panels drawn by the Rust renderer
# (crates/timer-render/examples/references.rs) as PNGs, and panels.txt (each
# one's style, frame size, clip frame and panel bounds). The C++ renderer's
# test (tests/cpp/test_render.cpp) is held to them (decision 0010, step 2).
# Only needed again if the overlay's look changes on purpose.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$ROOT/tests/fixtures/render
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

cargo run -q --release -p timer-render --example references -- "$WORK"
mkdir -p "$OUT"
cp "$WORK/panels.txt" "$OUT/panels.txt"
while read -r name _ _ _ _ _ _ w h; do
  ffmpeg -v error -y -f rawvideo -pix_fmt rgba -s "${w}x${h}" -i "$WORK/$name.rgba" \
    -pix_fmt rgba "$OUT/$name.png"
done < "$WORK/panels.txt"
echo "wrote $OUT"
