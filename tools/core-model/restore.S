// Goes on with a program where QEMU stopped to record it (docs/CORE_MODEL.md,
// "Real programs in the RTL"). qemu_trace.cpp has saved all memory, and the
// registers in the order below at STATE. This code lies in the gap between
// the code and the data of OpenSBI.
//
// Counts WARM instructions to fill the caches, then measures the next COUNT:
// the simulation prints its counters between the two marks (rtl/core/slop_perf.svh).
// Time for that is whenever something traps into machine mode, 100 times per
// second at least, so both numbers are a bit larger.
	.equ STATE, 0x8003e000
	.equ OPENSBI_TRAP, 0x800003c8	// its mtvec in the fw_jump.bin of record_qemu.sh
	.equ MARK, 0x50450000
	.equ MTIMECMP, 0x02004000
	.equ MTIME, 0x0200bff8
	.equ TICK, 625000		// the kernel's timer: 100 times per second
	.equ PLIC, 0x0c000000
	.equ UART_IRQ, 10
	.equ POWER, 0x100000

	.globl _start
_start:
	li	sp, STATE
	.set	at, 0
	.macro	next reg, load=ld
	\load	\reg, at(sp)
	.set	at, at + 8
	.endm

	li	t0, 3 << 13		// the FPU is on
	csrs	mstatus, t0
	next	t0
	li	t1, MTIME
	sd	t0, 0(t1)
	li	t1, TICK
	add	t0, t0, t1
	li	t1, MTIMECMP
	sd	t0, 0(t1)
	// The kernel has switched the interrupt of the UART on, for hart 0 in S mode.
	li	t1, PLIC
	li	t0, 1
	sw	t0, 4*UART_IRQ(t1)
	li	t1, PLIC + 0x2080
	li	t0, 1 << UART_IRQ
	sw	t0, 0(t1)
	next	t0
	li	t1, OPENSBI_TRAP
	beq	t0, t1, 1f
	li	t0, POWER
	li	t1, 0x3333			// off, with an error
	sw	t1, 0(t0)
	j	.
1:
	.irp	csr, medeleg, mideleg, mie, mip, mscratch, mcounteren, menvcfg, mepc, \
		stvec, sscratch, sepc, scause, stval, satp, scounteren, senvcfg, fcsr, \
		pmpaddr0, pmpaddr1, pmpaddr2, pmpaddr3, pmpaddr4, pmpaddr5, pmpaddr6, pmpaddr7, \
		pmpaddr8, pmpaddr9, pmpaddr10, pmpaddr11, pmpaddr12, pmpaddr13, pmpaddr14, \
		pmpaddr15, pmpcfg0, pmpcfg2
	next	t0
	csrw	\csr, t0
	.endr
	la	t0, trap
	csrw	mtvec, t0
	li	t0, -WARM
	csrw	minstret, t0
	.irp	n, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, \
		21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31
	next	f\n, fld
	.endr
	next	t0		// with the privilege in MPP, for the MRET below
	csrw	mstatus, t0
	next	x1
	.set	x2_at, at
	.set	at, at + 8
	.irp	n, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, \
		23, 24, 25, 26, 27, 28, 29, 30, 31
	next	x\n
	.endr
	ld	x2, x2_at(sp)
	fence.i
	mret

// In front of OpenSBI's own trap handler. A counter that counts
// nothing keeps t0.
	.balign	4
trap:	csrw	mhpmcounter10, t0
	csrr	t0, minstret
	bgez	t0, 2f
1:	csrr	t0, mhpmcounter10
	j	OPENSBI_TRAP

2:	la	t0, measuring
	ld	t0, 0(t0)
	bnez	t0, 3f
	la	t0, measuring
	sd	t0, 0(t0)
	li	t0, -COUNT
	csrw	minstret, t0
	li	t0, MARK | 1
	csrw	mhpmevent31, t0
	j	1b

3:	li	t0, MARK | 2
	csrw	mhpmevent31, t0
	li	t0, POWER
	li	t1, 0x5555			// off
	sw	t1, 0(t0)
	j	.

	.balign	8
measuring:
	.dword	0
