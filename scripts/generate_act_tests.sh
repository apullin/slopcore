#!/usr/bin/env bash
# Write the official tests that are not files in riscv-arch-test: all vector
# suites and 26 privileged ones. tools/act-generator writes the same files as
# riscv-arch-test's own generator, which is in Python; the checksums of that
# one's files are the check. Other suites are left out: nothing to do for I, M.
#   scripts/generate_act_tests.sh <suite,...>
set -euo pipefail
cd "$(dirname "$0")/.."
ACT=third_party/riscv-arch-test
TOOL=tools/act-generator
JOBS=${JOBS:-$(getconf _NPROCESSORS_ONLN)}
wanted=$(awk -v suites=",${1//[[:space:]]/}," '!/^#/ && index(suites, "," $1 ",")' $TOOL/checksums.txt)
[ -n "$wanted" ] || exit 0
# With other test plans or helpers the old tests could be wrong unnoticed.
grep -q "^# riscv-arch-test $(git -C $ACT rev-parse HEAD)$" $TOOL/checksums.txt ||
  { echo "$TOOL is for another version of riscv-arch-test (sw/act4-core/README.md)" >&2; exit 1; }
suites=$(cut -d ' ' -f 1 <<< "$wanted")
make -s -C $TOOL -j"$JOBS"
build/act-generator/act-generator $ACT $ACT/tests "$(paste -sd , - <<< "$suites")" "$JOBS"
# shellcheck disable=SC2086  # one word per suite
diff <(echo "$wanted") <($TOOL/checksums.sh $ACT/tests $suites) ||
  { echo "these suites are not what riscv-arch-test's generator writes (< expected, > ours)" >&2; exit 1; }
