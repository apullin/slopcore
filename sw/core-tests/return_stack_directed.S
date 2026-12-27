// Return stack (#182): calls nested 8 deep return without one wrong guess,
// whatever happens in between.
//
// Seven functions call each other, and the seventh a last one. Before the
// next call, behind it and before the return something makes the core throw
// away instructions that it has fetched and guessed: traps, interrupts,
// FENCE.I, CSR writes. Behind each call a function returns early or late, by
// a random bit. If the core guessed wrong it has already returned from it and
// made the next call, in the place of an entry that is still needed.
//   1: every return went to the right place (a sum without calls agrees)
//   2: every trap came, and interrupts too
//   3: no wrong guess in calls 8 deep
//   4: in calls 12 deep only the outermost 4 returns are wrong
//   5: functions left without a return (longjmp) and a return without a
//      call: results are right, and the next calls 8 deep have no wrong guess
// Convention: t0 = test number, exit store 0 = pass.
.equ EXIT, 0x10000000
.equ IRQ_CTL, 0x10000008             // bit 3: machine software interrupt
.equ ROUNDS, 60
.equ TRAPS, 9                        // exceptions in one call of level_1

// s4 += jumps guessed wrong in between. The counter may lag 3 cycles.
.macro COUNT_BEGIN
    .rept 8
    nop
    .endr
    csrr s10, mhpmcounter3
.endm
.macro COUNT_END
    .rept 8
    nop
    .endr
    csrr t1, mhpmcounter3
    sub  t1, t1, s10
    add  s4, s4, t1
.endm

.macro LEVEL n, next, before=nop, behind=nop, last=nop
level_\n:
    addi sp, sp, -16
    sd   ra, 8(sp)
    \before
    jal  ra, level_\next
    \behind
    addi s2, s2, \n
    jal  ra, early_or_late
    jal  ra, leaf
    ld   ra, 8(sp)
    addi sp, sp, 16
    \last
    ret
.endm

    .text
    .globl _start
_start:
    la t1, handler + 1               // vectored
    csrw mtvec, t1
    li t1, -1
    csrw pmpaddr0, t1
    li t1, 0x1f
    csrw pmpcfg0, t1
    la sp, stack_end
    li s0, 88172645463325252         // random numbers
    li s2, 0                         // sum by calls
    li s3, 0                         // sum without
    li s4, 0                         // wrong guesses
    li s5, 0                         // exceptions
    li s6, 0                         // interrupts
    li s7, IRQ_CTL
    li s8, 1 << 56                   // no such address: access fault
    li s9, 8
    la s11, value
    li t1, 8
    csrw mie, t1
    csrsi mstatus, 8
    li t1, 4                         // jumps guessed wrong
    csrw mhpmevent3, t1

    li s1, ROUNDS
1:  COUNT_BEGIN
    jal ra, level_1
    COUNT_END
    addi s3, s3, 28 + 1000
    addi s1, s1, -1
    bnez s1, 1b
    li t0, 1
    bne s2, s3, fail
    li t0, 2
    li t1, ROUNDS * TRAPS
    bne s5, t1, fail
    beqz s6, fail
    li t0, 3
    bnez s4, fail

    li s1, ROUNDS
1:  COUNT_BEGIN
    jal ra, level_21
    COUNT_END
    addi s3, s3, 286 + 1000
    addi s1, s1, -1
    bnez s1, 1b
    li t0, 1
    bne s2, s3, fail
    li t0, 4
    li t1, 4 * ROUNDS
    bne s4, t1, fail

    li s4, 0
    li s1, ROUNDS
1:  mv gp, sp                        // setjmp
    jal ra, level_41
    j fail
landed:
    mv sp, gp
    la ra, 2f                        // a return without a call
    ret
    j fail
2:  COUNT_BEGIN
    jal ra, level_1
    COUNT_END
    addi s3, s3, 28 + 1000
    addi s1, s1, -1
    bnez s1, 1b
    li t0, 5
    bne s2, s3, fail
    bnez s4, fail
    li t0, 0
fail:
    li t1, EXIT
    sd t0, 0(t1)
1:  j 1b

    .balign 64
    LEVEL 1, 2, ecall, fence.i, "ld t2, 0(s8)"
    LEVEL 2, 3, "ld t2, 0(s8)", "sw s9, 0(s7)", "csrw mscratch, s0"
    LEVEL 3, 4, "sw s9, 0(s7)", "sd t2, 0(s8)", ".word 0"
    LEVEL 4, 5, "csrw mscratch, s0", "divu t2, s0, s7", "sw s9, 0(s7)"
    LEVEL 5, 6, ".word 0x00100073", nop, fence.i       // ebreak
    LEVEL 6, 7, fence.i, ".word 0", "sd t2, 0(s8)"
    LEVEL 7, 8, "lw t2, 0(s11)", "ld t2, 0(s8)", "divu t2, s0, s7"
level_8:
    addi s2, s2, 1000
    ret
leaf:
    ret
    .balign 8
early_or_late:
    slli t1, s0, 13
    xor  s0, s0, t1
    srli t1, s0, 7
    xor  s0, s0, t1
    slli t1, s0, 17
    xor  s0, s0, t1
    andi a0, s0, 1
    add  s3, s3, a0
    .balign 8
    bnez a0, 1f
    ret                              // together with the branch
1:  addi s2, s2, 1
    ret

    LEVEL 21, 22
    LEVEL 22, 23
    LEVEL 23, 24
    LEVEL 24, 25
    LEVEL 25, 26
    LEVEL 26, 27
    LEVEL 27, 28
    LEVEL 28, 29
    LEVEL 29, 30
    LEVEL 30, 31
    LEVEL 31, 32
level_32:
    addi s2, s2, 1000
    ret
    LEVEL 41, 42
    LEVEL 42, 43
    LEVEL 43, 44
level_44:
    la t1, landed                    // longjmp
    jr t1

// Without a call or return: those behind a trapping instruction keep their
// place on the stack when they run again.
    .balign 256
    .option push
    .option norvc
handler:
    j exception
    .rept 2
    j fail
    .endr
interrupt:                           // 3: machine software
    addi s6, s6, 1
    sw zero, 0(s7)
    lw zero, 0(s11)
    mret
exception:
    addi s5, s5, 1
    csrr t3, mepc
    addi t3, t3, 4
    csrw mepc, t3
    mret
    .option pop

    .balign 16
value: .dword 0
    .space 512
    .balign 16
stack_end:
