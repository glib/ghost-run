#!/usr/bin/env bash
# Renders the example run's overlay at 4K with the Rust rtimer and the C++
# rtimer-next, one after the other, and prints each one's frames a second
# (decision 0010, step 2: the C++ renderer should keep up with Rust's).
#
#   scripts/render-bench.sh            # builds both (release) if needed
#   RUST=/path/rtimer NEXT=/path/rtimer-next scripts/render-bench.sh
#
# Needs cargo, the C++ build's packages (packaging/dev/packages.txt) and ffmpeg.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
RUST=${RUST:-$ROOT/target/release/rtimer}
NEXT=${NEXT:-$ROOT/build/release/src/cli/rtimer-next}
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

if [ ! -x "$RUST" ]; then
  cargo build -q --release -p timer-cli
fi
if [ ! -x "$NEXT" ]; then
  cmake --preset release > /dev/null
  cmake --build --preset release --target rtimer > /dev/null
fi

args=(--course lower_whistler_a_line --markers examples/markers.csv --filename GX010123.MP4 --fps 59.94
  --size 3840x2160)
for bin in "$RUST" "$NEXT"; do
  printf '%s: ' "$(basename "$bin")"
  "$bin" --db examples/timer_db.yaml render "${args[@]}" --out "$WORK/$(basename "$bin").mov" | head -1
done
