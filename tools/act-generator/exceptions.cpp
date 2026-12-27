// The tests of exceptions: ExceptionsS, ExceptionsSm, ExceptionsU and Sstvala.
// Derived from riscv-arch-test: copyright, licences and changes in generator.h.
#include "privileged.h"

namespace {

const char kBranchTaken[] = R"(
@section cp_instr_adr_misaligned_branch: Instruction Address Misaligned branch (taken)
@regs temp
LI(x{temp}, 1)
.p2align 2
@case taken_branch_pc_6
@for branch beq bne blt bge bltu bgeu
@let rs1 x0
@let rs2 x{temp}
@if branch bge bgeu
@let rs1 x{temp}
@let rs2 x0
@end
@if branch beq
@let rs2 x0
@end
{branch} {rs1}, {rs2}, .+6
# branch by 6 lands in upper half of next instruction 0x0001 which is generated into a c.nop
addi x0, x2, 0
nop
@end
@free temp
)";

const char kBranchNotTaken[] = R"(
@section cp_instr_adr_misaligned_branch_nottaken: Branch to an unaligned address is NOT taken (PC+6). Should not cause an exception
@regs temp check
.p2align 2
LI(x{temp}, 1)
LI(x{check}, 0)
@case nottaken_branch_pc_6
@for branch beq bne blt bge bltu bgeu
@let rs1 x{temp}
@let rs2 x0
@if branch beq bge bgeu
@let rs1 x0
@let rs2 x{temp}
@end
@if branch bne
@let rs1 x0
@end
{branch} {rs1}, {rs2}, .+6
addi x{check}, x{check}, 1
@end
@check check
@free temp check
)";

const char kJal[] = R"(
@section cp_instr_adr_misaligned_jal: Instruction Address Misaligned JAL
.p2align 2
@case jal_misaligned
jal x0, .+6
# branch by 6 lands in upper half of next instruction 0x0001 which is generated into a c.nop
addi x0, x2, 0
nop
)";

const char kJalr[] = R"(
@section cp_instr_adr_misaligned_jalr: Instruction Address Misaligned JALR
@regs addr
@for rs1_lsb 0..3
@for offset_lsb 0..3
@let base_off {rs1_lsb:8|9|6|7}
@let jalr_off {offset_lsb:8|9|6|7}

# rs1[1:0]={rs1_lsb:b2}, offset[1:0]={offset_lsb:b2}
.p2align 2
auipc x{addr}, 0 # PC+0 addr_reg = PC
addi x{addr}, x{addr}, {base_off} # PC+4 addr_reg[1:0] = rs1_lsb
@case jalr_rs1_{rs1_lsb}_off_{offset_lsb}
jalr x1, {jalr_off}(x{addr}) # PC+8 jump target is PC + base_off + jalr_off (bit 0 cleared)
# JALR target may land on the upper halfword (0x0001) of a padding ADDI, which decodes as a valid c.nop
# With base_off/jalr_off in {6,7,8,9}, (base_off + jalr_off) spans 12..18 bytes
# after clearing bit 0 the possible targets are 12/14/16/18, so use two padding instructions
addi x0, x2, 0  # PC+12 padding (upper halfword is 0x0001)
addi x0, x2, 0  # PC+16 padding (upper halfword is 0x0001)
@end
@end
@free addr
)";

const char kFetchFault[] = R"(
@regs addr
#ifdef RVMODEL_ACCESS_FAULT_ADDRESS
@section cp_instr_access_fault: Instruction Access Fault
LA(x{addr}, RVMODEL_ACCESS_FAULT_ADDRESS)
@case instr_access_fault
jalr x1, 0(x{addr})
#endif
@free addr
)";

const char kIllegal[] = R"(
@section cp_illegal_instruction: Illegal Instruction
.p2align 2
@case illegal_0x00000000
.word 0x00000000
.p2align 2
@case illegal_0xFFFFFFFF
.word 0xFFFFFFFF
)";

const char kIllegalSeed[] = R"(
@section cp_illegal_instruction_seed: Illegal Instruction Seed
@regs a b c d
@case seed_csrrs
csrrs x{a}, seed, x0
@case seed_csrrc
csrrc x{b}, seed, x0
@case seed_csrrsi
csrrsi x{c}, seed, 0
@case seed_csrrci
csrrci x{d}, seed, 0
@free a b c d
)";

const char kBreakpoint[] = R"(
@section cp_breakpoint: Breakpoint
@case ebreak
ebreak

#ifdef ZCA_SUPPORTED
@section cp_ebreak_straddle64: Breakpoint straddling a 64-byte fetch boundary
# 32-bit ebreak at 62 mod 64: fetch straddles a 64-byte cache line / fetch boundary
.p2align 6
# 31 c.nops = 62 bytes of padding, putting the ebreak at byte 62 of the 64-byte block
# written as halfwords because Zca is not in every suite's march
@for i 1..31
.half 0x0001
@end
@case ebreak_straddle64
ebreak
.p2align 2  # restore 4-byte alignment for the code that follows
#endif
)";

// {quiet} is 1 if the register of the result is not compared after a fault,
// and holds no known value before.
const char kLoadMisaligned[] = R"(
@def load_misaligned
@regs addr check
LA(x{addr}, scratch)
addi x{addr}, x{addr}, {offset}
@if quiet 0
LI(x{check}, 0xB0BACAFE)
@end
@case {op}_off{offset}
{op} x{check}, 0(x{addr})
@check check
@free addr check
@end
@section cp_load_address_misaligned: Load Address Misaligned
@for offset 0..7
@for op lb lbu lh lhu lw

# Testcase: {op} with offset {offset} (LSBs: {offset:b3})
@load_misaligned
@end
#if __riscv_xlen == 64
@for op lwu ld

# Testcase: {op} with offset {offset} (LSBs: {offset:b3})
@load_misaligned
@end
#endif
@end
)";

const char kStoreMisaligned[] = R"(
@def store_misaligned
@regs addr data check
LI(x{data}, 0xDEADBEEF)
LA(x{addr}, scratch)
addi x{addr}, x{addr}, {offset}
@case {op}_off{offset}
{op} x{data}, 0(x{addr})
LA(x{addr}, scratch)
@for word 0 4 8 12
lw x{check}, {word}(x{addr})
@check check
@end
@free addr data check
@end
@section cp_store_address_misaligned: Store Address Misaligned
@for offset 0..7
@for op sb sh sw

# Testcase: {op} with offset {offset} (LSBs: {offset:b3})
@store_misaligned
@end

#if __riscv_xlen == 64

# Testcase: sd with offset {offset} (LSBs: {offset:b3})
@let op sd
@store_misaligned

#endif
@end
)";

const char kLoadFault[] = R"(
@def load_fault

# Testcase: {op} access fault
LA(x{addr}, RVMODEL_ACCESS_FAULT_ADDRESS)
@if quiet 0
LI(x{check}, 0xB0BACAFE)
@end
@case {op}_fault
{op} x{check}, 0(x{addr})
@if quiet 0
@check check
@end
@end
@regs addr check
#ifdef RVMODEL_ACCESS_FAULT_ADDRESS
@section cp_load_access_fault: Load Access Fault
@for op lb lbu lh lhu lw
@load_fault
@end

#if __riscv_xlen == 64
@for op lwu ld
@load_fault
@end

#endif
#endif
@free addr check
)";

const char kStoreFault[] = R"(
@def store_fault op value

# Testcase: {op} access fault
LI(x{addr}, RVMODEL_ACCESS_FAULT_ADDRESS)
LI(x{data}, {value})
@case {op}_fault
{op} x{data}, 0(x{addr})
@end
@regs addr data
#ifdef RVMODEL_ACCESS_FAULT_ADDRESS
@section cp_store_access_fault: Store Access Fault
@store_fault sb 0xAB
@store_fault sh 0xBEAD
@store_fault sw 0xADDEDCAB

#if __riscv_xlen == 64
@store_fault sd 0xADDEDCABADDEDCAB

#endif
#endif
@free addr data
)";

// Misaligned accesses that also fault. ExceptionsS has one coverpoint for all
// of them ({one} is 1).
const char kPriorityLoad[] = R"(
@regs addr temp check
#ifdef RVMODEL_ACCESS_FAULT_ADDRESS
@section cp_misaligned_priority{one:_load|}: Misaligned Priority Load
LA(x{addr}, RVMODEL_ACCESS_FAULT_ADDRESS)
@for offset 0..7
addi x{temp}, x{addr}, {offset}
@for op lh lhu lw lb lbu

# Testcase: {op} with offset {offset} (LSBs: {offset:b3}) - Access fault Misaligned
@case {op}{one:_|_load_}off{offset}_priority
{op} x{check}, 0(x{temp})
@end

#if __riscv_xlen == 64
@for op lwu ld

# Testcase: {op} with offset {offset} (LSBs: {offset:b3}) - Access fault Misaligned
@case {op}{one:_|_load_}off{offset}_priority
{op} x{check}, 0(x{temp})
@end

#endif

@end
#endif
@free temp addr check
)";

const char kPriorityStore[] = R"(
@regs addr data
#ifdef RVMODEL_ACCESS_FAULT_ADDRESS
@section cp_misaligned_priority{one:_store|}: Misaligned Priority Store
@for offset 0..7
LA(x{addr}, RVMODEL_ACCESS_FAULT_ADDRESS)
addi x{addr}, x{addr}, {offset}
LI(x{data}, 0xDECAFCAB)
@for op sb sh sw

# Testcase: {op} with offset {offset} (LSBs: {offset:b3}) - Access fault Misaligned
@case {op}{one:_|_store_}off{offset}_priority
{op} x{data}, 0(x{addr})
@end

#if __riscv_xlen == 64

# Testcase: sd with offset {offset} (LSBs: {offset:b3}) - Access fault Misaligned
@case sd{one:_|_store_}off{offset}_priority
sd x{data}, 0(x{addr})

#endif

@end
#endif
@free addr data
)";

const char kPriorityFetch[] = R"(
@regs addr
@section cp_misaligned_priority{one:_fetch|}: Misaligned Priority Fetch

# misaligned fetch - existent address
LA(x{addr}, misaligned_fetch_target_{next_case})
addi x{addr}, x{addr}, 2
@case {one:|fetch_}misaligned_existent{one:|_priority}
jalr x1, 0(x{addr})
.p2align 4
misaligned_fetch_target_{next_case}:
# upper half of addi x0, x2, 0 is 0x0001, a legal c.nop, so a C-capable DUT lands on an instruction
addi x0, x2, 0
#ifdef RVMODEL_ACCESS_FAULT_ADDRESS

# misaligned fetch - non-existent (fault) address
LA(x{addr}, RVMODEL_ACCESS_FAULT_ADDRESS)
addi x{addr}, x{addr}, 2
@case {one:|fetch_}misaligned_nonexistent{one:|_priority}
jalr x1, 0(x{addr})
#endif
@free addr
)";

void Run(Script& s, std::initializer_list<const char*> parts) {
  for (const char* part : parts) {
    s["next_case"] = Str(s.t.cases + 1);
    s(part);
  }
}

}  // namespace

void ExceptionsS(Test& t) {
  Script s{t, {{"cg", "ExceptionsS_cg"}, {"quiet", "0"}, {"one", "1"}}};
  s("@chunk");
  Run(s, {kJal, kJalr, kBranchTaken, kBranchNotTaken, kFetchFault, kIllegal, kIllegalSeed, kBreakpoint,
          kLoadMisaligned, kLoadFault, kStoreMisaligned, kStoreFault, kPriorityLoad, kPriorityStore, kPriorityFetch});
  s(R"(
@section cp_ecall_s: Ecall
@case ecall_s
RVTEST_TSBI_ECALL_TEST  # test ecall to execution environment that just returns
# ecall returns mepc in a0 (x10).  Store a0 in signature as proof ecall took place.
@check 10
@section cp_illegal_instruction_csr: Illegal Instruction
@regs from to
@for op csrrs csrrc csrrsi csrrci
LI(x{to}, 0xB0BACAFE)
@case {op}_0x000
@if op csrrs csrrc
 {op} x{to}, 0x000, x{from}
@else
 {op} x{to}, 0x000, 1
@end
@check to
@end
@free from to
@for mode S U
@section cp_stvec: delegated illegal instruction in S/U mode goes to stvec
RVTEST_TSBI_GOTO_{mode}MODE
@for ones 0 1
# Illegal instruction ({ones:zeros|ones}) should trap through stvec
@case stvec_illegalinstr_{ones:zeros|ones}_mode_{mode:lower}
.p2align 2
.word {ones:0x00000000|0xFFFFFFFF}
@end
@if mode U
RVTEST_TSBI_GOTO_SMODE  # back to S-mode for the tests that follow
@end
@end
@for mode S U
@section cp_xstatus_ie: xstatus Interrupt Enable
@regs save mask_mie mask_sie
# Save mstatus before modifying it
@tsbi csrr x{save}, mstatus
@if mode U
RVTEST_TSBI_GOTO_UMODE
@end
@for mie 0 1
@for sie 0 1
@let tag mode_{mode:lower}_mie_{mie}_sie_{sie}

# {tag}
LI(x{mask_mie}, 0x88)
LI(x{mask_sie}, 0x22)
@tsbi {mie:csrc|csrs} mstatus, x{mask_mie}
@direct {sie:csrc|csrs} sstatus, x{mask_sie}
@case {tag}
RVTEST_TSBI_ECALL_TEST  # test ecall to execution environment that just returns
# ecall returns xepc in a0 (x10).  Store a0 in signature as proof ecall took place.
@check 10
@end
@end

# Restore mstatus
@tsbi csrw mstatus, x{save}
@if mode U
RVTEST_TSBI_GOTO_SMODE
@end
@free save mask_mie mask_sie
@end
)");
}

void ExceptionsSm(Test& t) {
  Script s{t, {{"cg", "ExceptionsSm_cg"}, {"quiet", "1"}, {"one", "0"}}};
  s("@chunk");
  Run(s, {kBranchTaken, kBranchNotTaken, kJal, kJalr, kFetchFault, kLoadMisaligned, kLoadFault, kStoreMisaligned,
          kStoreFault, kPriorityLoad, kPriorityStore, kPriorityFetch, kIllegalSeed, kBreakpoint, kIllegal});
  s(R"(
@section cp_ecall_m: Ecall Machine Mode
@case ecall_m
RVTEST_TSBI_ECALL_TEST  # test ecall to execution environment that just returns
# ecall returns mepc in a0 (x10).  Store a0 in signature as proof ecall took place.
@check 10
@section cp_mstatus_ie: Mstatus Interrupt Enable
@regs save mask
csrr x{save}, mstatus
LI(x{mask}, 0x8)

# Test ecall with mstatus.MIE = 0
csrrc x0, mstatus, x{mask}
@case ecall_mie_0
RVTEST_TSBI_ECALL_TEST  # test ecall to execution environment that just returns
# ecall returns mepc in a0 (x10).  Store a0 in signature as proof ecall took place.
@check 10

# Test ecall with mstatus.MIE = 1
csrrs x0, mstatus, x{mask}
@case ecall_mie_1
RVTEST_TSBI_ECALL_TEST  # test ecall to execution environment that just returns
# ecall returns mepc in a0 (x10).  Store a0 in signature as proof ecall took place.
@check 10
csrw mstatus, x{save}
@free save mask
#ifdef S_SUPPORTED
@for mode S U
@let tag mode_{mode:lower}
@section cp_xstatus_ie: xstatus Interrupt Enable: ecall from {tag} with medeleg[8], MIE, SIE 0 and 1
@regs save mask_mie mask_sie medeleg
# Save mstatus before modifying it
csrr x{save}, mstatus
LI(x{mask_mie}, 0x88)
LI(x{mask_sie}, 0x22)
LI(x{medeleg}, 1 << 8)
@for medeleg_b8 0 1
{medeleg_b8:csrc|csrs} medeleg, x{medeleg}
@for mie 0 1
@for sie 0 1
@let tag mode_{mode:lower}_mdlg_{medeleg_b8}_mie_{mie}_sie_{sie}

# {tag}
{mie:csrc|csrs} mstatus, x{mask_mie}
{sie:csrc|csrs} mstatus, x{mask_sie}
RVTEST_TSBI_GOTO_{mode}MODE
@case {tag}
RVTEST_TSBI_ECALL_TEST  # test ecall to execution environment that just returns
# ecall returns xepc in a0 (x10).  Store a0 in signature as proof ecall took place.
@check 10
RVTEST_TSBI_GOTO_MMODE
@end
@end
@end

# Restore mstatus and medeleg
csrw mstatus, x{save}
csrc medeleg, x{medeleg}
@free save mask_mie mask_sie medeleg
@end
#endif // S_SUPPORTED
@for mode M S U
@chunk medeleg_{mode:lower}
#ifdef S_SUPPORTED
@regs addr data check medeleg medeleg_orig
csrr x{medeleg_orig}, medeleg  # save original medeleg value
@for value 0 1 2 4 8 16 32 64 128 256 1024 2048 4096 8192 16384 32768 45567
@let tag mdlg_0x{value:x4}_mode_{mode:lower}

# --- medeleg=0x{value:x4}, mode_{mode:lower} ---
LI(x{medeleg}, {value})
csrw medeleg, x{medeleg}
@if mode S U
RVTEST_TSBI_GOTO_{mode}MODE
@end
#ifdef RVMODEL_ACCESS_FAULT_ADDRESS
@case {tag} | cp_medeleg_msu_instrmisaligned
LA(x{addr}, RVMODEL_ACCESS_FAULT_ADDRESS)
jalr x1, 0(x{addr})  # aligned target
jalr x1, 2(x{addr})  # misaligned target
#endif
#ifdef RVMODEL_ACCESS_FAULT_ADDRESS
@case {tag} | cp_medeleg_msu_instraccessfault
LA(x{addr}, RVMODEL_ACCESS_FAULT_ADDRESS)
jalr x1, 0(x{addr})
#endif
@case zeros_{tag} | cp_medeleg_msu_illegalinstruction
.p2align 2
.word 0x00000000
@case ones_{tag} | cp_medeleg_msu_illegalinstruction
.p2align 2
.word 0xFFFFFFFF
@case {tag} | cp_medeleg_msu_ebreak
ebreak
@case {tag} | cp_medeleg_msu_loadmisaligned
LA(x{addr}, scratch)
@for offset 0..7
@for op lw lh lhu lb lbu
{op} x{check}, {offset}(x{addr})
@end
#if __riscv_xlen == 64
 ld x{check}, {offset}(x{addr})
 lwu x{check}, {offset}(x{addr})
#endif
@end
#ifdef RVMODEL_ACCESS_FAULT_ADDRESS
@case {tag} | cp_medeleg_msu_loadaccessfault
LA(x{addr}, RVMODEL_ACCESS_FAULT_ADDRESS)
@for op lw lh lhu lb lbu
{op} x{check}, 0(x{addr})
@end
#if __riscv_xlen == 64
 ld x{check}, 0(x{addr})
 lwu x{check}, 0(x{addr})
#endif
#endif
@case {tag} | cp_medeleg_msu_storemisaligned
LI(x{data}, 0xDECAFCAB)
LA(x{addr}, scratch)
@for offset 0..7
@for op sw sh sb
{op} x{data}, {offset}(x{addr})
@end
#if __riscv_xlen == 64
 sd x{data}, {offset}(x{addr})
#endif
@end
#ifdef RVMODEL_ACCESS_FAULT_ADDRESS
@case {tag} | cp_medeleg_msu_storeaccessfault
LA(x{addr}, RVMODEL_ACCESS_FAULT_ADDRESS)
LI(x{data}, 0xADDEDCAB)
@for op sw sh sb
{op} x{data}, 0(x{addr})
@end
#if __riscv_xlen == 64
 sd x{data}, 0(x{addr})
#endif
#endif
@case {tag} | cp_medeleg_msu_ecall
RVTEST_TSBI_ECALL_TEST  # test ecall to execution environment that just returns
# ecall returns xepc in a0 (x10).  Store a0 in signature as proof ecall took place.
@check 10
@if mode S U
RVTEST_TSBI_GOTO_MMODE
@end
@end
csrw medeleg, x{medeleg_orig}
@free addr data check medeleg medeleg_orig
#endif // S_SUPPORTED
@end
)");
}

void ExceptionsU(Test& t) {
  Script s{t, {{"cg", "ExceptionsU_cg"}, {"quiet", "0"}, {"one", "0"}}};
  s("@chunk");
  Run(s, {kBranchTaken, kBranchNotTaken, kJal, kJalr, kFetchFault, kIllegal, kIllegalSeed, kBreakpoint,
          kLoadMisaligned, kLoadFault, kStoreMisaligned, kStoreFault, kPriorityLoad, kPriorityStore});
  s(R"(
@section cp_ecall_u: Ecall
@case ecall_u
RVTEST_TSBI_ECALL_TEST  # test ecall to execution environment that just returns
# ecall returns mepc in a0 (x10).  Store a0 in signature as proof ecall took place.
@check 10
@section cp_mstatus_ie: ecall from user mode with MIE=0 vs MIE=1
@regs save mask
@tsbi csrr x{save}, mstatus
LI(x{mask}, 0x88) # mstatus.MIE=0, mstatus.MPIE=0
@tsbi csrc mstatus, x{mask}
@case ecall_mie_0
RVTEST_TSBI_ECALL_TEST
LI(x{mask}, 0x80) # mstatus.MIE=0, mstatus.MPIE=1, then when returning from SBI call, mstatus.MIE becomes 1
@tsbi csrs mstatus, x{mask}
@case ecall_mie_1
RVTEST_TSBI_ECALL_TEST
@tsbi csrw mstatus, x{save}
@free save mask
)");
}

// The traps of ExceptionsS, for the value in stval, and page faults.
void Sstvala(Test& t) {
  Script s{t, {{"cg", "Sstvala_cg"}, {"quiet", "0"}}};
  s(R"(
@chunk

# Page-table labels for Sstvala page-fault tests (rvtest_Sroot_pg_tbl is
# already declared by the framework). Injected into .data via .pushsection.
.pushsection .data
#ifdef SV39_SUPPORTED
.p2align 12
rvtest_slvl1_pg_tbl: .zero 4096   # Sv39 L1 intermediate PT (unused on Sv32)
#endif  // SV39_SUPPORTED
#if defined(SV39_SUPPORTED) || defined(SV32_SUPPORTED)
.p2align 12
rvtest_slvl0_pg_tbl: .zero 4096   # leaf PT (Sv39/Sv32)
.p2align 12
rvtest_pf_data:      .zero 4096   # physical backing page for the fault VA
#endif  // SV39_SUPPORTED || SV32_SUPPORTED
.popsection

)");
  Run(s, {kLoadFault, kStoreFault, kFetchFault, kLoadMisaligned, kStoreMisaligned, kJalr, kIllegal});
  s(R"(
@def identity_map
@regs pte tmp slot
# Identity superpage for code+data (PC-relative, link-address agnostic)
auipc x{pte}, 0
#if __riscv_xlen == 64
LI(x{tmp}, (~((1 << 30) - 1)))
#else
LI(x{tmp}, (~((1 << 22) - 1)))
#endif
and x{pte}, x{pte}, x{tmp}
srli x{pte}, x{pte}, 12
slli x{pte}, x{pte}, 10
LI(x{tmp}, (PTE_D | PTE_A | PTE_R | PTE_W | PTE_X | PTE_V))
or x{pte}, x{pte}, x{tmp}
LA(x{slot}, rvtest_Sroot_pg_tbl)
LA(x{tmp}, rvtest_code_begin)
#if __riscv_xlen == 64
srli x{tmp}, x{tmp}, 30
andi x{tmp}, x{tmp}, 0x1FF
slli x{tmp}, x{tmp}, 3
add x{slot}, x{slot}, x{tmp}
sd x{pte}, 0(x{slot})
#else
srli x{tmp}, x{tmp}, 22
andi x{tmp}, x{tmp}, 0x3FF
slli x{tmp}, x{tmp}, 2
add x{slot}, x{slot}, x{tmp}
sw x{pte}, 0(x{slot})
#endif
sfence.vma
@free pte tmp slot
@end
@def fault op

# Testcase: {op}_{kind}_page_fault_{xlen}
@case {op}_{kind}_page_fault_{xlen}
LI(x{addr}, {va})
@if kind store
@if op sw
LI(x{data}, 0xdeadbeef)
@else
LI(x{data}, 0xdeadbeefdeadbeef)
@end
@end
@if kind instr
jalr x1, 0(x{addr})
@else
{op} x{data}, 0(x{addr})
@end
@end
@def page_faults
@section cp_stval_{kind}_page_fault: {title}

#if __riscv_xlen == 64
#ifdef SV39_SUPPORTED
# RV64: Sv39
@let xlen rv64
@let va 0x140300000
SATP_SETUP_RV64(sv39)
sfence.vma
@identity_map
PTE_SETUP_SV39(rvtest_slvl1_pg_tbl, (PTE_V), {va}, LEVEL2)
PTE_SETUP_SV39(rvtest_slvl0_pg_tbl, (PTE_V), {va}, LEVEL1)
PTE_SETUP_SV39(rvtest_pf_data, ({flags}), {va}, LEVEL0)
sfence.vma
@for op {ops}
@fault {op}
@end
csrwi satp, 0
sfence.vma

#endif  // SV39_SUPPORTED
#else
#ifdef SV32_SUPPORTED
# RV32: Sv32
@let xlen rv32
@let va 0xc0300000
SATP_SETUP_SV32
sfence.vma
@identity_map
PTE_SETUP_SV32(rvtest_slvl0_pg_tbl, (PTE_V), {va}, LEVEL1)
PTE_SETUP_SV32(rvtest_pf_data, ({flags}), {va}, LEVEL0)
sfence.vma
@fault {first}
csrwi satp, 0
sfence.vma

#endif  // SV32_SUPPORTED
#endif  // xlen
@end

# --- Page-fault tests (VM required) ---
@regs addr data
@let kind load
@let ops lw ld
@let first lw
@let title Load Page Fault (W-only PTE, no R)
@let flags PTE_D | PTE_A | PTE_W | PTE_V
@page_faults
@free addr data
@regs addr data
@let kind store
@let ops sw sd
@let first sw
@let title Store Page Fault (R|X PTE, no W)
@let flags PTE_D | PTE_A | PTE_R | PTE_X | PTE_V
@page_faults
@free addr data
@regs addr
@let kind instr
@let ops jalr
@let first jalr
@let title Instruction Page Fault (R|W PTE, no X)
@let flags PTE_D | PTE_A | PTE_R | PTE_W | PTE_V
@page_faults
@free addr
)");
}
