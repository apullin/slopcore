#!/usr/bin/env bash
# What every size of the caches, the TLB and the predictors brings on real
# programs: the tables of docs/CORE_MODEL.md, "Real programs".
#
#   tools/core-model/record_qemu.sh           records the programs
#   tools/core-model/sizes_real.sh misses     counts misses in every window
#   tools/core-model/sizes_real.sh speed      hours; 3 GB of memory per process
#   tools/core-model/sizes_real.sh [WINDOWS]  prints the tables. WINDOWS: 13579 (default)
#                                             or 2468, to compare. JOBS=N processes
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT=build/core-model
REAL=$OUT/real

# The chosen sizes, and lines that change one of them.
sizes() {  # sizes MODEL: configurations for `core-model run`
  local m="$1 lat=40" caches="icache=32 iways=8 dcache=32 dways=8" l2="l2=1024 l2lat=7"
  local tlb="tlb=64 tlb2=1024 fence=1" btb="btb=4096" pred="pred=ahead:2048+4096 returns=8"
  local all="$m $caches $l2 $tlb $btb $pred"
  echo "$m + $m $caches + $m $l2 + $m $tlb + $m $btb + $m $pred + $all"
  echo "+ $all icache=8,16,64 + $all dcache=8,16,64"
  echo "+ $all l2=0,256,512 + $all l2lat=8 l2=2048,4096,8192 + $all l2lat=9,12"
  echo "+ $all tlb2=0,1024 tlb=32,64,128,256 + $all tlb2=256,512,4096 + $all fence=0,1"
  echo "+ $all btb=16,64,256,1024,16384 + $all returns=4,16"
  echo "+ $all indirect=0,1,2,3 + $all pred=counters:64,ahead:2048,ahead:8192,ahead:2048+1024"
  echo "+ $all pred=ahead:8192+4096,tage:1024,tage:4096,tagebig:4096,perfect"
}

case ${1:-13579} in
  misses)
    for trace in "$REAL"/*.trc.gz; do echo "${trace%.trc.gz}"; done |
      xargs -P "${JOBS:-4}" -I{} sh -c "$OUT/misses {}.trc.gz > {}.misses"
    # Nothing from the RTL to compare with here, but the code must always go on
    # where the instruction before it says.
    awk '$1 == "gaps" { gaps += $2 } $1 == "instructions" { n += $2 }
      END { print n, "instructions measured,", gaps, "gaps"; exit gaps > 0 }' "$REAL"/*.misses
    exit ;;
  speed)
    for trace in "$REAL"/*.trc.gz; do echo "$trace today $trace design $trace ooo2 $trace ooo4"; done |
      xargs -P "${JOBS:-4}" -n 2 tools/core-model/sizes_real.sh one
    exit ;;
  one)  # one TRACE MODEL
    # shellcheck disable=SC2046
    $OUT/core-model run csv $(sizes "$3") : "$2" > "${2%.trc.gz}.$3.speed"
    exit ;;
esac

cd "$REAL"
pick=${1:-13579}
echo "Per 1,000 instructions"
awk '
  { split(FILENAME, f, "[-./]+"); n[f[2], $1] += $2 }
  !($1 in seen) { seen[$1]; name[++count] = $1 }
  END {
    split("boot gcc python gzip ssh", program, " ")
    printf "%-26s", ""
    for (i = 1; i <= 5; i++) printf "%9s", program[i]
    printf "%9s\n", "mean"
    for (k = 1; k <= count; k++) {
      printf "%-26s", name[k]
      sum = 0
      for (i = 1; i <= 5; i++) {
        v = 1000 * n[program[i], name[k]] / n[program[i], "instructions"]
        sum += v
        printf "%9.3f", v
      }
      printf "%9.3f\n", sum / 5
    }
  }' ./*-["$pick"].misses

# All windows have the same length, so their cycles add up. The first line is in
# instructions per cycle and the others in percent: the lines with all their
# options against the first one, the short ones against the chosen sizes.
for m in today design ooo2 ooo4; do
  compgen -G "./*-[$pick].$m.speed" > /dev/null || continue
  echo
  awk -F, '
    FNR == 1 { split(FILENAME, f, "[-./]+"); of = f[2]; windows[of]++; next }
    { cycles[of, $1] += 1 / $2 }
    !($1 in seen) { seen[$1]; name[++count] = $1 }
    END {
      split("boot gcc python gzip ssh", program, " ")
      printf "%-34s", ""
      for (i = 1; i <= 5; i++) printf "%9s", program[i]
      printf "%9s\n", "mean"
      for (k = 1; k <= count; k++) {
        printf "%-34s", (k == 7 ? "all chosen sizes" : substr(name[k], 1, 33))
        base = k <= 7 ? name[1] : name[7]
        logs = 0
        for (i = 1; i <= 5; i++) {
          v = cycles[program[i], base] / cycles[program[i], name[k]]
          logs += log(v)
          if (k == 1) printf "%9.3f", windows[program[i]] / cycles[program[i], base]
          else printf "%+8.1f%%", 100 * v - 100
        }
        if (k > 1) printf "%+8.1f%%", 100 * exp(logs / 5) - 100
        printf "\n"
      }
    }' ./*-["$pick"].$m.speed
done
