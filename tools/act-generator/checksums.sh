#!/usr/bin/env bash
# Prints the lines of checksums.txt for the tests in a folder:
#   checksums.sh TESTS SUITE...
# The checksum is that of the output of `sha256sum *.S`, so it covers the
# names of the files as well.
set -euo pipefail
export LC_ALL=C  # the order of the files
cd "$1"
for suite in "${@:2}"; do
  (
    # Not rv32i: the original writes vector suites for RV32 as well.
    dir=rv64i/$suite
    [ -d "$dir" ] || dir=priv/$suite
    cd "$dir"
    files=(*.S)
    echo "$suite ${#files[@]} $(sha256sum "${files[@]}" | sha256sum | cut -c 1-64)"
  )
done
