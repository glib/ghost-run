#!/usr/bin/env bash
# Runs a command in a Fedora container with the C++ build's packages, with
# this checkout mounted at the same path, for machines without Qt 6 and KDE
# Frameworks 6 installed (e.g. the Debian devbox). Needs docker or podman.
#
#   scripts/cpp-dev.sh make cpp-check
#   scripts/cpp-dev.sh cmake --preset dev
#
# The image is rebuilt when packaging/dev/ changes.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
ENGINE=${ENGINE:-$(command -v podman || command -v docker)}
TAG=ghost-run-cpp-dev:$(cat "$ROOT"/packaging/dev/* | sha256sum | cut -c1-12)

if ! "$ENGINE" image inspect "$TAG" > /dev/null 2>&1; then
  "$ENGINE" build -q -t "$TAG" -f "$ROOT/packaging/dev/Containerfile" "$ROOT/packaging/dev" > /dev/null
fi

# The container keeps its own build tree (build/container/<preset> outside):
# its CMake caches name Fedora's libraries, the devbox's name Debian's.
mkdir -p "$ROOT/build/container"
mounts=(-v "$ROOT:$ROOT" -v "$ROOT/build/container:$ROOT/build")
# A worktree's git data lives in the main checkout: mount that too, so
# `git describe` (the version) works inside.
common=$(git -C "$ROOT" rev-parse --path-format=absolute --git-common-dir 2>/dev/null || true)
case "$common" in
  "" | "$ROOT"/*) ;;
  *) mounts+=(-v "$common:$common") ;;
esac

tty=()
[ -t 0 ] && tty=(-it)
exec "$ENGINE" run --rm "${tty[@]}" \
  --user "$(id -u):$(id -g)" \
  -e HOME=/tmp -e TZ=America/Vancouver \
  "${mounts[@]}" -w "$PWD" \
  "$TAG" "$@"
