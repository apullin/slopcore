// The privileged tests of the floating-point and vector state: SmF, SmV, SmVF
// and ZicsrF.
// Derived from riscv-arch-test: copyright, licences and changes in generator.h.
#include "privileged.h"

void SmF(Test& t) {
  Script s{t, {{"cg", "SmF_cg"}}};
  s(R"(
@def set_fs
@let bits fs<<13
LI(x{temp}, 24576)  # 11 in bits 14:13
csrc mstatus, x{temp} # Clear mstatus.FS=00
LI(x{temp}, {bits})  # put fs in bits 14:13
csrs mstatus, x{temp} # Set mstatus.FS to {fs}
@end
@def run insn
@set_fs
@case fs{fs}_{insn}
{insn} # execute instruction with mstatus.FS={fs}
@read mstatus temp
@end
@chunk
@section cp_fcsr_access: Read, write all 1s, write all 0s, set all 1s, set all 0s, restore all fp CSRs from machine mode with different mstatus.FS
@regs ones check scratch temp save
LI(x{ones}, -1)

@for fs 0..3
@for csr fcsr frm fflags
# Testcase: {csr} access with mstatus.FS={fs}: write 1s
@set_fs
csrr x{save}, {csr}    # Save CSR
@case fs{fs}_{csr}_csrrw1_mstatus
csrw {csr}, x{ones}    # Write all 1s to CSR
@read mstatus check
@case fs{fs}_{csr}_csrrw1_csr
@read {csr} check

# Testcase: {csr} access with mstatus.FS={fs}: write 0s
@set_fs
@case fs{fs}_{csr}_csrrw0_mstatus
csrw {csr}, zero   # Write all 0s to CSR
@read mstatus check
@case fs{fs}_{csr}_csrrw0_csr
@read {csr} check

# Testcase: {csr} access with mstatus.FS={fs}: set all bits
@set_fs
@case fs{fs}_{csr}_csrs_all_mstatus
csrs {csr}, x{ones}    # Set all CSR bits
@read mstatus check
@case fs{fs}_{csr}_csrs_all_csr
@read {csr} check

# Testcase: {csr} access with mstatus.FS={fs}: clear all bits
@set_fs
@case fs{fs}_{csr}_csrrc_all_mstatus
csrc {csr}, x{ones}    # Clear all CSR bits
@read mstatus check
@case fs{fs}_{csr}_csrrc_all_csr
@read {csr} check
csrw {csr}, x{save}       # Restore CSR

@end
@end
@section cp_mstatus_FS_transition: Attempt different types of fp instructions crossed with values of mstatus.FS
  # set up for cp_mstatus_FS_transition
LA(x{scratch}, scratch)  # pointer to scratch register
@loadf 1 32 0x3f800000 1.0
@loadf 2 32 0x40400000 3.0
@loadf 3 32 0x800000 tiny
@for fs 0..3
@if fs 0 3
@let cp cp_mstatus_FS_transition_nondeterministic
@for insn
@ fsw f1, 0(x{scratch})
@ fcvt.w.s x{temp}, f0
@ feq.s x{temp}, f1, f2
@ fmv.x.w x{temp}, f1
@ fclass.s x{temp}, f3
@ csrr x{temp}, fcsr
@ csrr x{temp}, frm
@ csrr x{temp}, fflags

# Testcase: {insn} with mstatus.FS={fs}
@run {insn}
@end
@end
@let cp cp_mstatus_FS_transition
@for op 0 1 2
@for csr fcsr frm fflags
@let insn {op:csrrw|csrrs|csrrc} x{temp}, {csr}, x{temp}

# Testcase: {insn} with mstatus.FS={fs}
LI(x{temp}, 24576)
csrs mstatus, x{temp} # Set mstatus.FS to dirty
LI(x{temp}, {op:0|0|1})
csrw {csr}, x{temp} # Initialize {csr}
@set_fs
LI(x{temp}, 1) # make {insn} change {csr}
@case fs{fs}_{insn}
{insn} # execute instruction with mstatus.FS={fs}
@read mstatus temp
@end
@end
@for insn
@ flw f0, 0(x{scratch})
@ fadd.s f0, f1, f2
@ fsub.s f0, f1, f2
@ fmul.s f0, f1, f2
@ fdiv.s f0, f1, f2
@ fcvt.s.w f0, x0
@ fmadd.s f0, f1, f2, f3
@ fsqrt.s f0, f1
@ fsgnj.s f0, f1, f2
@ fmv.w.x f0, x{temp}
@ fmin.s f0, f1, f2
@ add x{temp}, x{temp}, x{temp}

# Testcase: {insn} with mstatus.FS={fs}
@run {insn}
@end

#ifdef D_SUPPORTED

# Testcase: fcvt.s.d f0, f1 with mstatus.FS={fs}
@run fcvt.s.d f0, f1

#if __riscv_xlen == 32
#ifdef ZFA_SUPPORTED
@if fs 0 3
@let cp cp_mstatus_FS_transition_nondeterministic

# Testcase: fmvh.x.d x{temp}, f1 with mstatus.FS={fs}
@run fmvh.x.d x{temp}, f1
@let cp cp_mstatus_FS_transition
@end

# Testcase: fmvp.d.x f0, x{temp}, x{temp} with mstatus.FS={fs}
@run fmvp.d.x f0, x{temp}, x{temp}

#endif
#endif
#endif

#ifdef ZFA_SUPPORTED

@run fli.s f0, 0.5

@run fround.s f0, f3, rup

#endif
@end
@free ones check temp scratch save
)");
}

void SmVF(Test& t) {
  Script s{t, {{"cg", "SmVF_cg"}}};
  s(R"(
@def set_fs_vs f v
@let bits f<<13|v<<9
LI(x{temp}, 26112)
csrc mstatus, x{temp}  # clear FS and VS
LI(x{temp}, {bits})
csrs mstatus, x{temp}  # FS={f}, VS={v}
@end
@def load_values
LI(x{temp}, 0x3f800000)  # 1.0f
fmv.w.x f1, x{temp}
vsetvli x{temp}, x0, e32, m1, ta, ma  # vl = VLMAX so the fills cover whole registers
vfmv.v.f v1, f1   # v1 = 1.0 in each lane
vmv.v.i v2, 0     # v2 = 0
vfmv.v.f v4, f1   # v4 = 1.0
vfmv.v.f v5, f1   # v5 = 1.0
vsetivli x{temp}, 4, e32, m1, tu, mu  # vill=0, vl=4
csrw vstart, x0
@end
@# The operands of vfadd: which of them are 0.
@def vfadd_operands
@let name {n:vs1_0_vs2_0|vs1_0_vs2_n|vs1_n_vs2_0|vs1_n_vs2_n}
@let vs2 {n:v2|v1|v2|v1}
@let vs1 {n:v2|v2|v1|v4}
@end
@chunk
@regs temp
@section cp_vectorfp_mstatus_fs_state_affecting_register: vfmv.f.s under FS=Initial(1)/Clean(2); should set FS=Dirty
@for fs 1 2
@set_fs_vs 3 3
@load_values
@set_fs_vs {fs} 3
@case vfmv_f_s_fs{fs}
vfmv.f.s f1, v2
@read mstatus temp
@end
@section cp_vectorfp_mstatus_fs_state_affecting_csr: vfdiv.vv 1.0/0.0 under FS=Initial/Clean; sets DZ in fflags
@for fs 1 2
@for trial 0..2
@set_fs_vs 3 3
@load_values
csrwi fcsr, 0  # clear fcsr (fflags+frm) under FS=Dirty; clearing fflags alone leaves fcsr stale in some traces
@set_fs_vs {fs} 3
@case vfdiv_vv_fs{fs}_t{trial}
vfdiv.vv v3, v1, v2  # 1.0/0.0 -> +inf, DZ flag
@read mstatus temp
@flags
@end
@end
@for fs 1 2
@set_fs_vs 3 3
@load_values
vfdiv.vv v6, v1, v2  # v6 = +inf
LI(x{temp}, 0xff800000)  # -inf
fmv.w.x f2, x{temp}
vfmv.v.f v7, f2  # v7 = -inf
csrwi fcsr, 0  # clear fcsr (fflags+frm) under FS=Dirty
@set_fs_vs {fs} 3
@case vfadd_inf_minf_fs{fs}
vfadd.vv v3, v6, v7  # inf + -inf -> NV flag
@read mstatus temp
@flags
@end
@section cp_vectorfp_mstatus_fs_state_nonaffecting: vfadd.vv under FS=Initial/Clean across all 4 vs1_zero × vs2_zero combinations
@for fs 1 2
@for n 0..3
@vfadd_operands
@set_fs_vs 3 3
@load_values
csrwi fcsr, 0  # clear fcsr under FS=Dirty
@set_fs_vs {fs} 3
@case vfadd_{name}_fs{fs}
vfadd.vv v3, {vs2}, {vs1}
@flags
@end
@end
@section cp_vectorfp_mstatus_fs_off: vfadd.vv with FS=Off (VS=Dirty) -> illegal-instruction trap; cover all vs1/vs2 patterns
@for n 0..3
@vfadd_operands
@set_fs_vs 3 3
@load_values
@set_fs_vs 0 3
@case vfadd_{name}_fs_off
vfadd.vv v3, {vs2}, {vs1}  # traps: FS=Off
@end
@set_fs_vs 3 3
@free temp
)");
}

void SmV(Test& t) {
  Script s{t, {{"cg", "SmV_cg"}}};
  s(R"(
@def set_vs v
@let bits v<<9
LI(x{temp}, 1536)
csrc mstatus, x{temp}  # clear VS
LI(x{temp}, {bits})
csrs mstatus, x{temp}  # VS={v}
@end
@def load_vill reg
#if __riscv_xlen == 32
LI(x{reg}, 0x80000000)
#else
LI(x{reg}, 0x8000000000000000)
#endif
@end
@def check_vset
@check temp
@read vtype check
@end
@let mask 0x600
@regs temp
@chunk vcsr
@section cp_vcsrrswc: csrrs/csrrc/csrrw against each vector CSR (vstart, vxsat, vxrm, vcsr, vl, vtype, vlenb)
@set_vs 3
@regs save check
LI(x{save}, -1)  # all 1s mask for csr ops
@for csr vstart vxsat vxrm vcsr vl vtype vlenb
@for op csrrs csrrc csrrw
@if csr vl vtype vlenb
@case {csr}_{op}
{op} x0, {csr}, x{save}
@read {csr} check
@else
@for vs 1 2
@let preset 0
@if op csrrc
@let preset 1
@end
csrwi {csr}, {preset}  # preset so {op} changes {csr}
@set_vs {vs}
@case {csr}_{op}_vs{vs}
{op} x0, {csr}, x{save}
LI(x{temp}, 1536)
@read mstatus check temp
@read {csr} check
@end
@end
@end
@end
@set_vs 3
@free save check
@regs walk mask_reg check
@for csr vstart vxsat vxrm vcsr
@chunk vcsr
@if csr vstart
@header cp_vcsrs_walking1s: csrrw walking-1s into vstart/vxsat/vxrm/vcsr (covers walking_ones_rs1 bins 0..XLEN-1)
@end
@set_vs 3
# walking-1s on {csr}
LI(x{mask_reg}, -1)  # all 1s
LI(x{walk}, 1)   # one-hot starting at bit 0
@for i 0..63
@if i 32
#if __riscv_xlen == 64
@end
csrc {csr}, x{mask_reg}  # clear all bits
@case {csr}_bit_{i}
csrw {csr}, x{walk}  # walking-1 bit {i}
@read {csr} check
slli x{walk}, x{walk}, 1
@end
#endif
@end
@free walk mask_reg check
@chunk vcsr
@section cp_vstart_out_of_bounds: csrrw vstart with rs1 = 2^16 (above max VLEN-1)
@set_vs 3
@regs rs1
LI(x{rs1}, 0x10000)  # 2^16
@case vstart_oob
@write vstart rs1
@free rs1
@chunk vset
@regs check
@section cp_mstatus_vs_set_dirty_arithmetic: VS=Initial(1)/Clean(2) -> vadd.vv -> expect Dirty
@for vs 1 2
@set_vs 3
vsetivli x0, 1, e32, m1, tu, mu
vmv.v.i v1, 1
vmv.v.i v2, 2
@set_vs {vs}
@case vadd_vs{vs} | cp_mstatus_vs_set_dirty_arithmetic
vadd.vv v3, v1, v2
@read mstatus check
@end
@section cp_mstatus_vs_set_dirty_csr: VS=Initial/Clean -> vsetvli -> expect Dirty
@for vs 1 2
@set_vs 3
@set_vs {vs}
@case vsetvli_vs{vs} | cp_mstatus_vs_set_dirty_csr
vsetvli x{temp}, x0, e16, m2, tu, mu
@read mstatus check
@end
@free check
@chunk vset
@section cp_mstatus_vs_off_arithmetic: VS=Off + misa.V active -> vector arithmetic traps illegal-instruction
@set_vs 3
vsetivli x0, 1, e32, m1, tu, mu
vmv.v.i v1, 1
vmv.v.i v2, 2
LI(x{temp}, 0x200000)  # misa.V mask
csrs misa, x{temp}    # set misa.V if writable
@set_vs 0
@case vadd_vs_off | cp_mstatus_vs_off_arithmetic
vadd.vv v3, v1, v2  # traps: VS=Off
@set_vs 3
@section cp_mstatus_vs_off_csr: VS=Off -> vsetvli traps illegal-instruction
@set_vs 3
LI(x{temp}, 0x200000)
csrs misa, x{temp}
@set_vs 0
@case vsetvli_vs_off | cp_mstatus_vs_off_csr
vsetvli x{temp}, x0, e8, m1, tu, mu  # traps: VS=Off
@set_vs 3
@chunk vset
@section cp_misa_v_clear_set: csrrs/csrrc misa with rs1[21]=1 to attempt to clear/set V
@regs check
LI(x{temp}, 0x200000)  # misa.V
@case misa_v_csrrc
csrc misa, x{temp}
@case misa_v_csrrs
csrs misa, x{temp}
@let mask 0x200000
@read misa check temp
@free check
@chunk vset
@section cp_sew_lmul_vsetvl: vsetvl over all (sew, lmul) pairs via rs2
@set_vs 3
@regs rs1 rs2 check
LI(x{rs1}, 1)  # vl = 1
@for sew 0..3
@let e {sew:e8|e16|e32|e64}
@for lmul 0 1 2 3 5 6 7
@let m {lmul:m1|m2|m4|m8||mf8|mf4|mf2}
@let vtype sew<<3|lmul<<0
LI(x{rs2}, 0x{vtype:x2})  # SEW={e}, LMUL={m}
@case vsetvl_{e}_{m}
vsetvl x{temp}, x{rs1}, x{rs2}
@check_vset
@end
@end
@free rs1 rs2 check
@chunk vset
@section cp_sew_lmul_vset_i_vli: vsetvli/vsetivli over all (sew, lmul) immediate combos
@set_vs 3
@regs rs1 check
LI(x{rs1}, 1)  # vl = 1
@for sew 0..3
@let e {sew:e8|e16|e32|e64}
@for lmul 0 1 2 3 5 6 7
@let m {lmul:m1|m2|m4|m8||mf8|mf4|mf2}
@case vsetvli_{e}_{m}
vsetvli x{temp}, x{rs1}, {e}, {m}, tu, mu
@check_vset
@case vsetivli_{e}_{m}
vsetivli x{temp}, 1, {e}, {m}, tu, mu
@check_vset
@end
@end
@free rs1 check
@chunk vset
@section cp_vill_vsetvl: vsetvl from vill=1 with each supported sew, lmul=8
@set_vs 3
@regs rs1 rs2 check
LI(x{rs1}, 1)
@let m8 3
@for sew 0..3
@let e {sew:e8|e16|e32|e64}
LI(x{rs2}, 0x1D)  # illegal vtype to set vill
vsetvl x{temp}, x{rs1}, x{rs2}
@let vtype sew<<3|m8<<0
LI(x{rs2}, 0x{vtype:x2})  # SEW={e}, LMUL=8
@case vill_vsetvl_{e}
vsetvl x{temp}, x{rs1}, x{rs2}
@check_vset
@end
@free rs1 rs2 check
@chunk vset
@section cp_vill_vset_i_vli: vsetvli/vsetivli from vill=1 with each supported sew, lmul=8
@set_vs 3
@regs rs1 rs2 check
LI(x{rs1}, 1)
@for sew 0..3
@let e {sew:e8|e16|e32|e64}
LI(x{rs2}, 0x1D)  # illegal vtype to set vill
vsetvl x{temp}, x{rs1}, x{rs2}
@case vill_vsetvli_{e}
vsetvli x{temp}, x{rs1}, {e}, m8, tu, mu
@check_vset
LI(x{rs2}, 0x1D)
vsetvl x{temp}, x{rs1}, x{rs2}
@case vill_vsetivli_{e}
vsetivli x{temp}, 1, {e}, m8, tu, mu
@check_vset
@end
@free rs1 rs2 check
@chunk vset
@section cp_vill_vsetvl_rs2_vill: vsetvl with rs2[XLEN-1]=1 + valid lower bits, starting from vill=1
@set_vs 3
@regs rs1 rs2 msb check
LI(x{rs1}, 1)
@load_vill {msb}
@for sew 0..3
@let e {sew:e8|e16|e32|e64}
LI(x{rs2}, 0x1D)
vsetvl x{temp}, x{rs1}, x{rs2}
@let vtype_low sew<<3|m8<<0
LI(x{rs2}, 0x{vtype_low:x2})
or x{rs2}, x{rs2}, x{msb}  # set MSB
@case vill_rs2_vill_{e}
vsetvl x{temp}, x{rs1}, x{rs2}
@check_vset
@end
@free rs1 rs2 msb check
@chunk vset
@section cp_vsetvl_rs2_vill: vsetvl with rs2 vill bit set + valid (sew, lmul=1), starting from vill=0
@set_vs 3
@regs rs1 rs2 msb check
LI(x{rs1}, 1)
@load_vill {msb}
@for sew 0..3
@let e {sew:e8|e16|e32|e64}
#if UDB_SEW_MIN == 8
LI(x{rs2}, 0x00)  # SEW=8, LMUL=1
#elif UDB_SEW_MIN == 16
LI(x{rs2}, 0x08)  # SEW=16, LMUL=1
#elif UDB_SEW_MIN == 32
LI(x{rs2}, 0x10)  # SEW=32, LMUL=1
#elif UDB_SEW_MIN == 64
LI(x{rs2}, 0x18)  # SEW=64, LMUL=1
#else
#error "UDB_SEW_MIN unsupported, expected 8, 16, 32, or 64"
#endif
vsetvl x{temp}, x{rs1}, x{rs2}  # clear vill
@let vtype_low sew<<3
LI(x{rs2}, 0x{vtype_low:x2})
or x{rs2}, x{rs2}, x{msb}  # set MSB (vill bit in rs2)
@case rs2_vill_{e}
vsetvl x{temp}, x{rs1}, x{rs2}
@check_vset
@end
@free rs1 rs2 msb check
@chunk vset
@section cp_vtype_vill_set_vl_0: vsetvl with rs2 vill bit set (rs1!=0 nonzero AVL); expect vl=0
@set_vs 3
@regs rs1 rs2 check
LI(x{rs1}, 1)  # nonzero AVL
@load_vill {rs2}
@case vill_set_vl_0
vsetvl x{temp}, x{rs1}, x{rs2}  # rs2 vill set -> vl=0
@check_vset
@free rs1 rs2 check
@chunk vset
@section cp_vsetvl_i_rd_nx0_rs1_x0: vsetvli/vsetvl with rs1=x0, rd!=x0 over all (sew, lmul) combos
@set_vs 3
@regs rs2 check
@for sew 0..3
@let e {sew:e8|e16|e32|e64}
@for lmul 0 1 2 3 5 6 7
@let m {lmul:m1|m2|m4|m8||mf8|mf4|mf2}
vsetivli x{temp}, 1, {e}, {m}, tu, mu  # set vl=1
@case vsetvli_rdnx0_{e}_{m}
vsetvli x{temp}, x0, {e}, {m}, tu, mu
@check_vset
vsetivli x{temp}, 1, {e}, {m}, tu, mu
@let vtype sew<<3|lmul<<0
LI(x{rs2}, 0x{vtype:x2})
@case vsetvl_rdnx0_{e}_{m}
vsetvl x{temp}, x0, x{rs2}
@check_vset
@end
@end
@section cp_vsetvl_i_rd_x0_rs1_x0: vsetvli/vsetvl with rs1=x0, rd=x0 -> keep vl unchanged when vlmax matches
vsetivli x{temp}, 1, e8, m1, tu, mu  # vl=1
@case vsetvli_rdx0
vsetvli x0, x0, e8, m1, tu, mu  # rd=x0/rs1=x0; vlmax matches
@read vl check
@read vtype check
vsetivli x{temp}, 1, e8, m1, tu, mu  # vl=1
@case vsetvl_rdx0
vsetvl x0, x0, x0  # rs2=x0 makes insn-encoded SEW/LMUL = e8/m1
@read vl check
@read vtype check
@free rs2 check
@chunk vset
@section cp_vsetvl_i_avl_eq_zero / eq_vlmax / lt_2x_vlmax / eq_2x_vlmax / gt_2x_vlmax: AVL corner cases for vsetvli and vsetvl
@set_vs 3
@regs rs1 rs2 check
@let cp cp_vsetvl_i_avl_eq_zero
# {cp}
LI(x{rs1}, 0)
@case vsetvli_avl0
vsetvli x{temp}, x{rs1}, e8, m1, tu, mu
@check_vset
LI(x{rs2}, 0x00)
@case vsetvl_avl0
vsetvl x{temp}, x{rs1}, x{rs2}
@check_vset
@let cp cp_vsetvl_i_avl_eq_vlmax
# {cp}
vsetvli x{rs1}, x0, e8, m1, tu, mu  # rs1 = VLMAX
@case vsetvli_avl_eq
vsetvli x{temp}, x{rs1}, e8, m1, tu, mu
@check_vset
vsetvli x{rs1}, x0, e8, m1, tu, mu  # reload VLMAX
LI(x{rs2}, 0x00)
@case vsetvl_avl_eq
vsetvl x{temp}, x{rs1}, x{rs2}
@check_vset
@let cp cp_vsetvl_i_avl_lt_2x_vlmax
# {cp}
vsetvli x{rs1}, x0, e8, m2, tu, mu  # VLMAX
addi x{rs1}, x{rs1}, 1  # VLMAX+1 (between VLMAX and 2*VLMAX)
@case vsetvli_avl_lt2x
vsetvli x{temp}, x{rs1}, e8, m2, tu, mu
@check_vset
vsetvli x{rs1}, x0, e8, m2, tu, mu
addi x{rs1}, x{rs1}, 1
LI(x{rs2}, 0x01)  # SEW=8, LMUL=2
@case vsetvl_avl_lt2x
vsetvl x{temp}, x{rs1}, x{rs2}
@check_vset
@let cp cp_vsetvl_i_avl_eq_2x_vlmax
# {cp}
vsetvli x{rs1}, x0, e8, m2, tu, mu
slli x{rs1}, x{rs1}, 1  # 2*VLMAX
@case vsetvli_avl_eq2x
vsetvli x{temp}, x{rs1}, e8, m2, tu, mu
@check_vset
vsetvli x{rs1}, x0, e8, m2, tu, mu
slli x{rs1}, x{rs1}, 1
LI(x{rs2}, 0x01)
@case vsetvl_avl_eq2x
vsetvl x{temp}, x{rs1}, x{rs2}
@check_vset
@let cp cp_vsetvl_i_avl_gt_2x_vlmax
# {cp}
vsetvli x{rs1}, x0, e8, m2, tu, mu
slli x{rs1}, x{rs1}, 1
addi x{rs1}, x{rs1}, 1  # 2*VLMAX+1
@case vsetvli_avl_gt2x
vsetvli x{temp}, x{rs1}, e8, m2, tu, mu
@check_vset
vsetvli x{rs1}, x0, e8, m2, tu, mu
slli x{rs1}, x{rs1}, 1
addi x{rs1}, x{rs1}, 1
LI(x{rs2}, 0x01)
@case vsetvl_avl_gt2x
vsetvl x{temp}, x{rs1}, x{rs2}
@check_vset
@free rs1 rs2 check
@chunk vset
@section cp_vsetivli_avl_edges: vsetivli imm5 across [0..31] for each supported sew, lmul=1
@set_vs 3
@regs check
@for sew 0..3
@let e {sew:e8|e16|e32|e64}
@for imm 0..31
@case vsetivli_imm{imm}_{e}
vsetivli x{temp}, {imm}, {e}, m1, tu, mu
@check_vset
@end
@end
@case vsetivli_imm0_e64_after
vsetivli x{temp}, 0, e64, m1, tu, mu
@check_vset
@free check
@regs walk check
@for sew 0..3
@let e {sew:e8|e16|e32|e64}
@for lmul 0 1 2 3 5 6 7
@let m {lmul:m1|m2|m4|m8||mf8|mf4|mf2}
@chunk vl_walk
@if e e8
@if m m1
@header cp_vl_walking1s_sew_lmul: csrrw vl walking-1s after vsetivli for each (sew, lmul)
@end
@end
# {e}, {m}
@set_vs 3
LI(x{walk}, 1)
@for i 0..63
@if i 32
#if __riscv_xlen == 64
@end
vsetivli x{temp}, 1, {e}, {m}, tu, mu
@case vl_walk_{e}_{m}_b{i}
csrw vl, x{walk}  # bit {i}
@read vl check
slli x{walk}, x{walk}, 1
@end
#endif
@end
@end
@free walk check
@free temp
)");
}

void ZicsrF(Test& t) {
  Script s{t, {{"cg", "ZicsrF_cg"}}};
  s["pointer"] = Str(t.x.data);
  s(R"(
@chunk
@section cp_fcsr_access: All types of accesses to all fcsrs
@for csr fcsr fflags frm
@access {csr}
@end
@section cp_fcsr_walk: Walking ones in each fp CSR
@for csr fcsr fflags frm
@walk {csr}
@end
@regs r1
@section cp_fcsr_frm_write: Writing to fcsr.FRM and reading back frm
@for i 0..7
@let field i<<5

# Testcase: write {i:b3} to fcsr.FRM
LI(x{r1}, {field})           # write value {field}
@case b_{i}_fcsr
@write fcsr r1
@case b_{i}_frm
@read frm r1
@end
@section cp_fcsr_fflags_write: Writing to fcsr.FFLAGS and reading back fflags
@for i 0..31

# Testcase: write {i:b5} to fcsr.FFLAGS
LI(x{r1}, {i})           # write value {i}
@case b_{i}_fcsr
@write fcsr r1
@case b_{i}_fflags
@read fflags r1
@end
@section cp_frm_write: Writing to frm and reading back fcsr
@for i 0..7

# Testcase: write {i:b3} to frm
LI(x{r1}, {i})           # write value {i}
@case b_{i}_frm
@write frm r1
@case b_{i}_fcsr
@read fcsr r1
@end
@section cp_fflags_write: Writing to fflags and reading back fcsr
@for i 0..31

# Testcase: write {i:b5} to fflags
LI(x{r1}, {i})           # write value {i}
@case b_{i}_fflags
@write fflags r1
@case b_{i}_fcsr
@read fcsr r1
@end
@section cp_fcsr_swap: csrrw/csrrs/csrrc with rd != x0 on fcsr, frm and fflags return the old value:
@ fcsr in bits 7:0, frm in bits 2:0, fflags in bits 4:0, zeros above.
@ fcsr is then read back to check the write.
@regs r2 r3
@for csr fcsr frm fflags
@for op 0..2
@let prior {op:0xb5|0x6a|0xff}
@let value {op:0xf4a|0x125|0x1d6}
@let op {op:csrrw|csrrs|csrrc}

# Testcase: {op} on {csr} with fcsr = {prior} returns the old {csr}
LI(x{r1}, {prior})           # prior fcsr value
csrw fcsr, x{r1}
LI(x{r2}, {value})           # {op} source value
@case {op}_{csr}
{op} x{r3}, {csr}, x{r2}    # old {csr} -> x{r3}
@check r3
@case {op}_{csr}_fcsr
@read fcsr r3
@end
@end
@free r1 r2 r3
@def set_flag flag op a b comment

csrwi fflags, 0 # reset flags
@case {op} | cp_fflags_set_m_{flag}
{op} f7, f{a}, f{b}           # {comment}
@checkf 7
@end
@# Tests of the underflow flag: f10, f11 and f12 are the operands.
@def tininess op registers
@for rm rne rtz rdn rup rmm

csrwi fflags, 0 # reset flags
@case {rm}
{op} f13, {registers}, {rm}
@checkf 13
@end
@end
@regs r1
@section cp_fflags_set_m_NV/DZ/OF/UF/NX: Set each flag with different operations
csrw fcsr, zero    # clear all flags and rounding mode before starting
@loadf 10 32 0x0 0.0
@loadf 11 32 0x3f800000 1.0
@loadf 12 32 0x40400000 3.0
@loadf 13 32 0x7f800000 inf
@loadf 14 32 0x800000 tiny
@loadf 15 32 0x7f7fffff max
@set_flag NV fsub.s 13 13 inf - inf sets invalid flag
@set_flag DZ fdiv.s 11 10 1 / 0  sets divide by zero
@set_flag OF fadd.s 15 15 big + big sets overflow flag
@set_flag UF fmul.s 14 14 tiny * tiny sets underflow flag
@set_flag NX fdiv.s 11 12 1 / 3 sets inexact flag
@section cp_underflow_after_rounding_*: Check underflow flag is determined after rounding.
@ Each operand set is run under all five static rounding modes. Depending on the mode, the result
@ is tiny before rounding but not after (UF = 0), or tiny after rounding even when the delivered
@ result is +/-2^emin (UF = 1).
@let cp cp_underflow_after_rounding_fma_s

@loadf 10 32 1057029119 a
@loadf 11 32 2147483649 b
@loadf 12 32 2155872255 c
@tininess fmadd.s f10, f11, f12
@let cp cp_underflow_after_rounding_fmul_s

@loadf 10 32 8388609 a
@loadf 11 32 1065353214 b
@tininess fmul.s f10, f11

#ifdef D_SUPPORTED
@let cp cp_underflow_after_rounding_fma_d

@loadf 10 64 9236882835732692735 a
@loadf 11 64 4503599627370494 b
@loadf 12 64 4503599627370496 c
@tininess fmadd.d f10, f11, f12
@let cp cp_underflow_after_rounding_fmul_d

@loadf 10 64 4503599627370497 a
@loadf 11 64 13830554455654793214 b
@tininess fmul.d f10, f11
@let cp cp_underflow_after_rounding_fcvt_s_d

@loadf 10 64 13263100902605979391 a
@tininess fcvt.s.d f10
#else
  # increment data pointer to skip over these tests
addi x{pointer}, x{pointer}, 48
#endif

#ifdef ZFH_SUPPORTED
@let cp cp_underflow_after_rounding_fma_h

@loadf 10 16 3015 a
@loadf 11 16 1023 b
@loadf 12 16 33792 c
@tininess fmadd.h f10, f11, f12
@let cp cp_underflow_after_rounding_fmul_h

@loadf 10 16 1025 a
@loadf 11 16 15358 b
@tininess fmul.h f10, f11
#else
  # increment data pointer to skip over these tests
addi x{pointer}, x{pointer}, 40
#endif

#if defined(ZFHMIN_SUPPORTED) || defined(ZFH_SUPPORTED)
@let cp cp_underflow_after_rounding_fcvt_h_s

@loadf 10 32 947908608 a
@tininess fcvt.h.s f10
#else
  # increment data pointer to skip over these tests
addi x{pointer}, x{pointer}, 8
#endif
@free r1
@section cp_frm_reserved_static_rm: Set frm to each reserved value (5-7) and execute fadd.s with each static rounding mode.
@ Only dynamic rounding depends on frm, so none of these trap.
@ 1.0 + 2^-24 is an exact tie, so each rounding mode gives its own result.
@loadf 10 32 0x3f800000 1.0
@loadf 11 32 0x33800000 2^-24
@for frm 5 6 7
csrwi frm, {frm}        # reserved rounding mode
@for rm rne rtz rdn rup rmm

csrwi fflags, 0 # reset flags
@case frm{frm}_{rm}
fadd.s f7, f10, f11, {rm}
@checkf 7
@end
@end
csrwi frm, 0        # back to a legal rounding mode
)");
}
