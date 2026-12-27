// The tests of M-mode: Sm.
// Derived from riscv-arch-test: copyright, licences and changes in generator.h.
#include "privileged.h"

using std::string;

namespace {

const char kMcause[] = R"(
@chunk mcause
@let cg Sm_mcause_cg
@regs save check temp
csrr x{save}, mcause     # save CSR before testing it
@section cp_mcause_write_exception: with interrupt = 0: test writing each exception cause
@for i 0..23
@if i 14 17

# Exception cause {i} is reserved
@else
@if i 10 20..23
#ifdef H_SUPPORTED
@end
@if i 16
#ifdef SSDBLTRP_SUPPORTED
@end
@if i 18
#if defined(ZICFILP_SUPPORTED) || defined(ZICFISS_SUPPORTED)
@end
@if i 19
#ifdef SM1P13P0_OR_LATER_SUPPORTED
@end

# Testcase: set mcause to exception cause {i}
LI(x{check}, {i})
@case b_{i}
@write mcause check
@if i 10 16 18..23
#endif
@end
@end
@end
@section cp_mcause_write_interrupt: with interrupt = 1: test writing each interrupt cause

SET_MSB(x{temp})  # set x{temp} to have msb = 1 for interrupt tests
@for i 1 2 3 5 6 7 9..13
@if i 2 6 10 12
#ifdef H_SUPPORTED
@end
@if i 13
#ifdef SSCOFPMF_SUPPORTED
@end

# interrupt cause {i}
LI(x{check}, {i})
or x{check}, x{check}, x{temp}          # set interrupt bit
@case b_{i}
@write mcause check
@if i 2 6 10 12 13
#endif
@end
@end

csrw mcause, x{save}       # restore CSR
@free save check temp
)";

const char kMstatusSd[] = R"(
@chunk mstatus_sd
@let cg Sm_mstatus_cg
@section cp_mstatus_sd_write: Write all combinations of mstatus.SD = {0/1}, FS/XS/VS = {00, 01, 10, 11}
@ mstatus.SD is read-only, so nothing should happen
@regs save check reg1 reg2 reg3

@sweep_sd mstatus
@free save check reg1 reg2 reg3
)";

const char kInstructions[] = R"(
@chunk inst
@let cg Sm_mprivinst_cg
@section cp_mprivinst: Execute ecall and ebreak
@ Should cause an exception

@case ecall
RVTEST_TSBI_ECALL_TEST  # test ecall to execution environment that just returns
# ecall returns xepc in a0 (x10).  Store a0 in signature as proof ecall took place.
@check 10

@case ebreak
ebreak                # test ebreak instruction
@regs bit medeleg
#if defined(SV39_SUPPORTED) || defined(SV32_SUPPORTED)
@section cp_sfence_tvm: Execute sfence.vma in M-mode and S-mode under both mstatus.TVM settings
@ TVM restricts S-mode only: TVM=1 raises an illegal instruction there.
@ M-mode, and S-mode with TVM=0, execute it with no trap.

# Setup
csrr x{medeleg}, medeleg          # save medeleg
csrci medeleg, 1 << 2          # illegal instructions trap to M-mode
LI(x{bit}, 0x100000)          # mstatus.TVM bit
@for tvm 0 1

# Testcase: sfence.vma with tvm = {tvm}
{tvm:csrc|csrs} mstatus, x{bit}          # {tvm:clear|set} TVM bit
@case sfence_vma_m_tvm{tvm}
sfence.vma             # permitted in M-mode whatever TVM says
RVTEST_TSBI_GOTO_SMODE      # TVM restricts S-mode only
@case sfence_vma_s_tvm{tvm}
sfence.vma             # test sfence.vma instruction
RVTEST_TSBI_GOTO_MMODE      # back to M-mode to twiddle mstatus.TVM
@end

csrc mstatus, x{bit}          # clear TVM bit
csrw medeleg, x{medeleg}          # restore medeleg
#endif // defined(SV39_SUPPORTED) || defined(SV32_SUPPORTED)
@free bit medeleg
)";

const char kReturns[] = R"(
@chunk xret
@section cp_mret: Execute mret while sweeping cross-product of mpp, mprv, mpie, mie
@regs save check reg1 reg2 reg3

csrr x{save}, mstatus        # read and save mstatus
  # set up x{reg1} with mstatus except MPP, MPRV, MPIE, MIE cleared
LI(x{reg2}, 0x21888)          # x{reg2} has all MPP, MPRV, MPIE, MIE bits set (bits [12:11], [17], [7], [3], respectively)
not x{reg2}, x{reg2}              # x{reg2} has all but MPP, MPRV, MPIE, MIE bits set
and x{reg1}, x{save}, x{reg2}         # clear MPP, MPRV, MPIE, MIE bits
@for mpp 3 1 0
@if mpp 0 1
#ifdef {mpp:U|S}_SUPPORTED
@end
@for mprv 0 1
@for mpie 0 1
@for mie 0 1
@let binname mpp_{mpp:b2}_mprv_{mprv}_mpie_{mpie}_mie_{mie}
@let fields mpp<<11|mprv<<17|mpie<<7|mie<<3

# mret with mpp = {mpp:b2} mprv = {mprv} mpie = {mpie} mie = {mie}
LI(x{check}, 0x{fields:x8})
or x{check}, x{check}, x{reg1}         # value to write to mstatus with MPP/MPRV/MPIE/MIE bits set/clear
LA(x{reg3}, 1f)              # return address after mret
csrw mepc, x{reg3}          # set mepc to return address
csrw mstatus, x{check}       # write mstatus with MPP/MPRV/MPIE/MIE bits set/clear
@case {binname}_wval
mret                     # test mret instruction
addi x{check}, zero, -1       # should not be executed
1:                         # mret should return to here
@check check
RVTEST_TSBI_GOTO_MMODE       # mret may have returned to S or U mode; get back to M for the readback
@case {binname}_rval
@read mstatus check
@end
@end
@end
@if mpp 0 1
#endif // {mpp:U|S}_SUPPORTED
@end
@end

csrw mstatus, x{save}    # restore CSR
@free save check reg1 reg2 reg3
@section cp_sret: Execute sret while sweeping cross-product of mprv, spp, spie, sie, tsr
@ If S-mode is not implemented, sret should raise an illegal instruction exception
@ Otherwise, go to S or U mode depending on SPP.  SIE <- SPIE.  SPIE <- 1.  MPRV <- 0. SPP <- 0 (U-mode).  TSR has no effect.
@regs save check reg1 reg2 reg3

csrr x{save}, mstatus        # read and save mstatus
  # set up x{reg1} with mstatus except MPRV, SPP, SPIE, SIE, TSR cleared
LI(x{reg2}, 0x420122)          # x{reg2} has all MPRV, SPP, SPIE, SIE, TSR bits set (bits [17], [8], [5], [1], [22] respectively)
not x{reg2}, x{reg2}              # x{reg2} has all but MPRV, SPP, SPIE, SIE, TSR bits set
and x{reg1}, x{save}, x{reg2}          # clear MPRV, SPP, SPIE, SIE, TSR bits
@for spp 0 1
@for mprv 0 1
@for spie 0 1
@for sie 0 1
@for tsr 0 1
@let binname spp_{spp}_mprv_{mprv}_spie_{spie}_sie_{sie}_tsr_{tsr}
@let fields mprv<<17|spp<<8|spie<<5|sie<<1|tsr<<22

# sret with mprv = {mprv} spp = {spp} spie = {spie} sie = {sie} tsr = {tsr}
LI(x{check}, 0x{fields:x8})
or x{check}, x{check}, x{reg1}          # value to write to mstatus with MPRV/SPP/SPIE/SIE/TSR bits set/clear
LA(x{reg3}, 1f)             # return address after sret
#ifdef S_SUPPORTED
csrw sepc, x{reg3}         # set sepc to return address. Note that sepc does not exist if S-mode is not implemented, and this test will break if writing it hangs
#endif // S_SUPPORTED
csrw mstatus, x{check}       # write mstatus with MPRV/SPP/SPIE/SIE/TSR bits set/clear
@case {binname}_wval
sret                    # test sret instruction
addi x{check}, zero, -1       # should not be executed
1:                        # sret should return to here
@check check
RVTEST_TSBI_GOTO_MMODE       # make sure we return to machine mode
@case {binname}_rval
@read mstatus check
@end
@end
@end
@end
@end

csrw mstatus, x{save}    # restore CSR
@free save check reg1 reg2 reg3
@regs save check reg1 reg2 reg3
#ifdef S_SUPPORTED
@section cp_sret_s: Execute sret from S-mode while sweeping cross-product of sstatus.spp, spie, sie; mstatus.tsr
@ Go to S or U mode depending on SPP.  SIE <- SPIE.  SPIE <- 1.  MPRV <- 0. SPP <- 0 (U-mode).  TSR causes illegal instruction.

# Setup
csrr x{save}, sstatus        # read and save sstatus
csrci medeleg, 1 << 2          # turn off delegating illegal instruction exceptions so TSR won't cause a trap loop on sret
  # set up x{reg1} with sstatus except SPP, SPIE, SIE cleared
LI(x{reg2}, 0x122)          # x{reg2} has all SPP, SPIE, SIE bits set (bits [8], [5], [1] respectively)
not x{reg2}, x{reg2}              # x{reg2} has all but SPP, SPIE, SIE bits set
and x{reg1}, x{save}, x{reg2}          # clear SPP, SPIE, SIE bits
@for tsr 1 0

# Set mstatus.TSR
RVTEST_TSBI_GOTO_MMODE      # enter machine mode for twiddling mstatus.TSR
LI(x{check}, 4194304)  # mstatus.TSR bit
@if tsr 1
csrs mstatus, x{check}          # set TSR bit
@else
csrc mstatus, x{check}          # clear TSR bit
@end
RVTEST_TSBI_GOTO_SMODE # return to supervisor mode to execute sret tests
@let bin_end _tsr_{tsr}
@let text_end , tsr = {tsr}
@let back       # We might be coming from U-mode
@sweep_sret
@end

csrw sstatus, x{save}    # restore CSR
RVTEST_TSBI_GOTO_MMODE      # back to M-mode to touch medeleg
csrsi medeleg, 1 << 2          # restore delegating illegal instructions
#endif // S_SUPPORTED
@free save check reg1 reg2 reg3
)";

const char kCounters[] = R"(
@def access_counter csr
@regs save temp check

# Counter Access Tests for {csr}
csrr x{save}, {csr}    # Save CSR
#if __riscv_xlen == 64
LI(x{temp}, 0x123456789ABCFFFF)   # x{temp} = 64-bit pattern
#else
LI(x{temp}, 0x1234FFFF)           # x{temp} = 32-bit pattern
#endif
@case {csr}_csrrw_some
csrw {csr}, x{temp}     # Write nonzero to CSR
@check_near

@case {csr}_csrrw0
csrw {csr}, zero   # Write all 0s to CSR
@check_small

@case {csr}_csrs_some
csrs {csr}, x{temp}    # Set some CSR bits
@check_near

@case {csr}_csrrc_all
LI(x{temp}, -1)              # all 1s
csrc {csr}, x{temp}    # Clear all CSR bits
@check_small

csrw {csr}, x{save}       # Restore CSR
@free save temp check
@end
@def check_near
csrr x{check}, {csr}    # Read back CSR to check
sub x{check}, x{check}, x{temp}   # Difference between read value and written value
sltiu x{check}, x{check}, 0x000007FF  # Check difference < 0x7FF to allow for counter increments
@check check
@end
@def check_small
csrr x{check}, {csr}    # Read back CSR to check
sltiu x{check}, x{check}, 0x000007FF  # Check value < 0x7FF to allow for counter increments
@check check
@end
@chunk mcsr_cntr
@let cg Sm_mcsr_cg
@section cp_cntr_access: Read, write nonzero, write all 0s, set nonzero, set all 0s, restore all M-mode counters
@access_counter mcycle
@access_counter minstret
@for i 3..31
@access_counter mhpmcounter{i}
@end

// RV32-only h CSRs
#if __riscv_xlen == 32
@access_counter mcycleh
@access_counter minstreth
@for i 3..31
@access_counter mhpmcounter{i}h
@end
#endif
@regs r1 r2
@for i 0 2
@let name {i:mcycle||minstret}
@section cp_inhibit_{name}: Inhibit {name}
@if i 0
#ifdef UDB_MCOUNTINHIBIT_IMPLEMENTED
@end
#ifdef UDB_COUNTINHIBIT_EN_{i} // mcountinhibit.{i:CY||IR} may be read-only zero
LI(x{r1}, 0b{i:1||100})        # inhibit {name}
csrw mcountinhibit, x{r1}        # inhibit {name}
csrr x{r1}, {name}        # read {name}
@for n 1..5
nop
@end
nop # wait a bit
@case 
csrr x{r2}, {name}        # read {name} again
sub x{r2}, x{r2}, x{r1}          # difference should be 0
@check r2
#endif // UDB_COUNTINHIBIT_EN_{i}
@end
#endif // UDB_MCOUNTINHIBIT_IMPLEMENTED
@section cp_mtime_write: Write mtime and read back time if supported
#ifdef RVMODEL_MTIME_ADDRESS
LI(x{r1}, 42)        # value to write to mtime
LA(x{r2}, RVMODEL_MTIME_ADDRESS)        # load address of mtime
SREG x{r1}, 0(x{r2})        # write mtime = 42 using memory-mapped I/O
fence o, i        # order the mtime write before the time read
@case 
csrr x{r2}, time        # read time
sub x{r2}, x{r2}, x{r1}          # difference should be small
sltiu x{r2}, x{r2}, 100          # signature is 1 only if time is within 100 above the written value
@check r2

#if __riscv_xlen == 32
LI(x{r1}, 67)        # value to write to mtimeh
LA(x{r2}, RVMODEL_MTIME_ADDRESS)        # load address of mtimeh
SREG x{r1}, 4(x{r2})        # write mtimeh = 67 using memory-mapped I/O
fence o, i        # order the mtimeh write before the timeh read
@case h
csrr x{r2}, timeh        # read timeh
sub x{r2}, x{r2}, x{r1}          # difference should be zero
@check r2
#endif
#endif
@free r1 r2
@regs val val2 temp counter
#ifdef UDB_MCOUNTINHIBIT_IMPLEMENTED
csrw mcountinhibit, x0    # Clear inhibit register
#endif // UDB_MCOUNTINHIBIT_IMPLEMENTED
@section cp_mcycle_wraparound: Write max value to mcycle and verify it wraps around cleanly
LI(x{temp}, -1)                    # Load all-ones
#if __riscv_xlen == 32
csrw mcycleh, x{temp}             # Set upper 32 bits of mcycle to maximum (RV32 only)
#endif
@case mcycle_wrap
csrw mcycle, x{temp}             # Set mcycle to its maximum value
LI(x{counter}, 100)                # Wait loop for counter ticks
1:
nop
addi x{counter}, x{counter}, -1
bnez x{counter}, 1b
csrr x{val}, mcycle               # Read mcycle after the bounded wait
sltiu x{val}, x{val}, 1000       # Pass if mcycle wrapped to a small value
#if __riscv_xlen == 32
csrr x{val2}, mcycleh             # Read upper 32 bits after the bounded wait
sltiu x{val2}, x{val2}, 1        # Pass if upper 32 bits wrapped to zero
and x{val}, x{val}, x{val2}    # Pass only if both wraparound conditions are met
#endif
@check val

@section cp_minstret_wraparound: Write max value to minstret and verify it wraps around cleanly
LI(x{temp}, -1)                    # Load all-ones
#if __riscv_xlen == 32
csrw minstreth, x{temp}           # Set upper 32 bits of minstret to maximum (RV32 only)
#endif
@case minstret_wrap
csrw minstret, x{temp}            # Set minstret to its maximum value
nop
csrr x{val}, minstret             # Read minstret after wraparound
#if __riscv_xlen == 32
csrr x{val2}, minstreth           # Read upper 32 bits after wraparound
#endif
@check val
#if __riscv_xlen == 32
@check val2
#endif

@section cp_mtime_wraparound: Write all-ones to memory-mapped mtime and verify it wraps around cleanly
#ifdef RVMODEL_MTIME_ADDRESS
LA(x{temp}, RVMODEL_MTIME_ADDRESS) # base address of mtime
LI(x{val}, -1)                     # all-ones
#if __riscv_xlen == 32
SREG x{val}, 4(x{temp})          # write all-ones to the upper half (RV32 only)
#endif
@case mtime_wrap
SREG x{val}, 0(x{temp})          # write all-ones to the base word; arms the counter
LI(x{counter}, 100000)            # wrap threshold; too big for an sltiu immediate (12-bit signed)
LI(x{val}, 20000)                 # bounded poll iterations (models tick mtime at different rates)
1:
LREG x{val2}, 0(x{temp})         # read raw lower half
bltu x{val2}, x{counter}, 2f     # wrapped to a small value -> done
addi x{val}, x{val}, -1
bnez x{val}, 1b
2:
sltu x{val}, x{val2}, x{counter}  # pass if mtime wrapped to a small value
#if __riscv_xlen == 32
LREG x{val2}, 4(x{temp})         # read raw upper half after the bounded wait
sltiu x{val2}, x{val2}, 1         # pass if upper half wrapped to zero
and x{val}, x{val}, x{val2}     # pass only if both halves wrapped
#endif
@check val
#endif

@free val val2 temp counter
)";

// ---- the CSRs of M-mode ----

constexpr uint64_t Bits(std::initializer_list<int> bits) {
  uint64_t mask = 0;
  for (int bit : bits) mask |= uint64_t(1) << bit;
  return mask;
}
// Not UBE, SXL, UXL, SBE and MBE.
const uint64_t kMstatus = Bits({1, 3, 5, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 31,
                                38, 39, 41, 42, 63});
// FIOM, LPE, SSE, CBIE, CBCFE, CBZE, PMM, DTE, ADUE, PBMTE, STCE
const uint64_t kMenvcfg = Bits({0, 2, 3, 4, 5, 6, 7, 32, 33, 59, 61, 62, 63});
// USEED, SSEED, MLPE, PMM, not the bits that lock the PMP
const uint64_t kMseccfg = Bits({8, 9, 10, 32, 33});

std::vector<Csr> MachineCsrs() {
  std::vector<Csr> csrs = {{"medeleg", 0xdbbfe}, {"mideleg", 0xffff}, {"mie", 0xffff}, {"mtvec", 2}, {"mcounteren"},
                           {"mscratch"}, {"mepc"}, {"mtval"}, {"mip", 0xffff}};
  for (int i = 3; i < 32; i++) csrs.push_back({F("mhpmevent{}", i), 0});
  return csrs;
}
const Csr kInhibit = {"mcountinhibit", 7}, kMedelegh = {"0x312", 0};
const Csr kMstatush = {"mstatush", kMstatus >> 32 & 0x7fffffff}, kMenvcfgh = {"menvcfgh", kMenvcfg >> 32},
          kMseccfgh = {"mseccfgh", kMseccfg >> 32};

void AccessCsrs(Script& s) {
  auto access = [&s](const Csr& csr) { CsrAccess(s, csr); };
  auto masked = [&s](const Csr& csr) {
    Script other = s;
    other["cp"] = "cp_mcsr_access_masked";
    CsrAccess(other, csr, true);
  };
  s(R"(
@chunk mcsr_access
@header cp_mcsr_access: Read, write all 1s, write all 0s, set all 1s, set all 0s, restore all M-mode CSRs
@chunk
)");
  masked({"mstatus", kMstatus});
  for (const Csr& csr : MachineCsrs()) {
    s("@chunk");
    access(csr);
  }
  s("\n@chunk\n\n#ifdef UDB_MCOUNTINHIBIT_IMPLEMENTED\n");
  access(kInhibit);
  s("\n#endif // UDB_MCOUNTINHIBIT_IMPLEMENTED\n@chunk\n\n#ifdef SM1P12P0_OR_LATER_SUPPORTED\n");
  masked({"menvcfg", kMenvcfg});
  s("\n#endif\n\n#ifdef MSECCFG_SUPPORTED\n");
  masked({"mseccfg", kMseccfg});
  s(R"(
#endif

// Read-Only CSRs
@for csr mvendorid mimpid marchid mhartid
@access {csr}
@end

#ifdef SM1P12P0_OR_LATER_SUPPORTED
@access mconfigptr
#endif

// RV32-only h CSRs
#if __riscv_xlen == 32

#ifdef SM1P12P0_OR_LATER_SUPPORTED
)");
  masked(kMstatush);
  masked(kMenvcfgh);
  s("\n#endif //  SM1P12P0_OR_LATER_SUPPORTED\n\n#ifdef MSECCFG_SUPPORTED\n");
  masked(kMseccfgh);
  s("\n#endif // MSECCFG\n\n#ifdef SM1P13P0_OR_LATER_SUPPORTED\n");
  access(kMedelegh);
  s("\n#endif // SM1P13P0_OR_LATER_SUPPORTED\n#endif // xlen = 32\n");
}

void WalkCsrs(Script& s) {
  auto walk = [&s](const Csr& csr) { CsrWalk(s, csr); };
  auto masked = [&s](const Csr& csr, const std::vector<Reserved>& reserved = {}) {
    Script other = s;
    other["cp"] = "cp_mcsrwalk_masked";
    CsrWalk(other, csr, {0, true, reserved, true});
  };
  s(R"(
@chunk mcsr_walk
@header cp_mcsrwalk: Set and clear each bit individually in all writable M-mode CSRs
@chunk
)");
  masked({"mstatus", kMstatus}, {{"mpp", 11, 2, 2}, {"mpp", 11, 2, 1, "S_SUPPORTED"}});
  s(R"(
@chunk
@let mask 0x1000000
@regs envcfg status bit check

#ifdef SSDBLTRP_SUPPORTED
# mstatus.SDT with menvcfg.DTE = 1
#if __riscv_xlen == 64
csrr x{envcfg}, menvcfg
LI(x{bit}, 576460752303423488)
csrs menvcfg, x{bit}    # DTE = 1
#else
csrr x{envcfg}, menvcfgh
LI(x{bit}, 134217728)
csrs menvcfgh, x{bit}    # DTE = 1
#endif
csrr x{status}, mstatus
LI(x{bit}, 16777216)
csrs mstatus, x{bit}    # SDT = 1
@case csrs_sdt | cp_mstatus_sdt_dte
@read mstatus check bit
csrc mstatus, x{bit}    # SDT = 0
@case csrc_sdt | cp_mstatus_sdt_dte
@read mstatus check bit
csrw mstatus, x{status}
#if __riscv_xlen == 64
csrw menvcfg, x{envcfg}
#else
csrw menvcfgh, x{envcfg}
#endif
#endif // SSDBLTRP_SUPPORTED
@free envcfg status bit check
)");
  for (const Csr& csr : MachineCsrs()) {
    if (csr.name == "mepc" || csr.name == "mtval") continue;  // in AddressCsrs
    s("@chunk");
    walk(csr);
  }
  s("\n@chunk\n\n#ifdef UDB_MCOUNTINHIBIT_IMPLEMENTED\n");
  walk(kInhibit);
  s("\n#endif // UDB_MCOUNTINHIBIT_IMPLEMENTED\n\n#ifdef SM1P12P0_OR_LATER_SUPPORTED\n");
  masked({"menvcfg", kMenvcfg}, {{"cbie", 4, 2, 2}, {"pmm", 32, 2, 1}});
  s("\n#endif\n\n#ifdef MSECCFG_SUPPORTED\n");
  masked({"mseccfg", kMseccfg}, {{"pmm", 32, 2, 1}});
  s(R"(
#endif
@chunk
// RV32-only h CSRs
#if __riscv_xlen == 32

#ifdef SM1P12P0_OR_LATER_SUPPORTED
)");
  masked(kMstatush);
  masked(kMenvcfgh);
  s("\n#endif // SM1P12P0_OR_LATER_SUPPORTED\n\n#ifdef MSECCFG_SUPPORTED\n");
  masked(kMseccfgh);
  s("\n#endif // MSECCFG\n\n#ifdef SM1P13P0_OR_LATER_SUPPORTED\n");
  walk(kMedelegh);
  s("\n#endif // MEDELEGH\n#endif // __riscv_xlen == 32\n");
}

void SupervisorCsrs(Script& s) {
  s(R"(
@chunk scsr_from_m
@header cp_scsr_from_m: Read, write all 1s, write all 0s, set all 1s, set all 0s, restore all S-mode CSRs from M-mode
#ifdef S_SUPPORTED
)");
  for (const Csr& csr : kSupervisorCsrs) CsrAccess(s, csr);
  s(R"(

#ifdef S1P12P0_OR_LATER_SUPPORTED
@access senvcfg

#endif // S1P12P0_OR_LATER_SUPPORTED
#endif // S_SUPPORTED
@chunk satp_from_m
@header cp_satp_from_m: Read satp from M-mode with mstatus.TVM = 1 and 0
@regs temp tvm
#ifdef S_SUPPORTED
LI(x{tvm}, 0x00100000) # mstatus.TVM (bit 20)
csrs mstatus, x{tvm}
@case tvm_enabled
csrr x{temp}, satp # read satp with mstatus.TVM = 1; TVM only traps S-mode, so expect no trap
csrc mstatus, x{tvm}
@case tvm_disabled
csrr x{temp}, satp # read satp with mstatus.TVM = 0; expect no trap.  Value is WARL and unpredictable so don't sigupd it
#endif // S_SUPPORTED
@free temp tvm
@chunk satp_from_s
@header cp_satp_from_s: Read satp from S-mode with mstatus.TVM = 1 and 0
@regs temp tvm
#ifdef S_SUPPORTED
LI(x{tvm}, 0x00100000) # mstatus.TVM (bit 20)
csrs mstatus, x{tvm}
RVTEST_TSBI_GOTO_SMODE
@case tvm_enabled
csrr x{temp}, satp # read satp from S-mode with mstatus.TVM = 1; expect illegal instruction trap
RVTEST_TSBI_GOTO_MMODE
csrc mstatus, x{tvm}
RVTEST_TSBI_GOTO_SMODE
@case tvm_disabled
csrr x{temp}, satp # read satp from S-mode with mstatus.TVM = 0; expect no trap.  Value is WARL and unpredictable so don't sigupd it
RVTEST_TSBI_GOTO_MMODE
#endif // S_SUPPORTED
@free temp tvm
)");
}

// What sstatus, sie and sip show of mstatus, mie and mip.
const char kShadow[] = R"(
@let suffix
@def shadow to from
@let mask 0x3eee
@if to mstatus sstatus
@let mask 0xcffffffcf
@end

# Testcase: shadow CSR test for writing {to} and reading {from} with mask {mask}
LI(x{rmask}, {mask}) # mask specifying bits to keep
csrr x{rsave}, {to}       # save original value of {to}
csrw {to}, x{r1}       # write many 1s to {to}
@case {to}_{from}_1s{suffix}
@read {from} r2 rmask
csrw {to}, x0       # write all 0s to {to}
@case {to}_{from}_0s{suffix}
@read {from} r2 rmask
csrw {to}, x{rsave}       # write back saved value of {to}
@end
@def alias csr bin comment
# {comment}
@case {bin}
@read {csr} r2
@end
@chunk shadow
@header cp_shadow: Check that values written to shadowed registers are consistent between machine and supervisor mode
@regs r1 r2 rmask rsave
#ifdef S_SUPPORTED
LI(x{r1}, 0x007FFFBF) # skip UBE, UXL bits which would cause weird behavior
@shadow mstatus sstatus
@shadow sstatus mstatus
LI(x{r1}, 0xFFFF) # all interrupts
# Without delegation, S-mode should not see any of the M-mode interrupts
csrw mideleg, zero # disable delegation
@for deleg 0 1
@if deleg 1
# With delegation, S-mode should see the delegated M-mode interrupts
csrw mideleg, x{r1} # delegate all interrupts to S-mode
@let suffix _deleg
@end
@shadow mie sie
@shadow mip sip
@shadow sie mie
@shadow sip mip
@end
# Test mip/sip and mie/sie with delegation on and off
LI(x{r1}, 0x3EEE) # all S-, VS-, and M-level interrupts
csrw mideleg, zero # delegate nothing
csrw mie, zero
csrw mip, zero
@alias sip sip_readback_zero sip reads zero
@alias sie sie_readback_zero sie reads zero
csrw mip, x{r1} # set all writable interrupts in mip
@alias sip sip_readback_zero_masked sip reads zero because nothing is delegated
csrw sip, zero # ignored because nothing is delegated
@alias mip mip_readback_nonzero_masked mip keeps its value because the sip write is ignored
csrw mip, zero
csrw mie, x{r1} # set all writable interrupts in mie
@alias sie sie_readback_zero_masked sie reads zero because nothing is delegated
csrw sie, zero # ignored because nothing is delegated
@alias mie mie_readback_nonzero_masked mie keeps its value because the sie write is ignored
csrw mie, zero

csrw mideleg, x{r1} # delegate all delegable interrupts to S-mode
@alias sip sip_readback_zero_2 sip reads zero
@alias sie sie_readback_zero_2 sie reads zero
csrw mip, x{r1} # set all interrupts in mip
@alias sip sip_readback_nonzero sip reads the delegated bits
csrw sip, zero # clears SSIP and LCOFIP; STIP and SEIP are read-only in sip
@alias mip mip_readback_partiallyzero mip typically keeps STIP and SEIP
csrw mie, x{r1} # set all interrupts in mie
@alias sie sie_readback_nonzero_deleg sie reads the delegated bits
csrw sie, zero # clears every delegated S-level enable
@alias mie mie_readback_m_only_deleg mie keeps only the M-level enables

# Delegate one interrupt at a time; sip and sie show just that bit
csrw mip, x{r1} # set all interrupts in mip
csrw mie, x{r1} # set all interrupts in mie
@for bit 1 5 9 13 3 7 11 2 6 10
@let name {bit:|SSI|VSSI|MSI||STI|VSTI|MTI||SEI|VSEI|MEI||LCOFI}
LI(x{r1}, {bit:bit})
csrw mideleg, x{r1} # delegate only {name}
@alias sip deleg_sip_{name} sip reads only {name}P if delegable
@alias sie deleg_sie_{name} sie reads only {name}E if delegable
@end
csrw mip, zero # restore mip
csrw mie, zero # restore mie
csrw mideleg, zero # restore mideleg
#endif // S_SUPPORTED
@free r1 r2 rmask rsave
)";

const char kMisa[] = R"(
@def mxl bin access
@case {bin}
{access}
csrr x{rr}, misa          # read misa to check MXL bits are unchanged
and x{rr}, x{rr}, x{rboth} # mask off bits below MXL
@check rr

@end
@# Writes a value that must not read back the same in the bits of the mask.
@def dependency value mask bin comment
@regs r1 rmask rfail rorig
# Write {comment}. Error if this reads back the same.
csrr x{rorig}, misa # save original value of misa
LI(x{rfail}, {value}) # Illegal value to write to misa and read back
LI(x{rmask}, {mask}) # bits to check
@case {bin}
csrw misa, x{rfail} # attempt to write misa
csrr x{r1}, misa # read back
csrw misa, x{rorig} # restore original value of misa
and x{r1}, x{r1}, x{rmask} # Mask off don't care bits
xor x{r1}, x{r1}, x{rfail} # Zero result means failing condition observed
seqz x{r1}, x{r1}  # 1 indicates illegal outcome.  Ref model should always produce 0
@check r1

@free r1 rmask rfail rorig
@end
@chunk misa
@header cp_misa_mxl: Set, clear, write misa.MXL.  Should not change
@regs rmisasave rmsb rmsb2 rboth rr
# Save misa
csrr x{rmisasave}, misa      # save misa
# Load 1s into msb and msb-1 corresponding to misa.MXL bitfields
LI(x{rmsb}, -1)           # all 1s
srli x{rmsb}, x{rmsb}, 1  # all 1s except msb = 0
not x{rmsb}, x{rmsb}      # 1 in msb (works regardless of XLEN)
srli x{rmsb2}, x{rmsb}, 1 # 1s in msb-1
or x{rboth}, x{rmsb}, x{rmsb2} # 1s in both msb and msb-1

@mxl csrc_11 csrc misa, x{rboth}       # attempt to clear both MXL bits
@mxl csrs_11 csrs misa, x{rboth}       # attempt to set both MXL bits
@mxl csrw_00 csrw misa, zero           # attempt to write 00 to MXL bits
@mxl csrw_01 csrw misa, x{rmsb2}       # attempt to write 01 to MXL bits
@mxl csrw_10 csrw misa, x{rmsb}        # attempt to write 10 to MXL bits
@mxl csrw_11 csrw misa, x{rboth}       # attempt to write 11 to MXL bits
csrw misa, x{rmisasave}    # restore misa
@free rmsb rmsb2 rboth rr
@chunk misa
@header cp_misa_dependencies: Attempt to write incompatible values to misa and check illegal combinations do not occur
@dependency 0b00000000000000000100010000 0b00000000000000000100010000 i1e1 I = 1, E = 1
@dependency 0b00000000000000000000000000 0b00000000000000000000000000 i0e0 I = 0, E = 0
@dependency 0b00000000000000000000001000 0b00000000000000000000101000 f0d1 F=0, D = 1
@dependency 0b00000000010000000000100000 0b00000000010000000000101000 f1d0q1 F=1, D = 0, Q = 1
@dependency 0b00000001000000000000000000 0b00000101000000000000000000 s1u0 S = 1, U = 0
@dependency 0b00000000000000000010000000 0b00000001000000000010000000 h1s0 H = 1, S = 0
@dependency 0b00000001000000000010000000 0b00000101000000000010000000 h1s1u0 H = 1, S = 1, U = 0
@chunk misa
@header cp_misa_clear_c: Try to clear misa.C.  Should not change if PC is at 2-byte aligned address
@regs r1 r2 rc
csrr x{rmisasave}, misa   # save misa
LI(x{rc}, 0b100)      # bitmask for C extension bit in misa

csrs misa, x{rc}     # set misa.C if possible
csrr x{r1}, misa          # read misa to check if misa.C was set
and x{r1}, x{r1}, x{rc} # mask off all but C bit
.p2align 2 # 4-byte alignment
@case pc_1_0
csrc misa, x{rc}      # attempt to clear misa.C with misa.C = 1 and PC 4-byte aligned
csrr x{r2}, misa          # read misa to check misa.C changed if writable
and x{r2}, x{r2}, x{rc} # mask off all but C bit
xor x{r2}, x{r2}, x{r1} # check if misa.C differed before and after clear attempt; might be 4 if misa.C is mutable because it is allowed to differ when PC is 4-byte aligned
@check r2

#ifdef ZCA_SUPPORTED
csrs misa, x{rc}     # set misa.C if possible
csrr x{r1}, misa          # read misa to check if misa.C was set
and x{r1}, x{r1}, x{rc} # mask off all but C bit
.p2align 2 # 4-byte alignment
.half 0x0001            # c.nop, can't write that directly because Zca not enabled for Sm
@case pc_1_1
csrc misa, x{rc}      # attempt to clear misa.C with misa.C = 1 and PC 2-byte aligned
csrr x{r2}, misa          # read misa to check misa.C didn't change
.p2align 2
and x{r2}, x{r2}, x{rc} # mask off all but C bit
xor x{r2}, x{r2}, x{r1} # check if misa.C differed before and after clear attempt; should be 0 because writing misa.C is not allowed to differ when PC is 2-byte aligned
@check r2
#endif
csrw misa, x{rmisasave}    # restore misa
@free r1 r2 rc rmisasave
@chunk misa
@header cp_misa_b / cp_misa_v: Sm1p13: misa.B (bit 1) and misa.V (bit 21) correctness.
@ Read, set, and clear each bit; read back and write to signature.
@regs save rb rv check
#ifdef SM1P13P0_OR_LATER_SUPPORTED
csrr x{save}, misa       # save misa before Sm1p13 B/V tests
LI(x{rb}, 0x2)                 # bitmask for misa.B (bit 1)
LI(x{rv}, 0x200000)            # bitmask for misa.V (bit 21)
@for name B V
@for clear 0 1
@let reg {rb}
@if name V
@let reg {rv}
@end

# {clear:Set|Clear} misa.{name} and read back
@case {clear:set|clr}_{name} | cp_misa_{name:lower}
{clear:csrs|csrc} misa, x{reg}              # attempt to {clear:set|clear} misa.{name}
csrr x{check}, misa             # read back misa
and x{check}, x{check}, x{reg}     # isolate misa.{name}
@check check
@end
@end

csrw misa, x{save}      # restore misa after B/V tests
@free save rb rv check
@section cp_msip: Sm1p13: write all 1s / all 0s to memory-mapped msip register.
@ Read back msip, wait, then read mip.MSIP; must reflect the written value.
@regs msip msipaddr
#ifdef RVMODEL_MSIP_ADDRESS
LI(x{msipaddr}, RVMODEL_MSIP_ADDRESS)   # load address of memory-mapped msip register

# Write 1 to msip (set MSIP) and check mip.MSIP is set
LI(x{msip}, 1)                         # value 1: assert msip
@case msip_mmio_1
SW x{msip}, 0(x{msipaddr})           # write msip = 1 via memory-mapped I/O
LW x{msip}, 0(x{msipaddr})            # read back memory-mapped msip register
andi x{msip}, x{msip}, 1              # isolate bit 0
@check msip
RVTEST_IDLE_FOR_INTERRUPT(x{msip})
@case msip_set
csrr x{msip}, mip                     # read mip
srli x{msip}, x{msip}, 3            # shift mip.MSIP (bit 3) to bit 0
andi x{msip}, x{msip}, 1            # isolate mip.MSIP
@check msip

# Write 0 to msip (clear MSIP) and check mip.MSIP is clear
LI(x{msip}, 0)                         # value 0: deassert msip
@case msip_mmio_0
SW x{msip}, 0(x{msipaddr})           # write msip = 0 via memory-mapped I/O
LW x{msip}, 0(x{msipaddr})            # read back memory-mapped msip register
andi x{msip}, x{msip}, 1              # isolate bit 0
@check msip
RVTEST_IDLE_FOR_INTERRUPT(x{msip})
@case msip_clear
csrr x{msip}, mip                     # read mip
srli x{msip}, x{msip}, 3            # shift mip.MSIP (bit 3) to bit 0
andi x{msip}, x{msip}, 1            # isolate mip.MSIP
@check msip
#endif // RVMODEL_MSIP_ADDRESS
@free msip msipaddr
#endif // SM1P13P0_OR_LATER_SUPPORTED
)";

}  // namespace

void Sm(Test& t) {
  Script s{t};
  AddStatusSweeps(s);
  s(kMcause);
  s(kMstatusSd);
  s(kInstructions);
  s(kReturns);
  s(kCounters);
  AccessCsrs(s);
  WalkCsrs(s);
  s(R"(
@chunk mcsr_addr
@header cp_mtval_zero / cp_mtval_ilen_walk1 / cp_mtval_ilen_ones: Write 0 to mtval, and every ILEN-bit value as a walking 1 and all 32 1s when the illegal
@ instruction encoding is reported in mtval
)");
  TrapValueCsr(t, "Sm_mcsr_cg", "mtval");
  AddressCsrs(t, "Sm_mcsr_cg", "mcsr_addr", {"mepc", "mtval"});
  ForbiddenCsrs(t, "Sm_mcsr_cg", "csr_insufficient_priv", {{0x7b0, 0x7bf}},
                "Attempt to read debug-mode registers.  Should throw illegal instruction");
  ReadOnlyCsrs(t, "Sm_mcsr_cg", "csr_ro", {{0xc00, 0xfff}});
  SupervisorCsrs(s);
  s(kShadow);
  s(kMisa);
}
