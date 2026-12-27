// The table of the privileged suites, and those that mostly test the CSRs.
// Derived from riscv-arch-test: copyright, licences and changes in generator.h.
#include "privileged.h"

using std::string;

namespace {

// ---- S ----

const char kSret[] = R"(
@let cg S_sprivinst_cg
@section cp_sret_s: Execute sret from S-mode while sweeping cross-product of sstatus.spp, spie, sie
@ Go to S or U mode depending on SPP.  SIE <- SPIE.  SPIE <- 1.  MPRV <- 0. SPP <- 0 (U-mode).
@regs save check reg1 reg2 reg3

# Setup
csrr x{save}, sstatus        # read and save sstatus
  # set up x{reg1} with sstatus except SPP, SPIE, SIE cleared
LI(x{reg2}, 0x122)          # x{reg2} has all SPP, SPIE, SIE bits set (bits [8], [5], [1] respectively)
not x{reg2}, x{reg2}              # x{reg2} has all but SPP, SPIE, SIE bits set
and x{reg1}, x{save}, x{reg2}          # clear SPP, SPIE, SIE bits
@let bin_end
@let text_end
@let back  # return to supervisor mode
@sweep_sret

csrw sstatus, x{save}    # restore CSR
@free save check reg1 reg2 reg3
)";

const char kScause[] = R"(
@let cg S_scause_cg
@regs save check temp
@section cp_scause_write_exception: with interrupt = 0: test writing each exception cause
csrr x{save}, scause     # save CSR before testing it
@for i 0..31
@if i 10 11 14 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31
#ifdef S1P12P0_OR_LATER_SUPPORTED
@end

# Testcase: set scause to exception cause {i}
LI(x{check}, {i})
@case b_{i}
@write scause check
@if i 10 11 14 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31
#endif
@end
@end
@section cp_scause_write_interrupt: with interrupt = 1: test writing each interrupt cause
SET_MSB(x{temp})  # set x{temp} to have msb = 1 for interrupt tests
@for i 0..31
@if i 0 2 4 6 8 10 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31
#ifdef S1P12P0_OR_LATER_SUPPORTED
@end

# Testcase: set scause to interrupt cause {i}
LI(x{check}, {i})
or x{check}, x{check}, x{temp}          # set interrupt bit
@case b_{i}
@write scause check
@if i 0 2 4 6 8 10 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31
#endif
@end
@end

csrw scause, x{save}       # restore CSR
@free save check temp
)";

const char kSstatus[] = R"(
@let cg S_sstatus_cg
@section cp_sstatus_sd_write: Write all combinations of sstatus.SD = {0/1}, FS/XS/VS = {00, 01, 10, 11}
@ sstatus.SD is read-only, so nothing should happen
@regs save check reg1 reg2 reg3

# Setup
@sweep_sd sstatus

#ifdef S1P13P0_OR_LATER_SUPPORTED
#if __riscv_xlen == 64
@section cp_sxlen_ge_uxlen: Ss1p13: from S-mode attempt to set sstatus.UXL = 1 and UXL = 2.
@ UXL=2 must be silently rejected when SXLEN=32 (UXLEN <= SXLEN).
csrr x{save}, sstatus

@for uxl 1 2

# Testcase: Ss1p13 attempt to set sstatus.UXL = {uxl} ({uxl:|uxlen32|uxlen64})
csrr x{check}, sstatus                     # read current sstatus into GPR
LI(x{reg2}, 18446744060824649727)  # mask to clear UXL bits [33:32]
and x{check}, x{check}, x{reg2}         # clear UXL bits [33:32]
LI(x{reg2}, {uxl:|4294967296|8589934592})                        # UXL={uxl} shifted into position [33:32]
or x{check}, x{check}, x{reg2}          # OR in desired UXL value
@case uxl_attempt_{uxl}
@write sstatus check
@end

csrw sstatus, x{save}        # restore sstatus after Ss1p13 UXL tests
#endif // UDB_MXLEN_64
#endif // S1P13P0_OR_LATER_SUPPORTED
@free save check reg1 reg2 reg3
)";

// ecall and instructions that trap in this mode or do not.
const char kPrivilegedInstructions[] = R"(
@case ecall
RVTEST_TSBI_ECALL_TEST  # test ecall to execution environment that just returns
# ecall returns xepc in a0 (x10).  Store a0 in signature as proof ecall took place.
@check 10
@for name {names}
@case {name}
{name}    # test {name} instruction
@end
)";

void S(Test& t) {
  Script s{t};
  AddStatusSweeps(s);
  s("@chunk");
  s(kSret);
  s(kScause);
  s(kSstatus);
  s["names"] = "ebreak mret sfence.vma";
  s(R"(
@let cg S_sprivinst_cg
@section cp_sprivinst: Executing ecall and ebreak and mret should cause an exception
@ sfence.vma is permitted with mstatus.TVM=0 and executes with no trap
)");
  s(kPrivilegedInstructions);

  s(R"(
@let cg S_scsr_cg
@chunk scsr
@header cp_scsr_access: Read, write all 1s, write all 0s, set all 1s, set all 0s, restore all S-mode CSRs
)");
  for (const Csr& csr : kSupervisorCsrs) {
    s("@chunk");
    CsrAccess(s, csr);
  }
  s(R"(
@chunk

#ifdef S1P12P0_OR_LATER_SUPPORTED
@access senvcfg

#endif
@chunk
@header cp_ucsr_from_s: Read, write all 1s, write all 0s, set all 1s, set all 0s, restore all U-mode CSRs from S-mode
@chunk

#ifdef F_SUPPORTED
@for csr fflags frm fcsr
@access {csr}
@end

#endif
@chunk

#ifdef V_SUPPORTED
@for csr vstart vxsat vxrm vcsr vl vtype vlenb
@access {csr}
@end

#endif
@chunk
@header cp_scsrwalk: Set and clear each bit individually in all writable S-mode CSRs
)");
  const std::vector<string> addresses = {"stvec", "sepc", "stval"};
  for (const Csr& csr : kSupervisorCsrs) {
    if (csr.name == "stvec" || csr.name == "sepc" || csr.name == "stval") continue;
    s("@chunk");
    CsrWalk(s, csr);
  }
  s("\n@chunk\n\n#ifdef S1P12P0_OR_LATER_SUPPORTED\n");
  CsrWalk(s, {"senvcfg"}, {0, true, {{"cbie", 4, 2, 2}, {"pmm", 32, 2, 1}}});
  s(R"(

#endif
@chunk scsr_addr
@header cp_stval_zero / cp_stval_ilen_walk1 / cp_stval_ilen_ones: Write 0 to stval, and every ILEN-bit value as a walking 1 and all 32 1s when the illegal
@ instruction encoding is reported in stval
)");
  TrapValueCsr(t, "S_scsr_cg", "stval");
  AddressCsrs(t, "S_scsr_cg", "scsr_addr", addresses);
  s(R"(
@chunk
@header cp_satp: Read satp from S-mode (mstatus.TVM boots to 0)
@regs temp
@case satp
csrr x{temp}, satp # read satp with mstatus.TVM = 0; expect no trap.  Value is WARL and unpredictable so don't sigupd it
@free temp
)");
  ForbiddenCsrs(t, "S_scsr_cg", "scsr_insufficient_priv",
                {{0x300, 0x3ff}, {0x700, 0x7a9}, {0x7ab, 0x7ff}, {0xb00, 0xbff}, {0xf00, 0xfff}},
                "Attempt to read debug and machine mode registers.  Should throw illegal instruction");
  ReadOnlyCsrs(t, "S_scsr_cg", "scsr_ro", {{0xc00, 0xeff}});
}

// ---- U ----

void U(Test& t) {
  Script s{t, {{"cg", "U_uprivinst_cg"}, {"names", "ebreak mret sret"}}};
  s("\n@chunk\n@section cp_uprivinst: Execute privileged instructions\n");
  s(kPrivilegedInstructions);
  ForbiddenCsrs(t, "U_ucsr_cg", "ucsr", {{0x100, 0x3ff}, {0x500, 0x7ff}, {0x900, 0xbff}, {0xd00, 0xfff}},
                "Attempt to read non-user-mode registers.  Should throw illegal instruction");
  ReadOnlyCsrs(t, "U_ucsr_cg", "ucsr_ro", {{0xc00, 0xcff}});
}

void UF(Test& t) {
  Script s{t, {{"cg", "UF_ufcsr_cg"}}};
  s(R"(
@chunk
@section cp_ufcsr_access: Read, write all 1s, write all 0s, set all 1s, set all 0s, restore all fp CSRs
@for csr fcsr frm fflags
@access {csr}
@end
@section cp_ufcsrwalk: Set and clear each bit individually in all writable fp CSRs
@for csr fcsr frm fflags
@walk {csr}
@end
)");
}

void UV(Test& t) {
  Script s{t, {{"cg", "UV_uvcsr_cg"}}};
  s(R"(
@let csrs vstart vxsat vxrm vcsr vl vtype vlenb
@chunk uvcsr
@regs temp
@for csr {csrs}
@chunk uvcsr
@if csr vstart
@header cp_uvcsr_access: U-mode access patterns (csrrw all 0s/all 1s, csrrs all 1s, csrrc all 1s, csrr) for each vector CSR
@end
@access {csr}
@end
@for csr {csrs}
@let split uvcsrwalk
@if csr vl vtype vlenb
@let split uvcsrwalk_{csr}
@end
@chunk {split}
@if csr vstart
@header cp_uvcsrwalk: Walking-1s csrrs/csrrc into each vector CSR from U-mode
@end
@walk {csr}
@end
)");
}

// ---- small extensions of S ----

void Sscounterenw(Test& t) {
  Script s{t, {{"cg", "Sscounterenw_cg"}}};
  s(R"(
@chunk
@section cp_scounteren_writable: Set and clear each bit individually in scounteren.

@walk scounteren
@access scounteren
)");
}

void Sstvecd(Test& t) {
  Script s{t, {{"cg", "Sstvecd_cg"}}};
  s(R"(
@chunk
@section cp_stvec_mode: Write stvec with MODE=Direct (0) and walking 1s through BASE field.
@ Runs in S-mode, which the suite boots into, so priv_mode_s is sampled in the cross.
@ MODE bits[1:0] are kept 0 throughout to satisfy stvec_mode 'direct' bin.
@ Walking 1s use csrs (csrrs) — csrrc/walking 0s not needed per CTP.
@ stvec is cleared via csrw zero before each csrs so the OR result is
@ exactly the walking-1 pattern.

)");
  CsrWalk(s, {"stvec"}, {2, false});
}

// UXLEN is 64 with sstatus.UXL = 2.
void Ssu64xl(Test& t) {
  Script s{t, {{"cg", "Ssu64xl_cg"}}};
  s(R"(
@chunk
@section cp_ssu64xl: sstatus.UXL=2 (UXLEN=64 for User mode)
@ Write 64-bit value to GPR in U-mode and read it back.
@regs uxl val check orig
csrr x{orig}, sstatus
csrr x{uxl}, sstatus
LI(x{val}, 18446744060824649727)
and x{uxl}, x{uxl}, x{val}
LI(x{val}, 8589934592)
or x{uxl}, x{uxl}, x{val}
csrw sstatus, x{uxl}
@case uxl_is_10
csrr x{uxl}, sstatus
srli x{uxl}, x{uxl}, 32
andi x{uxl}, x{uxl}, 3
@check uxl

RVTEST_TSBI_GOTO_UMODE
@case uxlen64_gpr_bit63
@load check 0xfedcba9876543210 64b_value
@check check

RVTEST_TSBI_GOTO_SMODE
csrw sstatus, x{orig}
@free uxl val check orig
)");
}

// The page table walk reads the tables from cached main memory. {sv} is 32 or 39.
const char kPageWalk[] = R"(
@let top 1
@if sv 39
@let top 2
@end
@chunk sv{sv}_hptw_read
@header cp_ssccptr
@regs pa va sentinel load

main:

// Virtual addresses for code and test regions

// Virtual address of rvtest_data_1
@if sv 32
.set va_data, 0x90407000
@else
.set va_data, 0x140802000
@end

// Virtual address of the code region
@if sv 32
.set va_rvtest_code_begin, 0x30000000
@else
.set va_rvtest_code_begin, 0x180000000
@end

// Map the code region.
SUPERPAGE_PTE_SETUP_SV{sv}(rvtest_code_begin, (PTE_D | PTE_A | PTE_X | PTE_R | PTE_V), va_rvtest_code_begin, LEVEL{top})
sfence.vma

// The boot tables identity map the test image, but that mapping is not user
// accessible, so the code is mapped again at va_rvtest_code_begin. Registering
// that alias lets RVTEST_TSBI_GOTO_* resume in the mapping the mode it switches
// to can fetch from.
LA(a0, Mtramptbl_sv)
SAVE_AREA_SETUP(va_rvtest_code_begin, rvtest_code_begin, code, LEVEL{top})

@if sv 32
SATP_SETUP_SV32 // Enable address translation.
@else
SATP_SETUP_RV64(sv39) // Enable address translation.
@end
sfence.vma

LI(a2, 0x800) // Test signature initialization

// Map va_data with a leaf at level 0, so the walk reads a PTE at every level.
@if sv 39
PTE_SETUP_SV39(rvtest_slvl1_pg_tbl, (PTE_V), va_data, LEVEL2)
@end
PTE_SETUP_SV{sv}(rvtest_slvl0_pg_tbl, (PTE_V), va_data, LEVEL1)
PTE_SETUP_SV{sv}(rvtest_data_1, (PTE_D | PTE_A | PTE_X | PTE_W | PTE_R | PTE_V), va_data, LEVEL0)
sfence.vma

// Store the sentinel through the identity map of the test image.
LA(x{pa}, rvtest_data_1)
LI(x{sentinel}, 0xC0FFEE42)
sw x{sentinel}, 0(x{pa})

// Load it through va_data, whose physical address is rvtest_data_1.
@if sv 32
LI(x{va}, va_data)
@else
LI(x{va}, (va_data >> 12) << 12)
LA(x{pa}, rvtest_data_1)
slli x{pa}, x{pa}, 52
srli x{pa}, x{pa}, 52
add x{va}, x{va}, x{pa}
@end
LI(x{load}, 0)
@case lw_under_vm
lw x{load}, 0(x{va})
@check load
@free pa va sentinel load
)";

const char kPageTables[] = R"(
// Physical address region for testing
@if sv 32
// Physical address region for levels 0 and 1
@else
// Physical address region for levels 0, 1 and 2
@end
.p2align 12
rvtest_data_1:
nop
addi a4, a2, 4
jr ra
nop
.word 0xbeefcaf1
.word 0xbeefcaf2
nop
jr ra

// Page tables
.p2align 12
rvtest_slvl0_pg_tbl:
.skip(4096)
@if sv 39
.p2align 12
rvtest_slvl1_pg_tbl:
.skip(4096)
@end
)";

void Ssccptr(Test& t, const string& sv) {
  Script s{t, {{"cg", "Ssccptr_cg"}, {"sv", sv}}};
  s(kPageWalk);
  const Lines code = std::move(t.chunk.code);
  t.chunk.code.clear();
  s(kPageTables);
  t.chunk.raw_data = std::move(t.chunk.code);
  t.chunk.code = code;
}

}  // namespace

const std::vector<PrivilegedSuite> kPrivilegedSuites = {
    // suite, name of the Python function, function, extensions, for the ISA string, defines
    {"ExceptionsF", "make_exceptionsf", ExceptionsF, {"F", "Sm|U"}, {"Zfa", "D", "Zfhmin"}},
    {"ExceptionsS", "make_exceptionss", ExceptionsS, {"S"}, {}, {"#define BOOT_TO_SMODE"}},
    {"ExceptionsSm", "make_exceptionssm", ExceptionsSm, {"Sm"}, {}, {"#define BOOT_TO_MMODE"}},
    {"ExceptionsU", "make_exceptionsu", ExceptionsU, {"U"}},
    {"ExceptionsZaamo", "make_exceptionszaamo", ExceptionsZaamo, {"Zaamo", "Sm|U"}, {"Zaamo", "Zabha", "Zacas"}},
    {"ExceptionsZalrsc", "make_exceptionszalrsc", ExceptionsZalrsc, {"Zalrsc", "Sm|U"}},
    {"ExceptionsZc", "make_exceptionszc", ExceptionsZc, {"Sm|U", "Zca"}, {"Zca", "Zcb", "Zcd", "C", "F", "D"}},
    {"InterruptsS", "make_interruptss_s", [](Test& t) { InterruptsS(t, "S"); }, {"S"}, {}, {"#define BOOT_TO_SMODE"}},
    {"InterruptsS", "make_interruptss_u", [](Test& t) { InterruptsS(t, "U"); }, {"S"}, {}, {"#define BOOT_TO_SMODE"}},
    {"InterruptsSm", "make_interruptssm_m", [](Test& t) { InterruptsSm(t, "M"); }, {"Sm"}, {}, {"#define BOOT_TO_MMODE"}},
    {"InterruptsSm", "make_interruptssm_s", [](Test& t) { InterruptsSm(t, "S"); }, {"Sm", "S"}, {}, {"#define BOOT_TO_MMODE"}},
    {"InterruptsSm", "make_interruptssm_u", [](Test& t) { InterruptsSm(t, "U"); }, {"Sm", "U"}, {}, {"#define BOOT_TO_MMODE"}},
    {"S", "make_s", S, {"S"}, {}, {"#define BOOT_TO_SMODE"}},
    {"Sm", "make_sm", Sm, {"Sm"}, {}, {"#define BOOT_TO_MMODE"}},
    {"SmF", "make_smf", SmF, {"Sm", "F"}, {"F", "D", "Zfa"}, {"#define BOOT_TO_MMODE"}},
    {"SmV", "make_smv", SmV, {"Sm", "Zve32x", "Zicsr"}, {"Zve32x"},
     {"#define RVTEST_VECTOR", "#define RVTEST_SEW 0", "#define VDSEW 0", "#define BOOT_TO_MMODE"}},
    {"SmVF", "make_smvf", SmVF, {"Sm", "Zve32f", "F", "Zicsr"}, {"F", "Zve32f"},
     {"#define RVTEST_VECTOR", "#define RVTEST_SEW 0", "#define VDSEW 0", "#define BOOT_TO_MMODE"}},
    {"Ssccptr", "make_ssccptr_sv32", [](Test& t) { Ssccptr(t, "32"); }, {"S", "Ssccptr", "Sv32"}, {"S"},
     {"#define BOOT_TO_SMODE"}},
    {"Ssccptr", "make_ssccptr_sv39", [](Test& t) { Ssccptr(t, "39"); }, {"S", "Ssccptr", "Sv39"}, {"S"},
     {"#define BOOT_TO_SMODE"}},
    {"Sscounterenw", "make_scounterenw", Sscounterenw, {"S"}, {}, {"#define BOOT_TO_SMODE"}},
    {"Sstvala", "_generate_sstvala_tests", Sstvala, {"Sstvala"}, {"S"}, {"#define BOOT_TO_SMODE"}},
    {"Sstvecd", "make_sstvecd", Sstvecd, {"S", "Sstvecd"}, {}, {"#define BOOT_TO_SMODE"}},
    {"Ssu64xl", "make_ssu64xl", Ssu64xl, {"S", "Ssu64xl"}, {"S"}, {"#define BOOT_TO_SMODE"}},
    {"U", "make_u", U, {"U"}},
    {"UF", "make_uf", UF, {"U", "F"}},
    {"UV", "make_uv", UV, {"U", "Zve32x", "Zicsr"}, {"Zve32x"},
     {"#define RVTEST_VECTOR", "#define RVTEST_SEW 0", "#define VDSEW 0"}},
    {"ZicntrS", "make_zicntrs", ZicntrS, {"S", "Zicntr"}, {"Zicntr", "Zihpm"}, {"#define BOOT_TO_SMODE"}},
    {"ZicntrSm", "make_zicntrsm", ZicntrSm, {"Sm", "Zicntr"}, {"Zicntr", "Zihpm", "Zawrs"}, {"#define BOOT_TO_MMODE"}},
    {"ZicntrU", "make_zicntru", ZicntrU, {"U", "Zicntr"}, {"Zicntr", "Zihpm", "Zawrs"}},
    {"ZicsrF", "make_zicsrf", ZicsrF, {"Zicsr", "F"}, {"F", "D", "Zfh"}},
};
