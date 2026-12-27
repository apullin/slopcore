// Shifts, rotates and bext (#211) in both lanes. alu_tb.cpp checks the
// ALU itself; this file checks that the decoder, both issue lanes and the
// forwarding agree, for every shift amount. Every instruction is done
// twice in one cycle, once in each lane. The expected values come from
// additions and logic only, never from a shift (apart from the constant
// 0xffffffff, which the assembler builds with one):
//   x << n        n times x + x
//   rol(x, n)     n times x + x + (x < 0)
//   the rest      undoes a rol: ror gives x back, srl gives x without its
//                 top n bits, sra gives it with n copies of the sign
//   1: 64 bits wide   2: 32 bits wide, with dirty upper halves
//   3: immediates against the register forms, slli.uw against sll
//   4: a chain in which every result is the next one's operand or amount
// Convention: t0 = test number, exit store 0 = pass.
    .option norvc

// Both lanes: a3 is the older of the pair. (The amount has bits set that
// the instruction must ignore.)
.macro BOTH op, rs, want
    .balign 8
    nop
    fence                   // issues alone, so the next two go together
    \op a3, \rs, a2
    \op a4, \rs, a2
    bne a3, \want, fail
    bne a4, \want, fail
.endm

// Two different instructions in the lanes, in both orders.
.macro PAIR opa, rsa, na, wanta, opb, rsb, nb, wantb
    .balign 8
    \opa a3, \rsa, \na
    \opb a4, \rsb, \nb
    bne a3, \wanta, fail
    bne a4, \wantb, fail
    .balign 8
    \opb a3, \rsb, \nb
    \opa a4, \rsa, \na
    bne a3, \wantb, fail
    bne a4, \wanta, fail
.endm

    .text
    .globl _start
_start:
    // tops[n]: the top n of 64 bits, topw[n]: of 32 (sign-extended).
    la s0, tops + 64*8
    la s1, topw + 32*8
    li a0, -1
    li a1, -1
    li a5, 64
1:  sd a0, 0(s0)
    add a0, a0, a0
    addi s0, s0, -8
    addi a5, a5, -1
    bgez a5, 1b
    li a5, 32
1:  sd a1, 0(s1)
    addw a1, a1, a1
    addi s1, s1, -8
    addi a5, a5, -1
    bgez a5, 1b

    la s2, values
next_value:
    ld a1, 0(s2)            // x
    li t0, 1
    mv s4, a1               // x << n
    mv s5, a1               // rol(x, n)
    li s6, 1                // 1 << n
    li s3, 0                // n
    la s0, tops
1:  addi a2, s3, -64        // n in the low six bits, ones above
    ld a5, 0(s0)            // the top n bits
    BOTH sll, a1, s4
    BOTH rol, a1, s5
    BOTH ror, s5, a1        // and back
    andn a6, a1, a5
    BOTH srl, s5, a6
    bgez s5, 2f
    or a6, a6, a5
2:  BOTH sra, s5, a6
    and a6, a1, s6
    snez a6, a6
    BOTH bext, a1, a6
    sub a7, zero, a2
    PAIR ror, s5, a2, a1, ror, a1, a7, s5
    add s4, s4, s4
    slt a6, s5, zero
    add s5, s5, s5
    add s5, s5, a6
    add s6, s6, s6
    addi s0, s0, 8
    addi s3, s3, 1
    li a6, 64
    bne s3, a6, 1b
    bne s5, a1, fail        // rol by 64: the reference itself

    li t0, 2
    addw s4, a1, zero       // x << n, 32 bits
    addw s5, a1, zero       // rol(x, n), 32 bits
    addw s7, a1, zero
    not s8, a1              // for a dirty upper half: not the sign's copy
    li a6, 0xffffffff
    andn s8, s8, a6
    li s3, 0
    la s0, topw
1:  addi a2, s3, -32        // n in the low five bits, ones above
    ld a5, 0(s0)            // the top n bits of 32
    li a6, 0xffffffff
    and s9, s5, a6
    or s9, s9, s8           // rol(x, n) under a wrong upper half
    BOTH sllw, a1, s4
    BOTH rolw, a1, s5
    BOTH rorw, s9, s7
    andn a6, s7, a5
    addw a6, a6, zero
    BOTH srlw, s9, a6
    bgez s5, 2f
    or a6, a6, a5
2:  BOTH sraw, s9, a6
    sub a7, zero, a2
    PAIR rorw, s9, a2, s7, rolw, s9, a7, s7
    addw s4, s4, s4
    slt a6, s5, zero
    addw s5, s5, s5
    addw s5, s5, a6
    addi s0, s0, 8
    addi s3, s3, 1
    li a6, 32
    bne s3, a6, 1b
    bne s5, s7, fail

    li t0, 3
    li a6, 0xffffffff
    and s4, a1, a6
    .altmacro
    .macro IMM op, opi, rs, rsi, n
    li a2, \n
    .balign 8
    nop
    fence
    \op a3, \rs, a2
    \opi a4, \rsi, \n
    \opi a5, \rsi, \n
    \op a6, \rs, a2
    bne a3, a4, fail
    bne a5, a6, fail
    .endm
    .macro IMM64 n
    IMM sll, slli, a1, a1, \n
    IMM srl, srli, a1, a1, \n
    IMM sra, srai, a1, a1, \n
    IMM ror, rori, a1, a1, \n
    IMM bext, bexti, a1, a1, \n
    IMM sll, slli.uw, s4, a1, \n
    .endm
    .macro IMM32 n
    IMM sllw, slliw, a1, a1, \n
    IMM srlw, srliw, a1, a1, \n
    IMM sraw, sraiw, a1, a1, \n
    IMM rorw, roriw, a1, a1, \n
    .endm
    .set n, 0
    .rept 64
    IMM64 %n
    .if n < 32
    IMM32 %n
    .endif
    .set n, n + 1
    .endr
    .noaltmacro

    li t0, 4
    li s3, 8
    mv a3, a1
1:  ror a3, a3, a1          // a3 = ror(a3, x), then back
    rol a3, a3, a1
    andi a4, a3, 31
    rorw a5, a3, a4         // the amount from the instruction before
    rolw a5, a5, a4
    sext.w a6, a3
    bne a5, a6, fail
    addi s3, s3, -1
    bnez s3, 1b
    bne a3, a1, fail

    addi s2, s2, 8
    la a6, values_end
    beq s2, a6, pass
    la a6, next_value
    jr a6
pass:
    li t1, 0x10000000
    sd zero, 0(t1)
1:  j 1b
fail:
    li t1, 0x10000000
    sd t0, 0(t1)
1:  j 1b

    .data
    .balign 8
values:
    .dword 0x0000000000000001, 0xffffffffffffffff, 0x8000000000000000
    .dword 0x0000000080000000, 0xffffffff7fffffff, 0x0123456789abcdef
    .dword 0xdeadbeef00000000, 0xf0e1d2c35a4b3c2d
values_end:
tops: .space 65*8
topw: .space 33*8
