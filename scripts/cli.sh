#!/usr/bin/env bash
# Runs rtimer with each argument line in tests/fixtures/cli/cases.txt and
# prints one transcript: the line, standard output, standard error and the
# exit code. tests/fixtures/cli/transcript.txt is the Rust tool's (clap's)
# transcript; rtimer-next is held to it (decision 0010, step 4).
#
#   scripts/cli.sh            # print the transcript
#   scripts/cli.sh --check    # compare with tests/fixtures/cli/transcript.txt
#   scripts/cli.sh --update   # rewrite it (with the Rust rtimer, deliberately)
#
# RTIMER=/path/to/rtimer overrides the binary (default target/debug/rtimer).
set -uo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
RTIMER=${RTIMER:-$ROOT/target/debug/rtimer}
EXPECTED=$ROOT/tests/fixtures/cli/transcript.txt
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
export TZ=America/Vancouver
EX=$ROOT/examples/timer_db.yaml
MK=$ROOT/examples/markers.csv

rel() { sed -e "s|$ROOT/||g" -e "s|$WORK/|work/|g" -e "s|$WORK|work|g"; }

transcript() {
  local line args
  while IFS= read -r line; do
    [[ -z $line || $line == \#* ]] && continue
    eval "args=($line)"
    # An empty folder each time: no timer_db.yaml unless a line names one.
    rm -rf "$WORK/cwd" && mkdir "$WORK/cwd"
    (cd "$WORK/cwd" && "$RTIMER" "${args[@]}" >"$WORK/out" 2>"$WORK/err")
    local code=$?
    { printf '### %s\n' "$line"; printf -- '--- stdout\n'; cat "$WORK/out"
      printf -- '--- stderr\n'; cat "$WORK/err"; printf 'exit %s\n' "$code"; } | rel
  done <"$ROOT/tests/fixtures/cli/cases.txt"
}

case "${1:-}" in
--check)
  if diff -u "$EXPECTED" <(transcript); then
    echo "rtimer matches tests/fixtures/cli/transcript.txt"
  else
    echo "rtimer's command line differs from the Rust tool's (above)." >&2
    exit 1
  fi
  ;;
--update) transcript >"$EXPECTED" ;;
"") transcript ;;
*)
  echo "usage: $0 [--check|--update]" >&2
  exit 2
  ;;
esac
