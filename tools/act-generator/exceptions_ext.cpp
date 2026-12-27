// The tests of exceptions of F, Zaamo, Zalrsc and the compressed instructions.
// Derived from riscv-arch-test: copyright, licences and changes in generator.h.
#include "privileged.h"

void ExceptionsF(Test& t) {
  Script s{t, {{"cg", "ExceptionsF_cg"}}};
  s(R"(
@def set_fs
@tsbi csrc mstatus, x{clear_mask}
@tsbi csrs mstatus, x{set_mask}
@end
@def csr_instructions
@regs check
@for csr fcsr frm fflags
@for op csrw csrrs csrrc
@set_fs
@if op csrw
LI(x{check}, 0)
@case csrw_{csr}_zero_{tail}
@write {csr} check
@else
@let from {frm}
@if csr fcsr fflags
LI(x{check}, -1)
@let from {check}
@end
@case {op}_{csr}_{tail}
{op} x{check}, {csr}, x{from}
@read {csr} check
@end
@let last {csr}_{op}
@if last fflags_csrrc
@else

@end
@end
@end
@free check
@end
@def unaligned op reg
@case {op}_{tail}
@set_fs
LA(x{int2}, scratch)
addi x{int2}, x{int2}, 2
{op} f{reg}, 0(x{int2})
@checkf reg
@end
@def before op
LI(x{int2}, 0xB0BACAFE)
@set_fs
@case {op}_{tail}
@end
@def float instr
{instr}
nop
@checkf to
@end
@def int instr
{instr}
nop
@check int
@end
@def fp_instructions
@regs int int2
@fregs to a b c
@unaligned fsw {a}
@unaligned flw {b}
@for op fadd.s fsub.s fmul.s fdiv.s fsgnj.s fmin.s
@before {op}
@float {op} f{to}, f{a}, f{b}
@end
@before fcvt.w.s
@int fcvt.w.s x{int}, f{a}
@before fcvt.s.w
@float fcvt.s.w f{to}, x{int}
@before fmadd.s
@float fmadd.s f{to}, f{a}, f{b}, f{c}
@before fsqrt.s
@float fsqrt.s f{to}, f{a}
@before feq.s
@int feq.s x{int}, f{a}, f{b}
@before fmv.x.w
@int fmv.x.w x{int}, f{a}
@before fmv.w.x
@float fmv.w.x f{to}, x{int}
@before fclass.s
@int fclass.s x{int}, f{a}
#ifdef D_SUPPORTED
@case fcvt.s.d_{tail}
@set_fs
LI(x{int2}, 0xB0BACAFE)
@float fcvt.s.d f{to}, f{a}
#endif
#ifdef ZFA_SUPPORTED
@case fround.s_{tail}
@set_fs
@float fround.s f{to}, f{a}
@case fli.s_{tail}
@set_fs
@float fli.s f{to}, 2.5
#if __riscv_xlen == 32
#ifdef D_SUPPORTED
@case fmvh.x.d_32_{tail}
@set_fs
@int fmvh.x.d x{int}, f{a}
@case fmvp.d.x_32_{tail}
@set_fs
@float fmvp.d.x f{to}, x{int}, x{int2}
#endif // D_SUPPORTED
#endif // __riscv_xlen == 32
#endif // ZFA_SUPPORTED
@free int int2
@ffree to a b c
@end
@def load_misaligned op
@regs addr
@fregs check
LI(x{addr}, 0xBEE{offset}CAFE)
fcvt.s.w f{check}, x{addr}
LA(x{addr}, scratch)
addi x{addr}, x{addr}, {offset}
@case {op}_off{offset}
{op} f{check}, 0(x{addr})
@checkf check
@free addr
@ffree check
@end
@def store_misaligned op
@regs addr check
@fregs data
LI(x{check}, 0xBEE{offset}CAFE)
fcvt.s.w f{data}, x{check}
LA(x{addr}, scratch)
addi x{addr}, x{addr}, {offset}
@case {op}_off{offset}
{op} f{data}, 0(x{addr})
LA(x{addr}, scratch)
@for word 0 4 8 12 16 20
lw x{check}, {word}(x{addr})
@check check
@end
@free addr check
@ffree data
@end
@def misaligned kind s d h
@for offset 0..15

# Testcase: {s} with offset {offset} (LSBs: {offset:b4})
@{kind}_misaligned {s}
#ifdef D_SUPPORTED

# Testcase: {d} with offset {offset} (LSBs: {offset:b4})
@{kind}_misaligned {d}
#endif

#ifdef ZFHMIN_SUPPORTED

# Testcase: {h} with offset {offset} (LSBs: {offset:b4})
@{kind}_misaligned {h}
#endif
@end
@end
@chunk
@regs init
@for i 0..31
LI(x{init}, {i:next})
fcvt.s.w f{i}, x{init}
@end
@free init
@section cp_mstatus_fs_illegal_instr: Test that illegal instructions trap when mstatus.fs is set to 0 (Off)
@regs clear_mask frm set_mask
LI(x{clear_mask}, 0x6000) # MSTATUS_FS mask
LI(x{set_mask}, 0) # MSTATUS_FS = Off
LI(x{frm}, 0)
@let tail 0__mstatus_fs_illegal_instr
@fp_instructions
@free clear_mask frm set_mask
@section cp_mstatus_fs_csr_access: Test that access to floating point CSRs trap when mstatus.fs is set to 0 (Off)
@regs mask check
LI(x{mask}, 0x6000) # MSTATUS_FS mask
@for csr fcsr frm fflags
@for op csrr csrw csrc csrs
@tsbi csrc mstatus, x{mask}
LI(x{check}, -1)
@case {op}_{csr}_00__mstatus_fs_csr_access
@if op csrr
{op} x{check}, {csr}
@else
{op} {csr}, x{check}
@end
# Need to enable mstatus.FS so that the csrs can be accessed
@tsbi csrs mstatus, x{mask}
@read {csr} check
@end
@end
@free mask check
@section cp_mstatus_fs_legal: Test that instructions execute correctly when mstatus.fs is set to 1 (Clean)
@regs clear_mask frm set_mask
LI(x{clear_mask}, 0x6000) # MSTATUS_FS mask
LI(x{frm}, 0b100) # frm = RMM, a legal rounding mode
@for i 1..3
@let field i<<13
LI(x{set_mask}, {field}) # mstatus.FS = {i}
@let tail {i}__mstatus_fs_legal
@csr_instructions
@fp_instructions
@end
@free clear_mask frm set_mask
@section cp_load_address_misaligned: Test load instructions on misaligned addresses to check for traps
@ Testing all offsets upto 16
@misaligned load flw fld flh
@section cp_load_access_fault: Test load instructions on access fault addresses to check for traps
@regs addr
@fregs check
#ifdef RVMODEL_ACCESS_FAULT_ADDRESS
LI(x{addr}, 0xBEE1CAFE)
fcvt.s.w f{check}, x{addr}
LA(x{addr}, RVMODEL_ACCESS_FAULT_ADDRESS)
@case flw_fault
flw f{check}, 0(x{addr})
#ifdef D_SUPPORTED
@case fld_fault
fld f{check}, 0(x{addr})

#endif

#ifdef ZFHMIN_SUPPORTED
@case flh_fault
flh f{check}, 0(x{addr})
#endif

#endif // RVMODEL_ACCESS_FAULT_ADDRESS

@free addr
@ffree check
@section cp_store_address_misaligned: Test store instructions on misaligned addresses to check for traps
@ Testing all offsets upto 16
@misaligned store fsw fsd fsh
@section cp_store_access_fault: Test store instructions on access fault addresses to check for traps
@regs addr
@fregs data
#ifdef RVMODEL_ACCESS_FAULT_ADDRESS
LI(x{addr}, 0xBEE1CAFE)
fcvt.s.w f{data}, x{addr}
LA(x{addr}, RVMODEL_ACCESS_FAULT_ADDRESS)
@case fsw_fault
fsw f{data}, 0(x{addr})

#ifdef D_SUPPORTED
@case fsd_fault
fsd f{data}, 0(x{addr})
#endif
#ifdef ZFHMIN_SUPPORTED
@case fsh_fault
fsh f{data}, 0(x{addr})
#endif
#endif // RVMODEL_ACCESS_FAULT_ADDRESS

@free addr
@ffree data
)");
}

void ExceptionsZaamo(Test& t) {
  Script s{t, {{"cg", "ExceptionsZaamo_cg"}}};
  s(R"(
@def amo op width
LI(x{to}, 0xBAD)
@case {before}{op}_{width}{after}
{op}.{width} x{to}, x{from}, (x{addr})
@check to
@end
@def amos width
@for op amoswap amoadd amoxor amoand amoor amomin amomax amominu amomaxu
@amo {op} {width}
@end
@end
@def all_amos
@amos w
#if __riscv_xlen == 64
@amos d
#endif
#ifdef ZABHA_SUPPORTED
@amos h
@amos b
#endif
#ifdef ZACAS_SUPPORTED
@amo amocas w
@amo amocas d
#if __riscv_xlen == 64
@amo amocas q
#endif
#endif
@end
@chunk
@section cp_amo_address_misaligned: Test amo instructions on misaligned addresses to check for traps
@ Testing all offsets upto MISALIGNED_MAX_ATOMICITY_GRANULE_SIZE+1
@pair to
@pair from
@regs addr
@let before
@for offset 0..31

# Offset {offset} (LSBs: {offset:b5})
LA(x{addr}, scratch)

LI(x{from}, 0xDEADBEEF)

sw x{from}, 0(x{addr})
sw x{from}, 4(x{addr})
sw x{from}, 8(x{addr})
sw x{from}, 12(x{addr})

# Update scratch address to be misaligned with offset {offset}
addi x{addr}, x{addr}, {offset}

LI(x{from}, 1)
@let after _offset_{offset}
@all_amos
@end
@free to to_odd from from_odd addr
@pair to
@pair from
@regs addr
#ifdef RVMODEL_ACCESS_FAULT_ADDRESS
@section cp_amo_access_fault: Test amo instructions on restricted memory and check for access fault
LI(x{from}, 1)

LI(x{addr}, RVMODEL_ACCESS_FAULT_ADDRESS)
@let before amo_access_fault_
@let after
@all_amos
#endif
@free to to_odd from from_odd addr
)");
}

void ExceptionsZalrsc(Test& t) {
  Script s{t, {{"cg", "ExceptionsZalrsc_cg"}}};
  s(R"(
@def lr bin before
LI(x{check}, {before})
@case {bin}
lr.{w} x{check}, (x{addr})
@check check
@end
@# A pair may fail without a reason, a loop of the two not.
@def lrsc
@let loop {cg}_{cp}_sc_{w}_off{offset}
@if legal 1
LI(x{check}, 100) # retry counter for constrained LR/SC loop
{loop}_retry:
@end
@case lr.{w}_off{offset}
lr.{w} x{old}, (x{addr})
addi x{rd}, x0, -1107
@case sc.{w}_off{offset}
sc.{w} x{rd}, x{data}, (x{addr})
@if legal 1
beqz x{rd}, {loop}_success # SC succeeded, skip retry
addi x{check}, x{check}, -1 # decrement retry count
bnez x{check}, {loop}_retry # retry LR/SC if not exhausted
{loop}_success:
@end
@check old
@check rd
  # Check scratch region
@for word 0 4 8 12
lw x{check}, {word}(x{base})
@check check
@end
@end
@def store_case w bin_lr bin_sc
@case {bin_lr}
lr.{w} x{old}, (x{addr})
addi x{rd}, x0, -1107
@case {bin_sc}
sc.{w} x{rd}, x{data}, (x{addr})
@check old
@check rd
@end
@chunk
@section cp_load_address_misaligned
@regs addr check
@for offset 0..7

# Offset {offset} (LSBs: {offset:b3})
LA(x{addr}, scratch)
addi x{addr}, x{addr}, {offset}
@let w w
@lr lr.w_off{offset} 0xBAD
#if __riscv_xlen == 64
@let w d
@lr lr.d_off{offset} 0xBAD
#endif

@end
@free addr check
@for off1 0 1
@regs addr check
#ifdef RVMODEL_ACCESS_FAULT_ADDRESS
@section {off1:cp_load_access_fault|cp_load_access_misaligned_priority}

LI(x{addr}, RVMODEL_ACCESS_FAULT_ADDRESS)
@if off1 1
addi x{addr}, x{addr}, 1
@end
@let w w
@lr lr.w_{off1:load_access_fault|off1_priority} 0xBAD
#if __riscv_xlen == 64
@let w d
@lr lr.d_{off1:load_access_fault|off1_priority} 0xBAD
#endif
#endif

@free addr check
@end
@regs addr data rd old base check
@section cp_store_address_misaligned_legal_w/illegal_w/legal_d/illegal_d
@for offset 0..7

# Offset {offset} (LSBs: {offset:b3})
LA(x{base}, scratch)
addi x{addr}, x{base}, {offset}
LI(x{data}, 0xDECAFCAB)
LI(x{old}, 0xBAD)
@let w w
@let legal {offset:1|0|0|0|1|0|0|0}
@let cp cp_store_address_misaligned_{legal:illegal|legal}_w
@lrsc
#if __riscv_xlen == 64
LI(x{old}, 0xBAD)
@let w d
@let legal {offset:1|0|0|0|0|0|0|0}
@let cp cp_store_address_misaligned_{legal:illegal|legal}_d
@lrsc
#endif
@end
@free addr data rd base old check
@for off1 0 1
@regs addr data rd old
#ifdef RVMODEL_ACCESS_FAULT_ADDRESS
@section {off1:cp_store_access_fault|cp_store_access_misaligned_priority}
@if off1 0

LI(x{addr}, RVMODEL_ACCESS_FAULT_ADDRESS)
LI(x{data}, 0xADDEDCAB)
@else
LA(x{addr}, RVMODEL_ACCESS_FAULT_ADDRESS)
addi x{addr}, x{addr}, 1
LI(x{data}, 0xDECAFCAB)
@end
LI(x{old}, {off1:0xBAD|0xDECAFCAB})
@store_case w lr.w_{off1:store_fault|off1_priority} sc.w_{off1:fault|off1_priority}
#if __riscv_xlen == 64
LI(x{data}, 0xDEADBEEFDECAFCAB)
LI(x{old}, {off1:0xBAD|0xDECAFCAB})
@store_case d lr.d_{off1:store_fault|off1_priority} sc.d_{off1:fault|off1_priority}
#endif
#endif

@free addr data rd old
@end
)");
}

void ExceptionsZc(Test& t) {
  Script s{t, {{"cg", "ExceptionsZc_cg"}}};
  s(R"(
@def start
@let sp 0
@if instr c.lwsp c.ldsp c.flwsp c.fldsp c.swsp c.sdsp c.fswsp c.fsdsp
@let sp 1
@end
@cregs addr base check
@cfregs data
@let fp 0
@let reg x{check}
@if instr c.flw c.flwsp c.fld c.fldsp c.fsw c.fswsp c.fsd c.fsdsp
@let fp 1
@let reg f{data}
@end
@end
@def access_misaligned
@if sp 1
mv x{base}, sp
LA(sp, scratch)
addi sp, sp, {offset}
@case {instr}_off{offset}
{instr} {reg}, 0(sp)
mv sp, x{base}
@else
LA(x{addr}, scratch)
addi x{addr}, x{addr}, {offset}
@case {instr}_off{offset}
{instr} {reg}, 0(x{addr})
@end
@end
@def load_misaligned
@start
@access_misaligned
@if fp 1
@checkf data
@else
@check check
@end
@free addr base check
@ffree data
@end
@def store_misaligned
@start
LA(x{addr}, scratch)
@let fill offset<<0|filler<<0
LI(x{base}, 0x{fill:x})
@for word 0 4 8 12
sw x{base}, {word}(x{addr})
@end
@if fp 1
LA(x{addr}, scratch)
addi x{addr}, x{addr}, 32
@if instr c.fsd c.fsdsp
fld f{data}, 0(x{addr})
@else
flw f{data}, 0(x{addr})
@end
@else
LI(x{check}, 0xDEADBEEF)
@end
@access_misaligned
LA(x{addr}, scratch)
@for word 0 4 8 12
lw x{check}, {word}(x{addr})
@check check
@end
@free addr base check
@ffree data
@end
@def fault
@start
@let from x{addr}
@if sp 1
mv x{base}, sp
@let from sp
@end
LI({from}, RVMODEL_ACCESS_FAULT_ADDRESS)
@case {instr}_fault
{instr} {reg}, 0({from})
  #Faulting compressed instruction can land on or 2 bytes past a 4 byte boundary (Resume address is 8 or 6 bytes after instr addr); Three c.nops provide 6 bytes buffer
c.nop
c.nop
c.nop
@if sp 1
mv sp, x{base}
@end
@free addr base check
@ffree data
@end
@def each instructions
@for instr {instructions}

@if test fault
# Testcase: {instr} with faulting address
@else
# Testcase: misaligned {instr} with offset {offset} (LSBs: {offset:b3})
@end
@{test}
@end
@end
@def all_instructions store test
@each {store:c.lw c.lwsp|c.sw c.swsp}

#if __riscv_xlen == 64
@each {store:c.ld c.ldsp|c.sd c.sdsp}

#endif

#ifdef ZCB_SUPPORTED
@each {store:c.lh c.lhu c.lbu|c.sb c.sh}

#endif

#ifdef ZCF_SUPPORTED
@each {store:c.flw c.flwsp|c.fsw c.fswsp}

#endif

#ifdef ZCD_SUPPORTED
@each {store:c.fld c.fldsp|c.fsd c.fsdsp}

#endif
@end
@let filler 202235904
@chunk
@regs addr
# Load FP test data from scratch if FP is supported
LA(x{addr}, scratch)
#ifdef F_SUPPORTED
FLREG f8, 0(x{addr})
#endif

@free addr
@section cp_load_address_misaligned: Compressed Misaligned Loads
@for offset 0..7
@all_instructions 0 load_misaligned
@end
@section cp_store_address_misaligned: Compressed Misaligned Stores
@for offset 0..7
@all_instructions 1 store_misaligned
@end
#ifdef RVMODEL_ACCESS_FAULT_ADDRESS
@section cp_load_access_fault: Test every type of compressed load to a faulting address and check that each one throws a load access fault.
@all_instructions 0 fault
#endif
#ifdef RVMODEL_ACCESS_FAULT_ADDRESS
@section cp_store_access_fault: Test every type of compressed store to a faulting address and check that each one throws a store access fault.
@all_instructions 1 fault
#endif
@section cp_breakpoint: Breakpoint
@case c_ebreak
c.ebreak
@section cp_illegal_instruction: Illegal Instruction
.p2align 2
@case illegal0
.insn 0x00
)");
}
