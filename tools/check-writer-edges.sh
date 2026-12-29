#!/bin/sh
#
# Fail when the writer's sources include a header of the half of this library
# that reads page content: the writer draws from a display list alone, and the
# two halves can then be split or changed apart.
#
# Usage: check-writer-edges.sh <src/write directory> <write.h>

set -eu

[ $# -eq 2 ] || { echo 'usage: check-writer-edges.sh <dir> <header>' >&2; exit 2; }
files="$(find "$1" -type f \( -name '*.c' -o -name '*.h' \) | sort) $2"
count=0
status=0
for f in $files; do
  [ -f "$f" ] || continue
  count=$((count + 1))
  hits="$(grep -nE '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"][^>"]*(pdf-scene/(render|function|pdf-scene)\.h|pdf/content\.h|render/|function/)' "$f" || true)"
  if [ -n "$hits" ]; then
    printf 'check-writer-edges: %s reaches the reading half:\n%s\n' "$f" "$hits" >&2
    status=1
  fi
done
if [ "$count" -lt 2 ]; then
  echo 'check-writer-edges: no writer sources; this gate is measuring nothing' >&2
  exit 1
fi
[ "$status" -ne 0 ] || echo "check-writer-edges: $count files, none reaches the reading half"
exit $status
