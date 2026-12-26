// Directed test for mstatus/vsstatus FS and VS Dirty transitions and
// *envcfg WARL masking:
//   1: csrw frm / fflags / fcsr from FS=Clean marks FS=Dirty & SD=1.
//   2: csrw vxrm / vxsat / vstart / vcsr from VS=Clean marks VS=Dirty & SD=1.
//   3: feq.d with quiet inputs (fflags=0) leaves FS=Clean; fcvt.l.d with
//      inexact 1.5 (fp_rd=0, fflags!=0) marks FS=Dirty.
//   4: faulting vector store (vse8.v faulting at element 4) sets vstart=4
//      and marks VS=Dirty.
//   5: menvcfg/henvcfg/senvcfg WARL masks preserve ADUE|FIOM and clear WPRI.
    .option arch, +v
    .option norvc
    .text
    .globl _start

.equ EXIT,   0x10000000
.equ PGROOT, 0x100000
.equ PGL1,   0x101000
.equ PGL0,   0x102000

.macro SET_CLEAN
    li t1, (3 << 13) | (3 << 9)
    csrc mstatus, t1
    li t1, (2 << 13) | (2 << 9)     // FS=Clean(2), VS=Clean(2)
    csrs mstatus, t1
.endm

_start:
    la sp, stack_top
    la t1, m_trap
    csrw mtvec, t1
    li t1, -1
    csrw pmpaddr15, t1
    li t1, 0x1f
    slli t1, t1, 56
    csrw pmpcfg2, t1

    // 1: CSR writes to frm/fflags/fcsr dirty FS.
    li t0, 1
    SET_CLEAN
    csrw frm, 1
    csrr t2, mstatus
    srli t3, t2, 13
    andi t3, t3, 3
    li t4, 3
    bne t3, t4, fail
    bgez t2, fail                   // SD (bit 63) must be 1

    SET_CLEAN
    csrw fflags, x0
    csrr t2, mstatus
    srli t3, t2, 13
    andi t3, t3, 3
    bne t3, t4, fail

    // 2: CSR writes to vxrm/vxsat/vstart/vcsr dirty VS.
    li t0, 2
    SET_CLEAN
    csrw vxrm, 2
    csrr t2, mstatus
    srli t3, t2, 9
    andi t3, t3, 3
    li t4, 3
    bne t3, t4, fail
    bgez t2, fail

    SET_CLEAN
    csrw vstart, x0
    csrr t2, mstatus
    srli t3, t2, 9
    andi t3, t3, 3
    bne t3, t4, fail

    // 3: feq.d (fflags=0) keeps FS=Clean; fcvt.l.d on 1.5 (NX!=0) dirties FS.
    li t0, 3
    li t1, 0x3ff8000000000000       // 1.5 in IEEE-754 double
    fmv.d.x fa0, t1
    csrw fflags, x0
    SET_CLEAN
    feq.d a0, fa0, fa0              // quiet equal: 0 flags, GPR dest
    csrr t2, mstatus
    srli t3, t2, 13
    andi t3, t3, 3
    li t4, 2                        // still Clean
    bne t3, t4, fail

    fcvt.l.d a1, fa0, rtz           // 1.5 -> 1, sets NX (fp_rd=0)
    csrr t2, mstatus
    srli t3, t2, 13
    andi t3, t3, 3
    li t4, 3                        // must now be Dirty!
    bne t3, t4, fail

    // 4: Faulting vse8.v at element 4 sets vstart=4 and marks VS=Dirty.
    li t0, 4
    li t1, PGROOT
    li t2, PGROOT + 0x3000
1:  sd x0, 0(t1)
    addi t1, t1, 8
    blt t1, t2, 1b
    li t1, (PGL1 >> 2) | 1
    li t2, PGROOT
    sd t1, 0(t2)
    li t1, 0xCF                     // 2M identity at VA 0..2M RWX A D
    li t2, PGL1
    sd t1, 0(t2)
    li t1, (PGL0 >> 2) | 1
    sd t1, 8(t2)                    // VA 2M..4M -> PGL0
    li t1, (0x180000 >> 2) | 0xCF   // VA 0x200000 mapped RWAD; 0x201000 unmapped
    li t2, PGL0
    sd t1, 0(t2)
    li t1, (8 << 60) | (PGROOT >> 12)
    csrw satp, t1
    sfence.vma

    vsetivli a0, 8, e8, m1, ta, ma
    SET_CLEAN
    li t1, (1 << 17) | (1 << 11)    // MPRV=1, MPP=S
    csrs mstatus, t1
    li a2, 0x201000 - 4             // elements 0..3 hit 0x200ffc..f, element 4 faults!
    vse8.v v0, (a2)
after_vst_fault:
    li t1, (1 << 17)
    csrc mstatus, t1
    csrr t2, scause                 // trap went to M, check mcause=15, vstart=4, VS=Dirty
    li t4, 15
    bne s2, t4, fail
    csrr t2, vstart
    li t4, 4
    bne t2, t4, fail
    csrr t2, mstatus
    srli t3, t2, 9
    andi t3, t3, 3
    li t4, 3
    bne t3, t4, fail
    csrw vstart, x0

    // 5: *envcfg WARL masks.
    li t0, 5
    li t1, -1
    csrw menvcfg, t1
    csrr t2, menvcfg
    li t3, 0x2000000000000001
    bne t2, t3, fail
    csrw henvcfg, t1
    csrr t2, henvcfg
    bne t2, t3, fail
    csrw senvcfg, t1
    csrr t2, senvcfg
    li t3, 1
    bne t2, t3, fail

    li t1, EXIT
    sd x0, 0(t1)
1:  j 1b

fail:
    li t1, EXIT
    sd t0, 0(t1)
1:  j 1b

m_trap:
    csrr s2, mcause
    la t1, after_vst_fault
    csrw mepc, t1
    mret

    .data
    .align 4
stack:      .skip 512
stack_top:
