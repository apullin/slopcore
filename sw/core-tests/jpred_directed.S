// Jump predictor (#182): indirect jumps that can only be guessed from the
// jumps before them, with everything in between that makes the core throw
// away guessed instructions.
//
// A bytecode interpreter runs a loop of 23 instructions. Most opcodes come
// several times and each time another one follows, so "the same target as
// last time" is nearly always wrong. The handlers trap, wait for an
// interrupt, restart fetch, and call functions, directly and through a
// pointer. Then a switch jumps to one of seven cases, in an order that
// repeats after seven steps. Halfway its cases change places, so every old
// target is wrong once more.
//   1: the bytecode has done what the same steps written out do
//   2: every trap came, and interrupts too
//   3: few wrong guesses in the later rounds of the interpreter
//   4: the switch went to the right cases
//   5: few wrong guesses in the later rounds of the switch
// Convention: t0 = test number, exit store 0 = pass.
.equ EXIT, 0x10000000
.equ IRQ_CTL, 0x10000008             // bit 3: machine software interrupt
.equ WARM, 30                        // rounds to learn
.equ ROUNDS, 60                      // and while wrong guesses count
.equ TRAPS, 4                        // exceptions in one round
.equ JUMPS, 24                       // indirect jumps in one round
.equ LIMIT, ROUNDS + ROUNDS * JUMPS / 50 // VCALL, and 2% of all
.equ SWITCH_LIMIT, ROUNDS * 7 / 50   // 2%

.equ ADD, 0                          // the next byte
.equ TIMES3, 8
.equ CALL, 16
.equ VCALL, 24                       // one of two functions, in turns: the last
                                     // turn is too long ago to guess this one
.equ FAULT, 32
.equ ILLEGAL, 40
.equ FENCEI, 48
.equ IRQ, 56
.equ CSRW, 64
.equ LOOP, 72                        // s1 times

    .text
    .globl _start
_start:
    la t1, handler + 1               // vectored
    csrw mtvec, t1
    li t1, -1
    csrw pmpaddr0, t1
    li t1, 0x1f
    csrw pmpcfg0, t1
    li s2, 1                         // the bytecode's result
    li s3, 1                         // the same without it
    li s5, 0                         // exceptions
    li s6, 0                         // interrupts
    li s7, IRQ_CTL
    li s8, 1 << 56                   // no such address: access fault
    li s9, 8
    la s10, handlers
    la s11, value
    li a5, 0                         // turns of VCALL
    li t1, 8
    csrw mie, t1
    csrsi mstatus, 8
    li t1, 4                         // jumps guessed wrong
    csrw mhpmevent3, t1

    li s1, WARM
    call interpret
    csrw mhpmcounter3, zero
    li s1, ROUNDS
    call interpret
    .rept 8
    nop
    .endr
    csrr s4, mhpmcounter3
    li a0, 0
    li s1, WARM
    call written_out
    li s1, ROUNDS
    call written_out
    li t0, 1
    bne s2, s3, fail
    li t0, 2
    li t1, (WARM + ROUNDS) * TRAPS
    bne s5, t1, fail
    beqz s6, fail
    li t0, 3
    li t1, LIMIT
    bgtu s4, t1, fail

    li s0, 1                         // shift register: 1 to 7 in some order
    li s2, 0
    li s3, 0
    la a3, cases
    li a4, 0                         // what a case adds to its number
    li s1, WARM * 7
    call switches
    addi a3, a3, 8                   // case n is now where n + 1 was
    li a4, 1
    li s1, WARM * 7
    call switches
    csrw mhpmcounter3, zero
    li s1, ROUNDS * 7
    call switches
    .rept 8
    nop
    .endr
    csrr s4, mhpmcounter3
    li t0, 4
    bne s2, s3, fail
    li t0, 5
    li t1, SWITCH_LIMIT
    bgtu s4, t1, fail
    li t0, 0
fail:
    li t1, EXIT
    sd t0, 0(t1)
1:  j 1b

    .balign 64
interpret:
    mv a6, ra
restart:
    la s0, bytecode
next:
    lbu t1, 0(s0)
    addi s0, s0, 1
    add t1, t1, s10
    ld t1, 0(t1)
    jr t1
op_add:
    lbu t2, 0(s0)
    addi s0, s0, 1
    add s2, s2, t2
    j next
op_times3:
    sh1add s2, s2, s2
    j next
op_call:
    jal ra, plus5
    addi s2, s2, 1
    j next
op_vcall:
    xori a5, a5, 8
    la t1, functions
    add t1, t1, a5
    ld t1, 0(t1)
    jalr ra, 0(t1)
    addi s2, s2, 1
    j next
op_fault:
    ld t2, 0(s8)                     // traps with the jump behind it guessed
    j next
op_illegal:
    .word 0
    j next
op_fencei:
    fence.i
    j next
op_irq:
    sw s9, 0(s7)                     // interrupt, some cycles later
    j next
op_csrw:
    csrw mscratch, s0                // fetch starts again
    j next
op_loop:
    addi s1, s1, -1
    bnez s1, restart
    mv ra, a6
    ret

plus5:
    addi s2, s2, 5
    ret
plus9:
    addi s2, s2, 9
    ret

// What the bytecode does in s1 rounds, to s3.
written_out:
    addi s3, s3, 1 + 6 + 2
    sh1add s3, s3, s3
    addi s3, s3, 6 + 3 + 6 + 4 + 6
    xori a0, a0, 8                   // VCALL adds 4 more in every other round
    srli t1, a0, 1
    add s3, s3, t1
    sh1add s3, s3, s3
    addi s3, s3, 5 + 6 + 6
    sh1add s3, s3, s3
    addi s1, s1, -1
    bnez s1, written_out
    ret

switches:
    andi t1, s0, 1
    neg t1, t1
    andi t1, t1, 6
    srli s0, s0, 1
    xor s0, s0, t1
    slli t1, s0, 3
    add t1, t1, a3
    ld t1, 0(t1)
    add s3, s3, s0
    add s3, s3, a4
    jr t1
    .irp n, 1, 2, 3, 4, 5, 6, 7, 8
case_\n:
    addi s2, s2, \n
    .if \n == 3
    ld t2, 0(s8)
    .endif
    .if \n == 5
    fence.i
    .endif
    j switches_end
    .endr
switches_end:
    addi s1, s1, -1
    bnez s1, switches
    ret

// Vectored, so without a jump behind the exception's own.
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

    .balign 8
handlers:
    .dword op_add, op_times3, op_call, op_vcall, op_fault, op_illegal, op_fencei, op_irq
    .dword op_csrw, op_loop
functions:
    .dword plus5, plus9
cases:
    .dword fail, case_1, case_2, case_3, case_4, case_5, case_6, case_7, case_8
value: .dword 0
bytecode:
    .byte ADD, 1, FAULT, CALL, ADD, 2, TIMES3, ILLEGAL, CALL, ADD, 3, VCALL, FENCEI
    .byte ADD, 4, CALL, TIMES3, FAULT, ADD, 5, IRQ, CALL, CSRW, CALL, TIMES3, ILLEGAL, IRQ, LOOP
