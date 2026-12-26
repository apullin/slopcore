#!/bin/bash
# run_directed.sh in parallel: the same commands, seeds and coverage
# files, JOBS at a time (default: one per CPU). The commands come from
# run_directed.sh itself, run once with a stand-in for the testbench that
# only records its arguments.
#
# Usage: [JOBS=N] [CORE_TB=./core_tb] [COV_PREFIX=cov] run_directed_par.sh TAG [core_tb options...]
# Prints the output of each failing run and one line per passing test
# program; exit status 1 if any run fails.
set -euo pipefail
TAG=$1
HERE=$(cd "$(dirname "$0")" && pwd)
TB=${CORE_TB:-./core_tb}
JOBS=${JOBS:-$(getconf _NPROCESSORS_ONLN)}
cd "$HERE/../build/sim"
D=$PWD/par_$TAG
rm -rf "$D"
mkdir -p "$D"
printf '#!/bin/bash\necho "$COV_FILE $*" >> "%s/jobs"\n' "$D" > "$D/record"
cat > "$D/one" <<'EOF'
#!/bin/bash
# one N COV_FILE ARGS...
log=$D/$1.log
if [ "${COV_PREFIX:-cov}" = "nocov" ]; then
  unset COV_FILE
else
  export COV_FILE=$2
fi
shift 2
if "$TB" "$@" > "$log" 2>&1 && grep -q 'CORE TB PASS' "$log"; then
  echo "PASS $1" >> "$D/results"
else
  echo "FAIL $*" >> "$D/results"
  printf '%s\n%s\n' "FAIL [$TAG] core_tb $*" "$(tail -20 "$log")"
fi
EOF
chmod +x "$D/record" "$D/one"
CORE_TB=$D/record bash "$HERE/run_directed.sh" "$@" > "$D/list.log"
export D TB TAG COV_PREFIX=${COV_PREFIX:-cov}
awk '{ print NR, $0 }' "$D/jobs" | xargs -P "$JOBS" -L 1 "$D/one"
if [ "${COV_PREFIX}" != "nocov" ] && command -v verilator_coverage >/dev/null 2>&1; then
  shopt -s nullglob
  dats=( "${COV_PREFIX}"_*_"${TAG}".dat )
  if [ "${#dats[@]}" -gt 0 ]; then
    verilator_coverage --write "${COV_PREFIX}_directed_${TAG}.dat" "${dats[@]}"
    rm -f "${dats[@]}"
  fi
  shopt -u nullglob
fi
total=$(wc -l < "$D/jobs")
awk -v t="$TAG" '$1 == "PASS" { n[$2]++ } END { for (p in n) printf "CORE TB PASS %s [%s] (%d runs)\n", p, t, n[p] }' "$D/results" | sort
pass=$(grep -c '^PASS' "$D/results" || true)
echo "directed suite [$TAG]: $pass of $((total)) runs pass"
[ "$pass" -eq "$total" ]
