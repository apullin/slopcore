// An interrupt in the middle of many branches. It takes the place of the
// branch that waits in ID. That one keeps its number in the direction
// predictor until the trap is taken, while the branches behind it move on:
// then five are on their way instead of four, which the predictor's own check
// once took for an error (it stopped a Linux boot). `make core-test` raises
// the timer interrupt at many cycles, so it finds every place in the run.
// Convention: t0 = test number, exit store 0 = pass.
// s9 = interrupts, s10 = mcause, s11 = mepc (the handler writes only these).
    .option norvc
    .text
    .globl _start
_start:
    la t1, handler
    csrw mtvec, t1
    li s9, 0
    li s1, 0
    li s2, 1
    li a3, 40
    li a0, (1 << 7)               // MTIE
    csrs mie, a0
    csrsi mstatus, 0x8            // MIE: the harness raises the interrupt

    // Forty times 24 branches in a row that are not taken.
branches:
    .rept 12
    beqz s2, wrong
    bnez s1, wrong
    .endr
    addi a3, a3, -1
    bnez a3, branches
branches_end:

    // ---- 1: one timer interrupt, taken between the branches.
    li t0, 1
    li a2, 1
    bne s9, a2, fail
    li a2, 0x8000000000000007
    bne s10, a2, fail
    la a2, _start
    bltu s11, a2, fail
    la a2, branches_end
    bgeu s11, a2, fail

pass:
    li t1, 0x10000000
    sd x0, 0(t1)
1:  j 1b
wrong:                            // ---- 2: a branch went the wrong way
    li t0, 2
fail:
    li t1, 0x10000000
    sd t0, 0(t1)
1:  j 1b

    .balign 4
handler:
    addi s9, s9, 1
    csrr s10, mcause
    csrr s11, mepc
    mret
