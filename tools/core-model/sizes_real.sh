#!/usr/bin/env bash
# What every size of the caches, the TLB and the predictors brings on real
# programs: the tables of docs/CORE_MODEL.md, "Real programs".
#
#   tools/core-model/record_qemu.sh           records the programs
#   tools/core-model/sizes_real.sh misses     counts misses in every window
#   tools/core-model/sizes_real.sh speed      hours; 3 GB of memory per process
#   tools/core-model/sizes_real.sh [WINDOWS]  prints the tables. WINDOWS: 13579 (default)
#                                             or 2468, to compare. JOBS=N processes
#
# With REAL=build/core-model/long the first two work on long windows
# (COUNT=300000000 WINDOWS=1), which the last one needs for large second-level caches.
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT=build/core-model
REAL=${REAL:-$OUT/real}

# The chosen sizes, and lines that change some of them. With 1 MiB of second-level
# cache, because the short windows cannot fill more.
sizes() {  # sizes MODEL: configurations for `core-model run`
  local m="$1 lat=40" caches="icache=32 iways=8 dcache=32 dways=8" l2="l2=1024 l2lat=7"
  local tlb="tlb=64 tlb2=1024 fence=1" pred="pred=ahead:2048+4096 returns=8"
  local btb="btb=4096 btbways=4" btb16="btb=16 btbways=1"
  [ "$1" != today ] || { btb+=" btbkeep=1"; btb16+=" btbkeep=0"; }
  local all="$m $caches $l2 $tlb $btb $pred"
  echo "$m + $m $caches + $m $l2 + $m $tlb + $m $btb + $m $pred + $all"
  # Today's size of one part.
  echo "+ $all icache=8 iways=2 + $all dcache=16 dways=4 + $all l2=0"
  echo "+ $all tlb=32 tlb2=0 fence=0 + $all $btb16 + $all pred=ahead:2048"
  echo "+ $all used=1 + $all icache=16,64 + $all dcache=8,64"
  echo "+ $all l2=256,512 + $all l2lat=8 l2=2048,4096,8192 + $all l2lat=9,12"
  echo "+ $all tlb2=0,1024 tlb=32,64,128,256 + $all tlb2=256,512,4096 + $all fence=0,1"
  echo "+ $all btb=64,256,1024,16384 + $all btbways=1,4 + $all returns=4,16"
  [ "$1" != today ] || echo "+ $all btbkeep=0,1"
  echo "+ $all indirect=0,1,2,3 + $all pred=counters:64,ahead:8192,ahead:2048+1024"
  echo "+ $all pred=ahead:8192+4096,tage:1024,tage:4096,tagebig:4096,perfect"
  # A faster clock: memory is further away.
  echo "+ $m lat=120 + $all lat=120 + $all lat=120 l2=256 + $all lat=120 l2lat=9"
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
long=../long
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
# instructions per cycle and the others in percent: the first lines against that one,
# the others against the chosen sizes, those with memory after 120 cycles
# against each other.
for m in today design ooo2 ooo4; do
  compgen -G "./*-[$pick].$m.speed" > /dev/null || continue
  echo
  awk -F, -v model=$m '
    FNR == 1 { split(FILENAME, f, "[-./]+"); of = f[2]; windows[of]++; next }
    { cycles[of, $1] += 1 / $2 }
    !($1 in seen) { seen[$1]; name[++count] = $1 }
    END {
      split("boot gcc python gzip ssh", program, " ")
      printf "%-34s", ""
      for (i = 1; i <= 5; i++) printf "%9s", program[i]
      printf "%9s\n", "mean"
      base = name[1]
      for (k = 1; k <= count; k++) {
        label = name[k]
        if (k == 7) label = "all chosen sizes"
        else if (index(label, name[7]) == 1) label = model substr(label, length(name[7]) + 1)
        printf "%-34s", substr(label, 1, 33)
        logs = 0
        for (i = 1; i <= 5; i++) {
          v = cycles[program[i], base] / cycles[program[i], name[k]]
          logs += log(v)
          if (k == 1) printf "%9.3f", windows[program[i]] / cycles[program[i], base]
          else printf "%+8.1f%%", 100 * v - 100
        }
        if (k > 1) printf "%+8.1f%%", 100 * exp(logs / 5) - 100
        printf "\n"
        if (k == 7 || name[k] == name[1] " lat=120" || name[k] == name[7] " lat=120") base = name[k]
      }
    }' ./*-["$pick"].$m.speed
done

# Second-level caches that short windows cannot fill, estimated: a miss costs what it
# costs between 256 KiB and 1 MiB in the short windows, a slower hit what `l2lat=9`
# costs there, and the long windows say how many misses there are.
[ -d $long ] || exit 0
for lat in 40 120; do
  for m in today design ooo2 ooo4; do
    compgen -G "./*-[$pick].$m.speed" > /dev/null || continue
    printf '\n%-34s%9s%9s%9s%9s%9s%9s\n' "$m lat=$lat, against 1 MiB" boot gcc python gzip ssh mean
    awk -F, -v model=$m -v lat=$lat '
      FILENAME ~ /misses$/ {
        split($0, w, " ")
        split(FILENAME, f, "[-./]+")
        if (sub(/^l2behind32K\./, "", w[1]) || w[1] == "instructions")
          misses[FILENAME ~ /long/, f[FILENAME ~ /long/ ? 3 : 2], w[1]] += w[2]
        next
      }
      FNR == 1 { split(FILENAME, f, "[-./]+"); of = f[2]; windows[of]++; next }
      FNR == 8 { all = $1 }
      { cpi[of, $1] += 1 / $2 }
      function per(long, p, size) {  # misses per instruction
        return misses[long, p, size "K"] / misses[long, p, "instructions"]
      }
      END {
        split("boot gcc python gzip ssh", program, " ")
        split("256 512 2048 4096 8192", size, " ")
        split("0 0 1 1 2", slower, " ")
        base = all (lat == 40 ? "" : " lat=120")
        small = lat == 40 ? model " l2=256" : base " l2=256"
        slow = lat == 40 ? model " l2lat=9" : base " l2lat=9"
        for (k = 1; k <= 5; k++) {
          printf "%-34s", size[k] " KiB"
          logs = 0
          for (i = 1; i <= 5; i++) {
            p = program[i]
            now = cpi[p, base] / windows[p]
            miss = (cpi[p, small] / windows[p] - now) / (per(0, p, 256) - per(0, p, 1024))
            late = (cpi[p, slow] / windows[p] - now) / 2
            v = now / (now + miss * (per(1, p, size[k]) - per(1, p, 1024)) + late * slower[k])
            logs += log(v)
            printf "%+8.1f%%", 100 * v - 100
          }
          printf "%+8.1f%%\n", 100 * exp(logs / 5) - 100
        }
      }' ./*-["$pick"].misses $long/*.misses ./*-["$pick"].$m.speed
  done
done
