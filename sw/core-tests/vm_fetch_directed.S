// Instruction-fetch translation and precise fetch faults (#53 review:
// the FPGA_TIMING fetch page register holds the last OK translated
// fetch page and its context). Every fetch fault is checked for
// scause, stval and sepc, and for the instructions around it
// executing exactly once or not at all:
//  1:  sret to U at an address on the S page sret itself runs from:
//      the U fetch faults (12) at once.
//  2:  U code on a U page runs; S jumping to a U page faults even
//      with SUM set.
//  3-4: a 32-bit instruction straddling into an unmapped page and
//      into a readable but non-executable page: sepc = instruction,
//      stval = second page, the two RVC ops before it ran once.
//  5:  X taken away from a page (PTE + SFENCE.VMA) after running it.
//  6:  code that takes X away from its own page: the instruction
//      after its SFENCE.VMA faults.
//  7:  a taken jump/branch at the end of a page whose next page is
//      unmapped: no fault (the speculative fetch is squashed).
//  8:  running off the end of an X page into an unmapped page.
//  9:  one VA mapped to different code in ASID 1 and 2: csrw satp
//      (no SFENCE) then a call runs the new space's code.
//  10: fetch from an A=0 page sets A.
//  11-13: the last word of a page changes the translation context, so
//      the next instruction is at the very address IF has already
//      fetched ahead (#231). A divide of every length before it moves
//      that fetch: its walk is running, has faulted, or its result
//      waits in ID. What it found must not count any more.
//  11: sret to the U page right behind the S page.
//  12: csrw satp; the next page is mapped only in the new space:
//      another ASID, the same ASID with another root, Bare.
//  13: csrw satp; the next page holds other code in the new space.
//  14-15: the same in M mode with a PMP write as the last word of a
//      cache line.
//  14: csrw pmpcfg0 locks an entry without X over the next word: it
//      must fault (1), also if it was fetched before.
//  15: csrw pmpaddr7 moves an entry that lets M through in front of
//      such a lock: no fault.
// t0 = test number; exit store 0 = pass.
    .option norvc
    .text
    .globl _start

.equ EXIT,     0x10000000
.equ ROOT_A,   0x100000
.equ L1_A,     0x101000
.equ L0_A,     0x102000
.equ ROOT_B,   0x103000
.equ L1_B,     0x104000
.equ L0_B,     0x105000
.equ ROOT_C,   0x106000
.equ L1_C,     0x107000
.equ L0_C,     0x108000
.equ FP_S,     0x200000         // pg_s       S, R X
.equ FP_U,     0x201000         // pg_u       U, R X
.equ FP_STR,   0x202000         // pg_str     next page unmapped
.equ FP_STR2,  0x204000         // pg_str2    next page R only
.equ FP_Q,     0x206000         // pg_q       X removed in test 5
.equ FP_Q2,    0x207000         // pg_q2      removes its own X
.equ FP_SPEC,  0x208000         // pg_spec    next page unmapped
.equ FP_SPEC2, 0x20A000         // pg_spec2   next page unmapped
.equ FP_RUN,   0x20C000         // pg_run     next page unmapped
.equ VA_CODE,  0x20E000         // A: code_v1, B: code_v2
.equ FP_A0,    0x20F000         // pg_a0      A=0
.equ FP_SRET,  0x210000         // pg_sret    next page pg_u
.equ FP_SW,    0x212000         // pg_sw      next page A: code_v1, B: code_v2
.equ SUM,      (1 << 18)

// PTE for the page at a label.
.macro PTEL tbl, idx, label, flags
    la t1, \label
    srli t1, t1, 2
    ori t1, t1, \flags
    li t2, \tbl + \idx * 8
    sd t1, 0(t2)
.endm
.macro PTEW tbl, idx, pa, flags
    li t1, \pa
    srli t1, t1, 2
    ori t1, t1, \flags
    li t2, \tbl + \idx * 8
    sd t1, 0(t2)
.endm
// Last S trap must be (cause, tval, epc), both given as constants.
.macro CHK_S cause, tval, epc
    la t1, s_cause
    ld t2, 0(t1)
    li t3, \cause
    bne t2, t3, fail_s
    ld t2, 8(t1)
    li t3, \tval
    bne t2, t3, fail_s
    ld t2, 16(t1)
    li t3, \epc
    bne t2, t3, fail_s
.endm
// Write t2 to a PMP CSR in the last word of a cache line, behind a
// divide of \div by 1. 5: is the word behind it.
.macro PMP_WRITE csr, div
    li a6, \div
    li a7, 1
    j 4f
    .balign 64
    .skip 56, 0
4:  divu a5, a6, a7
    csrw \csr, t2
5:
.endm
// PMP entry n = locked, readable, not executable, 8 bytes at 5:.
.macro PMP_DENY n, div
    la t1, 5f
    srli t1, t1, 2
    csrw pmpaddr\n, t1
    csrr t2, pmpcfg0
    li t1, 0x99 << (8 * \n)
    or t2, t2, t1
    la s8, 6f
    PMP_WRITE pmpcfg0, \div
    j fail
    nop
6:  li t1, 1
    bne s6, t1, fail
    la t1, 5b
    bne s7, t1, fail
.endm
// Entry n as above, then entry 7 (no rights, not locked) over it.
.macro PMP_ALLOW n, div
    csrw pmpaddr7, x0
    la t2, 5f
    srli t2, t2, 2
    csrw pmpaddr\n, t2
    li t1, 0x99 << (8 * (\n - 8))
    csrs pmpcfg2, t1
    PMP_WRITE pmpaddr7, \div
    nop
    nop
.endm
.macro RESUME label
    la t1, \label
    la t2, s_resume
    sd t1, 0(t2)
.endm

_start:
    la sp, main_stack_top
    la t1, trap_stack_top
    addi t1, t1, -64
    csrw mscratch, t1
    la t1, s_trap_stack_top
    addi t1, t1, -64
    csrw sscratch, t1
    la t1, handler_m
    csrw mtvec, t1
    la t1, handler_s
    csrw stvec, t1
    li t1, -1
    csrw pmpaddr15, t1
    li t1, 0x1f
    slli t1, t1, 56
    csrw pmpcfg2, t1
    li t1, ROOT_A
    li t2, ROOT_A + 0x9000
1:  sd x0, 0(t1)
    addi t1, t1, 8
    blt t1, t2, 1b
    // Flags: V1 R2 W4 X8 U16 G32 A64 D128.
    PTEW ROOT_A, 0, L1_A, 0x01
    PTEW L1_A, 0, 0x000000, 0xCF
    PTEW L1_A, 1, L0_A, 0x01
    PTEW ROOT_B, 0, L1_B, 0x01
    PTEW L1_B, 0, 0x000000, 0xCF
    PTEW L1_B, 1, L0_B, 0x01
    PTEL L0_A, 0, pg_s, 0x4B
    PTEL L0_A, 1, pg_u, 0x5B
    PTEL L0_A, 2, pg_str, 0x4B
    PTEL L0_A, 4, pg_str2, 0x4B
    PTEL L0_A, 5, pg_str2_next, 0x43
    PTEL L0_A, 6, pg_q, 0x4B
    PTEL L0_A, 7, pg_q2, 0x4B
    PTEL L0_A, 8, pg_spec, 0x4B
    PTEL L0_A, 10, pg_spec2, 0x4B
    PTEL L0_A, 12, pg_run, 0x4B
    PTEL L0_A, 14, code_v1, 0x4B
    PTEL L0_A, 15, pg_a0, 0x0B
    PTEL L0_B, 14, code_v2, 0x4B
    PTEL L0_A, 16, pg_sret, 0x4B
    PTEL L0_A, 17, pg_u, 0x5B
    PTEL L0_A, 18, pg_sw, 0x4B
    PTEL L0_A, 19, code_v1, 0x4B
    PTEL L0_B, 18, pg_sw, 0x4B
    PTEL L0_B, 19, code_v2, 0x4B
    // Space C: VA = PA below 2 MB, but the page behind pg_sw is missing.
    PTEW ROOT_C, 0, L1_C, 0x01
    PTEW L1_C, 0, L0_C, 0x01
    li t1, 0xCF
    li t2, L0_C
    li t3, L0_C + 0x1000
1:  sd t1, 0(t2)
    addi t1, t1, 0x400
    addi t2, t2, 8
    bne t2, t3, 1b
    la t1, pg_sw_next
    srli t1, t1, 9
    li t2, L0_C
    add t2, t2, t1
    sd x0, 0(t2)
    la t1, s_log
    la t2, s_log_ptr
    sd t1, 0(t2)
    li t1, 0xB100
    csrw medeleg, t1
    li t1, 8
    slli t1, t1, 60
    li t2, 1
    slli t2, t2, 44
    or t1, t1, t2
    ori t1, t1, ROOT_A >> 12
    la t2, satp_a
    sd t1, 0(t2)
    li t1, 8
    slli t1, t1, 60
    li t2, 2
    slli t2, t2, 44
    or t1, t1, t2
    ori t1, t1, ROOT_B >> 12
    la t2, satp_b
    sd t1, 0(t2)
    li t1, (8 << 60) | (3 << 44) | (ROOT_C >> 12)
    la t2, satp_c
    sd t1, 0(t2)
    li t1, (8 << 60) | (3 << 44) | (ROOT_A >> 12)
    sd t1, 8(t2)
    la t2, satp_a
    ld t1, 0(t2)
    csrw satp, t1
    sfence.vma
    la t1, s_main
    csrw mepc, t1
    li t1, (3 << 11)
    csrc mstatus, t1
    li t1, (1 << 11)
    csrs mstatus, t1
    mret

// ---- S-mode body ------------------------------------------------
s_main:
    la sp, main_stack_top
    // 1: sret to U on the S page sret runs from.
    li t0, 1
    li s3, 0
    li a1, FP_S
    jalr ra, a1, 0              // plain call into the page (ret)
    RESUME after1
    li a1, FP_S + 16
    csrw sepc, a1
    li a1, (1 << 8)
    csrc sstatus, a1            // SPP = U
    li a1, FP_S + 8
    jalr x0, a1, 0              // sret on FP_S -> U at FP_S + 16
    j fail_s
after1:
    CHK_S 12, FP_S + 16, FP_S + 16
    bnez s3, fail_s

    // 2: U code on the U page; S on the U page faults (SUM set).
    li t0, 2
    RESUME after2u
    li a1, FP_U
    csrw sepc, a1
    li a1, (1 << 8)
    csrc sstatus, a1
    sret
    j fail_s
after2u:
    li a1, 1
    bne s3, a1, fail_s
    la t1, s_cause
    ld t2, 0(t1)
    li t3, 8
    bne t2, t3, fail_s
    RESUME after2s
    li a1, SUM
    csrs sstatus, a1
    li a1, FP_U
    jalr ra, a1, 0
    j fail_s
after2s:
    li a1, SUM
    csrc sstatus, a1
    CHK_S 12, FP_U, FP_U
    li a1, 1
    bne s3, a1, fail_s

    // 3: straddle into an unmapped page.
    li t0, 3
    li s3, 0
    RESUME after3
    li a1, FP_STR + 0xFFA
    jalr ra, a1, 0
    j fail_s
after3:
    CHK_S 12, FP_STR + 0x1000, FP_STR + 0xFFE
    li a1, 2
    bne s3, a1, fail_s

    // 4: straddle into a readable, non-executable page.
    li t0, 4
    li s3, 0
    RESUME after4
    li a1, FP_STR2 + 0xFFA
    jalr ra, a1, 0
    j fail_s
after4:
    CHK_S 12, FP_STR2 + 0x1000, FP_STR2 + 0xFFE
    li a1, 2
    bne s3, a1, fail_s

    // 5: run a page, take its X away, run it again.
    li t0, 5
    li s3, 0
    li a1, FP_Q
    jalr ra, a1, 0
    li a1, 1
    bne s3, a1, fail_s
    la a2, pg_q
    srli a2, a2, 2
    ori a2, a2, 0x43
    li a1, L0_A + 6 * 8
    sd a2, 0(a1)
    sfence.vma
    RESUME after5
    li a1, FP_Q
    jalr ra, a1, 0
    j fail_s
after5:
    CHK_S 12, FP_Q, FP_Q
    li a1, 1
    bne s3, a1, fail_s

    // 6: a page that takes its own X away.
    li t0, 6
    li s3, 0
    la a2, pg_q2
    srli a2, a2, 2
    ori a2, a2, 0x43
    li a1, L0_A + 7 * 8
    RESUME after6
    li a3, FP_Q2
    jalr ra, a3, 0
    j fail_s
after6:
    CHK_S 12, FP_Q2 + 8, FP_Q2 + 8
    bnez s3, fail_s

    // 7: taken jump / branch at a page end before an unmapped page.
    li t0, 7
    la t1, s_count
    ld s9, 0(t1)
    li s3, 0
    li a1, FP_SPEC + 0xFF8
    jalr ra, a1, 0
    li a1, 0x11
    bne s3, a1, fail_s
    li s3, 0
    li a1, FP_SPEC2 + 0xFF8
    jalr ra, a1, 0
    li a1, 0x11
    bne s3, a1, fail_s
    la t1, s_count
    ld t2, 0(t1)
    bne t2, s9, fail_s

    // 8: run off the end of an X page.
    li t0, 8
    li s3, 0
    RESUME after8
    li a1, FP_RUN + 0xFF8
    jalr ra, a1, 0
    j fail_s
after8:
    CHK_S 12, FP_RUN + 0x1000, FP_RUN + 0x1000
    li a1, 2
    bne s3, a1, fail_s

    // 9: one VA, two address spaces.
    li t0, 9
    la t1, satp_a
    ld s4, 0(t1)
    la t1, satp_b
    ld s5, 0(t1)
    li a1, VA_CODE
    li a0, 0
    jalr ra, a1, 0
    li a2, 1
    bne a0, a2, fail_s
    csrw satp, s5
    jalr ra, a1, 0
    li a2, 2
    bne a0, a2, fail_s
    csrw satp, s4
    jalr ra, a1, 0
    li a2, 1
    bne a0, a2, fail_s
    csrw satp, s5
    jalr ra, a1, 0
    csrw satp, s4
    li a2, 2
    bne a0, a2, fail_s

    // 10: fetch from an A=0 page.
    li t0, 10
    li s3, 0
    li a1, FP_A0
    jalr ra, a1, 0
    li a1, 1
    bne s3, a1, fail_s
    li a1, L0_A + 15 * 8
    ld a2, 0(a1)
    andi a2, a2, 0x40
    beqz a2, fail_s

    // 11: sret at the end of an S page to the U page behind it.
    li t0, 11
    li a7, 1
    li a6, 0                    // dividend 0, 1, 4, 16, ...: 1 to 34 cycles
1:  li s3, 0
    RESUME after11
    li a1, FP_SRET + 0x1000
    csrw sepc, a1
    li a1, (1 << 8)
    csrc sstatus, a1            // SPP = U
    sfence.vma
    li a1, FP_SRET + 0xFF8
    jalr x0, a1, 0
after11:
    CHK_S 8, 0, FP_SRET + 0x1004
    li a1, 1
    bne s3, a1, fail_s
    slli a1, a6, 2
    seqz a2, a6
    or a2, a1, a2
    sltu a1, a6, a2             // until the 1 is shifted out
    mv a6, a2
    bnez a1, 1b

    // 12: csrw satp at the end of a page; the next page is missing in
    // the old space (C). New: B, C's ASID with A's root, Bare.
    li t0, 12
    la t1, s_count
    ld s9, 0(t1)
    la t1, satp_a
    ld s4, 0(t1)
    ld s6, satp_c
    ld s5, satp_b
    li s7, 0
1:  li a6, 0
2:  li s3, 0
    csrw satp, s6
    sfence.vma
    la a1, pg_sw + 0xFF8
    jalr ra, a1, 0
    li a1, 1
    bne s3, a1, fail_s
    slli a1, a6, 2
    seqz a2, a6
    or a2, a1, a2
    sltu a1, a6, a2
    mv a6, a2
    bnez a1, 2b
    ld s5, satp_c + 8
    addi s7, s7, 1
    li a1, 1
    beq s7, a1, 1b
    li s5, 0
    li a1, 2
    beq s7, a1, 1b
    la t1, s_count              // and no trap was taken
    ld t2, 0(t1)
    bne t2, s9, fail_s

    // 13: the next page is mapped in both spaces, to different code.
    li t0, 13
    ld s5, satp_b
    li a6, 0
1:  li a0, 0
    li a1, FP_SW + 0xFF8
    jalr ra, a1, 0
    csrw satp, s4
    li a1, 2
    bne a0, a1, fail_s
    slli a1, a6, 2
    seqz a2, a6
    or a2, a1, a2
    sltu a1, a6, a2
    mv a6, a2
    bnez a1, 1b
    la t1, s_count
    ld t2, 0(t1)
    bne t2, s9, fail_s

    la a1, m_main
    la a2, resume_addr
    sd a1, 0(a2)
    ecall
    j fail_s

// ---- M-mode body ------------------------------------------------
m_main:
    la t1, handler_pmp
    csrw mtvec, t1
    // 14: X taken away from the next word.
    li t0, 14
    PMP_DENY 0, 0
    PMP_DENY 1, 1
    PMP_DENY 2, 0xF
    PMP_DENY 3, 0xFF
    PMP_DENY 4, 0xFFFF
    PMP_DENY 5, 0xFFFFFFFF
    PMP_DENY 6, 0x7FFFFFFFFFFFFFFF

    // 15: X given to the next word.
    li t0, 15
    la s8, fail
    li t1, 0x18 << 56
    csrs pmpcfg0, t1
    PMP_ALLOW 8, 0
    PMP_ALLOW 9, 1
    PMP_ALLOW 10, 0xF
    PMP_ALLOW 11, 0xFF
    PMP_ALLOW 12, 0xFFFF
    PMP_ALLOW 13, 0xFFFFFFFF
    PMP_ALLOW 14, 0x7FFFFFFFFFFFFFFF

pass:
    li t1, EXIT
    sd x0, 0(t1)
1:  j 1b
fail_s:
    mv s11, t0
    la a1, m_fail
    la a2, resume_addr
    sd a1, 0(a2)
    ecall
1:  j 1b
m_fail:
    mv t0, s11
fail:
    li t1, EXIT
    sd t0, 0(t1)
1:  j 1b

handler_m:
    csrrw sp, mscratch, sp
    sd t1, 0(sp)
    sd t2, 8(sp)
    la t2, resume_addr
    ld t1, 0(t2)
    beqz t1, 1f
    sd x0, 0(t2)
    csrw mepc, t1
    li t1, (3 << 11)
    csrs mstatus, t1
    j 2f
1:  la t1, m_info             // unexpected M trap: record, fail 99
    csrr t2, mcause
    sd t2, 0(t1)
    csrr t2, mepc
    sd t2, 8(t1)
    csrr t2, mtval
    sd t2, 16(t1)
    sd t0, 24(t1)
    li t1, EXIT
    li t2, 99
    sd t2, 0(t1)
2:  ld t1, 0(sp)
    ld t2, 8(sp)
    csrrw sp, mscratch, sp
    mret

// Tests 14 and 15: go on at s8.
handler_pmp:
    csrr s6, mcause
    csrr s7, mepc
    jr s8

// S: log and count; resume in S at s_resume if set, else skip.
handler_s:
    csrrw sp, sscratch, sp
    sd t1, 0(sp)
    sd t2, 8(sp)
    sd t3, 16(sp)
    la t1, s_cause
    csrr t2, scause
    sd t2, 0(t1)
    csrr t3, stval
    sd t3, 8(t1)
    csrr t3, sepc
    sd t3, 16(t1)
    la t1, s_log_ptr
    ld t3, 0(t1)
    sd t2, 0(t3)
    csrr t2, stval
    sd t2, 8(t3)
    csrr t2, sepc
    sd t2, 16(t3)
    addi t3, t3, 24
    sd t3, 0(t1)
    la t1, s_count
    ld t2, 0(t1)
    addi t2, t2, 1
    sd t2, 0(t1)
    la t2, s_resume
    ld t1, 0(t2)
    beqz t1, 1f
    sd x0, 0(t2)
    csrw sepc, t1
    li t1, (1 << 8)             // back to S
    csrs sstatus, t1
    j 2f
1:  csrr t1, sepc
    addi t1, t1, 4
    csrw sepc, t1
2:  ld t1, 0(sp)
    ld t2, 8(sp)
    ld t3, 16(sp)
    csrrw sp, sscratch, sp
    sret

// ---- Code pages (reached through their VA aliases) ---------------
    .balign 4096
pg_s:
    ret                         // +0
    nop
    sret                        // +8
    nop
    addi s3, s3, 1              // +16 (U target: must fault)
    ret
    .balign 4096
pg_u:
    addi s3, s3, 1
    ecall
1:  j 1b
    .balign 4096
pg_str:
    .skip 0xFFA, 0
    .option push
    .option rvc
    c.addi s3, 1                // +0xFFA
    c.addi s3, 1                // +0xFFC
    .option pop
    addi s3, s3, 0x10           // +0xFFE: straddles into +0x1000
    ret
    .balign 4096
    .skip 4096                  // (PA after pg_str: never mapped)
pg_str2:
    .skip 0xFFA, 0
    .option push
    .option rvc
    c.addi s3, 1
    c.addi s3, 1
    .option pop
    addi s3, s3, 0x10
    ret
    .balign 4096
pg_str2_next = pg_str2 + 0x1000
    .skip 0x1000 - 0            // pg_str2_next body (R only)
pg_q:
    addi s3, s3, 1
    ret
    .balign 4096
pg_q2:
    sd a2, 0(a1)                // +0: own PTE, X cleared
    sfence.vma                  // +4
    addi s3, s3, 1              // +8: must fault
    ret
    .balign 4096
pg_spec:
    addi s3, s3, 0x10           // +0 (jump target)
    ret
    .skip 0xFF8 - 8, 0
    addi s3, s3, 1              // +0xFF8
    j pg_spec                   // +0xFFC: next page unmapped
    .balign 4096
    .skip 4096
pg_spec2:
    addi s3, s3, 0x10
    ret
    .skip 0xFF8 - 8, 0
    addi s3, s3, 1
    beq x0, x0, pg_spec2
    .balign 4096
    .skip 4096
pg_run:
    .skip 0xFF8, 0
    addi s3, s3, 1              // +0xFF8
    addi s3, s3, 1              // +0xFFC, then +0x1000 unmapped
    .balign 4096
    .skip 4096
code_v1:
    li a0, 1
    ret
    .balign 4096
code_v2:
    li a0, 2
    ret
    .balign 4096
pg_a0:
    addi s3, s3, 1
    ret
    .balign 4096
pg_sret:
    .skip 0xFF8, 0
    divu a5, a6, a7             // +0xFF8
    sret                        // +0xFFC, then +0x1000 = pg_u
pg_sw:
    .skip 0xFF8, 0
    divu a5, a6, a7             // +0xFF8
    csrw satp, s5               // +0xFFC
pg_sw_next:
    sfence.vma
    addi s3, s3, 1
    csrw satp, s4
    ret
    .balign 4096

    .data
    .align 3
satp_a:      .quad 0
satp_b:      .quad 0
satp_c:      .quad 0, 0          // root C, root A
s_cause:     .quad 0, 0, 0
resume_addr: .quad 0
m_info:      .quad 0, 0, 0, 0
s_resume:    .quad 0
s_count:     .quad 0
s_log_ptr:   .quad 0
    .align 6
s_log:       .skip 24 * 64
    .align 4
main_stack:  .skip 2048
main_stack_top:
trap_stack:  .skip 1024
trap_stack_top:
s_trap_stack: .skip 1024
s_trap_stack_top:
