#!/usr/bin/env bash
# Compares generated tests with those of the original generator, byte for byte.
#
#   compare.sh TESTS REFERENCE SUITE,...
#
# Both folders have rv64i/SUITE or priv/SUITE in them. For each suite: how many
# files are the same, and the first difference.
set -euo pipefail
shopt -s nullglob
[ $# = 3 ] || { sed -n '2,7p' "$0"; exit 2; }

result=0
for suite in ${3//,/ }; do
  dir=rv64i/$suite
  [ -d "$2/$dir" ] || dir=priv/$suite
  [ -d "$2/$dir" ] || { echo "$suite: not in $2"; result=1; continue; }
  same=0 all=0 first=
  for want in "$2/$dir"/*.S; do
    all=$((all + 1))
    if cmp -s "$1/$dir/${want##*/}" "$want"; then same=$((same + 1)); else first=${first:-${want##*/}}; fi
  done
  echo "$suite: $same of $all files are the same"
  for got in "$1/$dir"/*.S; do
    [ -e "$2/$dir/${got##*/}" ] || { echo "  not in the reference: ${got##*/}"; result=1; }
  done
  [ -n "$first" ] || continue
  result=1
  echo "  first difference, in $first (- reference, + ours):"
  { diff -N -U 3 "$2/$dir/$first" "$1/$dir/$first" || true; } | sed -n '3,30p' | cut -c 1-200
done
exit $result
