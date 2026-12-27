#!/bin/bash
# Boot Linux on the RTL SoC and check the console log: the end marker must
# appear, and before it no kernel error or warning, no failed driver and no
# OpenSBI trap error. sim/test_run_linux_boot.sh checks this script.
#
# Usage: run_linux_boot.sh <soc_rtl_tb> <dir> <uart.log>
# <dir> holds fw_jump.bin, Image-initramfs and slop.dtb (sw/linux/README.md).
# MAX_CYCLES: default 500 million; a good boot takes about 115 million.
set -uo pipefail
TB=$1 DIR=$2 LOG=$3
BAD='Oops|BUG:|WARNING:|cut here|Call Trace:|Kernel panic|Unable to handle|unhandled signal|rcu.*stall|lockup|blocked for more than|failed with error|initcall .* returned -|sbi_trap_error'
# These five give up on every good boot: the SoC has no DMI table, no EFI and
# no cache description in its device tree, and the core no hypervisor (KVM).
EXPECTED='initcall (dmi_id_init|cacheinfo_sysfs_init|esrt_sysfs_init|efi_shutdown_init|riscv_kvm_init)\+'
rm -f "$LOG"
start=$(date +%s)
# The testbench writes the console to stdout (and LOG), its verdict to stderr.
# If a check in the RTL fails, the simulator says so on stdout and stops.
end=$("$TB" "${MAX_CYCLES:-500000000}" \
  --load 0x80000000="$DIR/fw_jump.bin" \
  --load 0x80200000="$DIR/Image-initramfs" \
  --load 0x83000000="$DIR/slop.dtb" \
  --uart-log "$LOG" --exit-string SLOP_LINUX_BOOT_OK \
  --fail-string "Kernel panic" 2>&1 > "$LOG.stdout" | tail -1)
rc=$?
wall="$(( $(date +%s) - start )) s"
if grep -a -n -E "$BAD" "$LOG" | grep -v -E "$EXPECTED" ||
   ! grep -a -q SLOP_LINUX_BOOT_OK "$LOG" || [ "$rc" -ne 0 ]; then
  echo "--- end of $LOG"; tail -20 "$LOG"
  grep -a -A2 '%Error' "$LOG.stdout"
  echo "LINUX BOOT FAIL: $end, $wall"
  exit 1
fi
echo "LINUX BOOT PASS: $end, no kernel errors or warnings, no failed driver, $wall"
