#!/bin/bash
# Stage 3c gate (issue #18): build the upstream riscv-tests
# rv64ui/um/mi/si -p-* suites from the in-tree sources and
# run every ELF on the in-house core via the C++ harness
# (HTIF tohost exit). Prints one line per test and a summary;
# optionally writes a CSV (test,result,cycles) for evidence.
#
# Usage: run_riscv_tests.sh [out.csv]
# RISCV_TESTS_DIR overrides the source tree location.
# RISCV_TESTS_LIST (a file of test names, one per line) limits
# the run to a smoke subset; default is every test.
# FPGA_TB (e.g. build/sim/fpga_top_tb) runs every test on the FPGA
# SoC top instead (issue #52): raw image at 0x8000_0000, L1 caches
# off so the HTIF tohost store reaches the AXI DDR model, exit on
# the tohost write; FPGA_TB_ARGS adds harness options.
set -u
cd "$(dirname "$0")/.."

RT=${RISCV_TESTS_DIR:-third_party/cva6/tmp/riscv-tests}
BUILD=build/riscv-tests
CORE_TB=${CORE_TB:-build/sim/core_tb}
# Extra harness options (e.g. bus latency) for every run.
CORE_TB_ARGS=${CORE_TB_ARGS:-}
FPGA_TB=${FPGA_TB:-}
FPGA_TB_ARGS=${FPGA_TB_ARGS:-}
mkdir -p "$BUILD"

PREFIX=$(command -v riscv64-unknown-elf-gcc >/dev/null 2>&1 \
         && echo riscv64-unknown-elf- || echo riscv64-elf-)
GCC=${PREFIX}gcc
# Toolchain shim: this riscv-tests vintage writes satp via its
# pre-1.10 alias `sptbr`, which binutils >= 2.41 no longer
# accepts. Shadow riscv_test.h with a renamed copy (upstream
# sources stay untouched); only the CSR spelling changes.
mkdir -p "$BUILD/shim"
sed -e 's/sptbr/satp/g' -e 's|"../encoding.h"|"encoding.h"|' \
    "$RT/env/p/riscv_test.h" > "$BUILD/shim/riscv_test.h"
OPTS="-march=rv64g -mabi=lp64 -static -mcmodel=medany -fvisibility=hidden
      -nostdlib -nostartfiles -I$BUILD/shim -I$RT/env -I$RT/env/p
      -I$RT/isa/macros/scalar -T$RT/env/p/link.ld"

# The privileged suites use pre-1.10 CSR names in their sources
# (sptbr/mbadaddr/sbadaddr); compile sed-renamed copies so the
# upstream tree stays untouched. Only spellings change.
rm -rf "$BUILD/shim-src"
mkdir -p "$BUILD/shim-src"
cp -R "$RT/isa/rv64mi" "$RT/isa/rv64si" "$BUILD/shim-src/"
for f in "$BUILD/shim-src"/rv64mi/*.S "$BUILD/shim-src"/rv64si/*.S; do
  sed -e 's/sptbr/satp/g' -e 's/mbadaddr/mtval/g' \
      -e 's/sbadaddr/stval/g' "$f" > "$f.tmp" && mv "$f.tmp" "$f"
done

JOBS=${JOBS:-$(n=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4); echo $(( n > 16 ? 16 : n )))}
PAR_DIR="$BUILD/par"
rm -rf "$PAR_DIR"
mkdir -p "$PAR_DIR"
cat > "$PAR_DIR/one.sh" <<'EOF'
#!/usr/bin/env bash
set -u
idx=$1 name=$2 src=$3 elf=$4
if [ ! -x "$elf" ]; then
  # shellcheck disable=SC2086
  $GCC $OPTS "$src" -o "$elf" || { echo "BUILD-FAIL $name" > "$PAR_DIR/$idx.err"; exit 0; }
fi
if [ -n "$FPGA_TB" ]; then
  ${PREFIX}objcopy -O binary "$elf" "$elf.bin"
  th=$(${PREFIX}nm "$elf" | awk '$3 == "tohost" { print "0x" $1 }')
  # shellcheck disable=SC2086
  out=$("$FPGA_TB" 20000000 --no-cache --load 0x80000000="$elf.bin" --tohost "$th" $FPGA_TB_ARGS 2>&1)
elif [ "$name" = rv64ui-p-simple ]; then
  # shellcheck disable=SC2086
  out=$(COV_FILE=build/sim/cov_rvtest.dat "$CORE_TB" "$elf" 2000000 $CORE_TB_ARGS 2>&1)
else
  # shellcheck disable=SC2086
  out=$("$CORE_TB" "$elf" 2000000 $CORE_TB_ARGS 2>&1)
fi
rc=$?
cycles=$(echo "$out" | sed -n 's/.* \([0-9][0-9]*\) cycles.*/\1/p')
if [ $rc -eq 0 ]; then
  echo "PASS $name ($cycles cycles)" > "$PAR_DIR/$idx.out"
  echo "$name,PASS,$cycles" > "$PAR_DIR/$idx.csv"
else
  printf '%s\nFAIL %s (%s cycles)\n' "$out" "$name" "$cycles" > "$PAR_DIR/$idx.out"
  echo "$name,FAIL,$cycles" > "$PAR_DIR/$idx.csv"
fi
EOF
chmod +x "$PAR_DIR/one.sh"
export GCC OPTS PREFIX FPGA_TB FPGA_TB_ARGS CORE_TB CORE_TB_ARGS PAR_DIR

idx=0
for suite in rv64ui rv64um rv64ua rv64uf rv64ud rv64uc rv64mi rv64si; do
  case $suite in
    rv64mi|rv64si) SRCDIR=$BUILD/shim-src/$suite ;;
    *)             SRCDIR=$RT/isa/$suite ;;
  esac
  for src in "$SRCDIR"/*.S; do
    name=$suite-p-$(basename "$src" .S)
    if [ -n "${RISCV_TESTS_LIST:-}" ]; then
      grep -qx "$name" "$RISCV_TESTS_LIST" || continue
    fi
    idx=$((idx + 1))
    printf '%04d %s %s %s\n' "$idx" "$name" "$src" "$BUILD/$name" >> "$PAR_DIR/jobs.txt"
  done
done

if [ -f "$PAR_DIR/jobs.txt" ]; then
  xargs -P "$JOBS" -L 1 "$PAR_DIR/one.sh" < "$PAR_DIR/jobs.txt"
fi

pass=0 fail=0 total=0
[ $# -ge 1 ] && echo "test,result,cycles" > "$1"
for ((k = 1; k <= idx; k++)); do
  ks=$(printf '%04d' "$k")
  if [ -f "$PAR_DIR/$ks.err" ]; then
    cat "$PAR_DIR/$ks.err"
    continue
  fi
  total=$((total + 1))
  cat "$PAR_DIR/$ks.out"
  row=$(cat "$PAR_DIR/$ks.csv")
  case "$row" in
    *,PASS,*) pass=$((pass + 1)) ;;
    *)        fail=$((fail + 1)) ;;
  esac
  [ $# -ge 1 ] && echo "$row" >> "$1"
done
echo "riscv-tests rv64ui+um+ua+uf+ud+uc+mi+si${FPGA_TB:+ on $(basename "$FPGA_TB")}: $pass/$total PASS, $fail FAIL"
[ "$fail" -eq 0 ] && [ "$total" -gt 0 ]
