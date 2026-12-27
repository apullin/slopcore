// The tests of the counters for each mode: ZicntrS, ZicntrSm and ZicntrU.
// Derived from riscv-arch-test: copyright, licences and changes in generator.h.
#include "privileged.h"

using std::string;

namespace {

const char kParts[] = R"(
@def counteren csr value
@direct csrw {csr}, {value}
@end
@def set_counterens value
@counteren mcounteren {value}
@if mode U
#ifdef S_SUPPORTED
@counteren scounteren {value}
#endif
@end
@end
@def use_counter
@case {tag}walking_{one}_{i}_read{high}
csrr x{read}, {name}{high}
@case {tag}walking_{one}_{i}_write{high}
csrw {name}{high}, zero  # read-only CSR: illegal instruction whatever the counterens hold
@end
@def use_both_halves
@use_counter
#if __riscv_xlen == 32
@let high h
@use_counter
@let high
#endif
@end
@def use_counter_i
@if i 0 1 2
@let name {i:cycle|time|instret}
@use_both_halves
@else
#if defined(ZIHPM_SUPPORTED) && defined(UDB_HPM_COUNTER_EN_{i})
@let name hpmcounter{i}
@use_both_halves
#endif
@end
@end
@# Walks a bit through {csrs}. {first} is ones or zeros for mcounteren, or
@# scounteren if that is to have ones.
@let first
@let tag
@let high
@def walk_counteren csrs
@regs read ones walk inv

@if first scounteren
#ifdef S_SUPPORTED
LI(x{ones}, -1)
@counteren scounteren x{ones}  # enable all counters for U-mode
#endif // S_SUPPORTED
@end
@if first ones
LI(x{ones}, -1)
@counteren mcounteren x{ones}  # enable all counters
@end
@if first zeros
@counteren mcounteren zero  # disable all counters
@end
LI(x{walk}, 1)
@let one 1
@for i 0..31
@for csr {csrs}
@counteren {csr} x{walk}  # set only the current bit
@end
@use_counter_i
slli x{walk}, x{walk}, 1
@end
LI(x{walk}, 1)
@let one 0
@for i 0..31
not x{inv}, x{walk}  # all bits but the current one
@for csr {csrs}
@counteren {csr} x{inv}  # clear only the current bit
@end
@use_counter_i
slli x{walk}, x{walk}, 1
@end
@free read ones walk inv
@end
@def count_while_inaccessible
@section cp_mcounter_inc_inaccessible: running in {mode} mode
@ enable counters and read instret
@ disable counters so instret is inaccessible in {mode} mode
@ re-enable counters; the instructions doing so retire while instret is inaccessible
@ read and sigupd change in instret
@regs old read

@case {mode}
# make counter accessible in {mode} mode
LI(x{read}, -1)
@set_counterens x{read}
csrr x{old}, instret
# make counter inaccessible in {mode} mode
@set_counterens zero
# make counter accessible in {mode} mode
@set_counterens x{read}
csrr x{read}, instret
sub x{read}, x{read}, x{old}
# SIGUPD the difference in instret
@check read
@free old read
@end
)";

// How many instructions retire around one, in M or U mode.
const char kRetired[] = R"(
@def prepare
#ifdef UDB_MCOUNTINHIBIT_IMPLEMENTED
@direct csrw mcountinhibit, zero  # run all counters
#endif // UDB_MCOUNTINHIBIT_IMPLEMENTED
@if mode U
@regs tmp
LI(x{tmp}, -1)
@set_counterens x{tmp}
@free tmp
@end
@end
@def count name instruction
@regs before after diff
@case {counter}_{name} | cp_instret_{name}
csrr x{before}, {counter}
{instruction}
@if name mret
1:
@end
@let where {name}_{mode}
@if where ebreak_M ebreak_U wfi_timeout_U
nop
@end
csrr x{after}, {counter}
sub x{diff}, x{after}, x{before}
@check diff

@free before after diff
@end
@prepare
@regs tmp
@section cp_instret_add: {counter} delta around add in {mode}-mode

@count add add x{tmp}, zero, zero  # instruction under test
@free tmp
@if mode M
@regs save mask
@section cp_instret_mret: minstret delta around mret (MPP = M)

csrr x{save}, mstatus
LI(x{mask}, 0x1800)  # MPP = M
or x{mask}, x{mask}, x{save}
csrw mstatus, x{mask}
LA(x{mask}, 1f)
csrw mepc, x{mask}
@count mret mret  # instruction under test
csrw mstatus, x{save}
@free save mask
@regs save tmp before after diff
#ifdef S_SUPPORTED
@section cp_instret_sret: minstret delta around sret (SPP = U)

csrr x{save}, sstatus
LI(x{tmp}, 0x100)
csrc sstatus, x{tmp}  # SPP = U
LA(x{tmp}, 1f)
csrw sepc, x{tmp}
LI(x{tmp}, -1)
csrw mcounteren, x{tmp}  # instret readable from U-mode
csrw scounteren, x{tmp}
@case minstret_sret | cp_instret_sret
csrr x{before}, minstret
sret  # instruction under test
1:
csrr x{after}, instret
RVTEST_TSBI_GOTO_MMODE
sub x{diff}, x{after}, x{before}
@check diff
csrw sstatus, x{save}

@free save tmp before after diff
#endif // S_SUPPORTED
@end
@prepare
@section cp_instret_ecall: ecall in {mode}-mode: {counter} delta recorded

@count ecall RVTEST_TSBI_ECALL_TEST
@section cp_instret_ebreak: ebreak in {mode}-mode: {counter} delta recorded

@count ebreak ebreak
@regs addr tmp
#ifdef RVMODEL_ACCESS_FAULT_ADDRESS
@section cp_instret_load_access_fault: Load access fault in {mode}-mode: {counter} delta recorded

LA(x{addr}, RVMODEL_ACCESS_FAULT_ADDRESS)
@count load_access_fault lw x{tmp}, 0(x{addr})
#endif // RVMODEL_ACCESS_FAULT_ADDRESS

@section cp_instret_load_misaligned: Load address misaligned in {mode}-mode: {counter} delta recorded

LA(x{addr}, scratch)
addi x{addr}, x{addr}, 1  # misalign by 1 byte
@count load_misaligned lw x{tmp}, 0(x{addr})
@free addr tmp
@prepare
@if mode U
@regs tmp
LI(x{tmp}, 0x200000)
@direct csrc mstatus, x{tmp}  # mstatus.TW = 0
@free tmp
@end
@let condition defined(UDB_WFI_FINITE)
@if mode U
@let condition defined(UDB_WFI_FINITE) && defined(UDB_WFI_U_MODE)
@end
#if {condition}
@section cp_instret_wfi_timeout: wfi in {mode}-mode with nothing armed: {counter} delta recorded

@direct csrw mie, zero
@if mode M
csrci mstatus, 8  # MIE = 0
@end
RVTEST_CLR_MTIME_INT_{mode}
@count wfi_timeout wfi  # no event armed
#endif // {condition}
#ifdef UDB_MTI_INTR_IMPL
@if mode M
@regs tmp
@section cp_instret_wfi_pending: wfi with timer interrupt pending and MIE = 0: no trap.

@direct csrw mie, zero
csrci mstatus, 8  # MIE = 0
LI(x{tmp}, 0x80)
@direct csrw mie, x{tmp}  # MTIE only
RVTEST_SET_MTIME_INT_SOON_M
1:
csrr x{tmp}, mip
andi x{tmp}, x{tmp}, 0x80  # mip.MTIP
beqz x{tmp}, 1b  # wait until MTIP is really pending
@count wfi_pending wfi  # already pending, not taken
RVTEST_CLR_MTIME_INT_M
@free tmp
@end
@if mode U
#ifdef UDB_WFI_U_MODE
@end
@section cp_instret_wfi_taken: wfi in {mode}-mode: timer interrupt taken, {counter} delta recorded

@regs before after diff
@regs count addr
@direct csrw mie, zero
@if mode M
csrci mstatus, MSTATUS_MIE
@end
LI(x{after}, 0x80)
@direct csrw mie, x{after}  # MTIE only
RVTEST_SET_MTIME_INT_SOON_{mode}
LA(x{addr}, rvtest_trap_count)
LREG x{count}, 0(x{addr})  # trap count before waiting
LI(x{diff}, 0)  # tally of instructions retired by the loop
@if mode M
csrsi mstatus, 8  # MIE = 1
@end
@case {counter}_wfi_taken | cp_instret_wfi_taken
csrr x{before}, {counter}
1:
LREG x{after}, 0(x{addr})  # trap count now
bne x{after}, x{count}, 2f  # interrupt taken: leave the loop
wfi
addi x{diff}, x{diff}, 5  # tally this trip
j 1b
2:
csrr x{after}, {counter}
sub x{after}, x{after}, x{diff}  # remove the timing-dependent part
sub x{diff}, x{after}, x{before}
@check diff
@if mode M
csrci mstatus, 8  # MIE = 0
@end
RVTEST_CLR_MTIME_INT_{mode}

@free before after diff count addr
@if mode U
#endif // UDB_WFI_U_MODE
@end
#endif // UDB_MTI_INTR_IMPL
#ifdef ZAWRS_SUPPORTED
@section cp_instret_wrs_nto: wrs.nto in {mode}-mode, no reservation: does not stall, {counter} delta recorded

@direct csrw mie, zero
@count wrs_nto wrs.nto  # instruction under test
@section cp_instret_wrs_sto: wrs.sto in {mode}-mode: short stall, {counter} delta recorded

@direct csrw mie, zero
@count wrs_sto wrs.sto  # instruction under test
#endif // ZAWRS_SUPPORTED
)";

}  // namespace

void ZicntrS(Test& t) {
  Script s{t, {{"cg", "ZicntrS_cg"}, {"mode", "S"}}};
  s(kParts);
  s(R"(
@chunk
@section cp_mcounteren_access_s: Write walking 1s and 0s to mcounteren.  Read from corresponding counter and counterh in S-mode
@walk_counteren mcounteren
@let first ones
@section cp_scounteren_access_s: Write walking 1s and 0s to scounteren with mcounteren = all 1s.  Read from corresponding counter and counterh in S-mode
@walk_counteren scounteren
RVTEST_TSBI_GOTO_UMODE
@let mode U
@section cp_scounteren_access_u: Write walking 1s and 0s to scounteren with mcounteren = all 1s.  Read from corresponding counter and counterh in U-mode
@walk_counteren scounteren
@let first
@section cp_mscounteren_access_u: Write walking 1s and 0s to both mcounteren and scounteren (same value in each).  Read from corresponding counter and counterh in U-mode
@walk_counteren mcounteren scounteren
RVTEST_TSBI_GOTO_SMODE
@let mode S
@count_while_inaccessible
)");
}

void ZicntrSm(Test& t) {
  Script s{t, {{"cg", "ZicntrSm_cg"}, {"mode", "M"}, {"counter", "minstret"}}};
  s(kParts);
  s(R"(
@chunk
#ifdef U_SUPPORTED
@section cp_mcounteren_access_m: Write walking 1s and 0s to mcounteren.  Read from corresponding counter and counterh in M-mode
@walk_counteren mcounteren
#endif // U_SUPPORTED
#ifdef S_SUPPORTED
@for first ones zeros
@let tag mcounteren_{first}_
@section cp_scounteren_access_m: Write walking 1s and 0s to scounteren with mcounteren = all {first}.  Read from corresponding counter and counterh in M-mode
@walk_counteren scounteren
@end
#endif // S_SUPPORTED
)");
  s(kRetired);
}

void ZicntrU(Test& t) {
  Script s{t, {{"cg", "ZicntrU_cg"}, {"mode", "U"}, {"counter", "instret"}}};
  s(kParts);
  s(R"(
@chunk
@let first scounteren
@section cp_mcounteren_access_u: If S_SUPPORTED, write scounteren = 1s.  Write walking 1s and 0s to mcounteren.  Read from corresponding counter and counterh in U-mode
@walk_counteren mcounteren
@count_while_inaccessible
)");
  s(kRetired);
}
