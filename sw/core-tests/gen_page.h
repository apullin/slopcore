// The frame of the tests whose code is cut by page boundaries
// (gen_page_hazard.cpp, gen_page_rand.cpp): a chain of numbered pieces, each
// split over the end of a 4 KiB code page, that runs once in every mode.
#ifndef SLOP_CORE_TESTS_GEN_PAGE_H_
#define SLOP_CORE_TESTS_GEN_PAGE_H_

#include "gen.h"

constexpr int kPage = 4096;
constexpr int kData = 0x300000;     // 16 pages
constexpr int kResults = 0x3C0000;  // one area for each mode

// Runs the chain in every mode, with s9 = the mode and s10 = where its next
// result goes, and compares the results with those of mode 0. The test fills in:
//   {SHIFT}, {RECORD}    log2 of the bytes between two modes' results; bytes of one piece's
//   {MODES}              2 (M, S) or 3 (M, S, U)
//   {CLEAR}              CSRs to clear before a run
//   {U_TABLE}, {U_SATP}, {U_MPP}    page table and settings for mode U
//   {IMAGE_END}          a3 = a1 + the bytes of data_image() for a page
//   {COMPARE}            exit 0, or go to `mismatch` with a2 = the number of the piece
const char kPageDriver[] = R"(_start:
    li sp, MSTACK
    li t1, TSTACK
    csrw mscratch, t1
    la t1, handler_m
    csrw mtvec, t1
    li t1, -1
    csrw pmpaddr15, t1
    li t1, 0x1f
    slli t1, t1, 56
    csrw pmpcfg2, t1
    // clear the root/L1 tables (the L0 tables are written in full)
    li t1, ROOT
    li t2, L1 + 0x1000
1:  sd x0, 0(t1)
    addi t1, t1, 8
    blt t1, t2, 1b
    // Sv39: ROOT[0] -> L1; L1[0] -> L0A, L1[1] -> L0B, L1[128] = EXIT 2M
    li t1, (L1 >> 2) | 1
    li t2, ROOT
    sd t1, 0(t2)
    li t2, L1
    li t1, (L0A >> 2) | 1
    sd t1, 0(t2)
    li t1, (L0B >> 2) | 1
    sd t1, 8(t2)
    li t1, (EXIT >> 2) | 0xC7
    sd t1, 128 * 8(t2)
    li t1, 0xCF                 // V R W X A D
    li t2, L0A
    li a0, 1024
1:  sd t1, 0(t2)
    li a1, (0x1000 >> 2)
    add t1, t1, a1
    addi t2, t2, 8
    addi a0, a0, -1
    bnez a0, 1b
    li t1, (8 << 60) | (ROOT >> 12)
    csrw satp, t1
{U_TABLE}
    sfence.vma
    li t1, (1 << 13) | (1 << 9)    // FS, VS = Initial
    csrs mstatus, t1
    csrw medeleg, x0
    csrw mideleg, x0
    li t1, (1 << 7)
    csrw mie, t1                   // MTIE (taken in S and U)
    li t1, 7
    csrw mcounteren, t1            // S reads cycle/time/instret
    li s9, 0                       // mode 0 = M, 1 = S, 2 = U
run_mode:
    call init_data
{CLEAR}
    li s10, RES
    slli t1, s9, {SHIFT}
    add s10, s10, t1
    la t1, m_cont
    la t2, after_run
    sd t2, 0(t1)
    sd sp, 8(t1)
    li t1, (3 << 11)
    csrc mstatus, t1               // MPP = U
{U_SATP}
    beqz s9, 2f
    li t1, (1 << 11)
{U_MPP}
2:  csrs mstatus, t1
    la t1, chain_start
    csrw mepc, t1
    mret
after_run:
    li t1, RES + NVAR * {RECORD}
    slli t2, s9, {SHIFT}
    add t1, t1, t2
    beq s10, t1, 1f
    li t1, 0xF000
    or t1, t1, s9
    li t2, EXIT
    sd t1, 0(t2)
2:  j 2b
1:  addi s9, s9, 1
    li t1, {MODES}
    blt s9, t1, run_mode
{COMPARE}
mismatch:
    slli t1, s9, 16
    addi a2, a2, 1
    or t1, t1, a2
    li t2, EXIT
    sd t1, 0(t2)
1:  j 1b

// data: 16 pages from DATA, the start of each, copied from the
// pristine image (data_img); word j of page p is a pointer (to a word
// with the same property) when j % 8 == 0
init_data:
    la a0, data_img
    li a2, 0                       // page
1:  slli a1, a2, 12
    li t1, DATA
    add a1, a1, t1
{IMAGE_END}
2:  ld t1, 0(a0)
    ld t2, 8(a0)
    sd t1, 0(a1)
    sd t2, 8(a1)
    addi a0, a0, 16
    addi a1, a1, 16
    blt a1, a3, 2b
    addi a2, a2, 1
    li t1, 16
    blt a2, t1, 1b
    ret

// M trap handler: interrupts return at once (transparent); an ECALL
// from the chain ends the run; anything else fails the test.
handler_m:
    csrrw sp, mscratch, sp
    sd t1, 0(sp)
    sd t2, 8(sp)
    csrr t1, mcause
    bltz t1, 1f
    addi t2, t1, -8
    bltz t2, 2f
    addi t2, t1, -11
    bgtz t2, 2f
    csrrw sp, mscratch, sp
    la t1, m_cont
    ld sp, 8(t1)
    ld t1, 0(t1)
    jr t1
1:  la t1, irq_rec               // the variant it landed in
    sd s9, 0(t1)
    sd s10, 8(t1)
    ld t1, 0(sp)
    ld t2, 8(sp)
    csrrw sp, mscratch, sp
    mret
2:  li t2, 0xE000
    or t1, t1, t2
    li t2, EXIT
    sd t1, 0(t2)
3:  j 3b

    .balign 8
m_cont: .dword 0, 0
irq_rec: .dword -1, 0
)";

// Bytes of an instruction: the compressed ones are written as c.xxx.
inline int size(const string& insn) {
  const size_t label = insn.find(": ");
  return insn.compare(label == string::npos ? 0 : label + 2, 2, "c.") == 0 ? 2 : 4;
}

inline void emit(const Code& code) {
  for (const string& insn : code) {
    if (size(insn) == 2) out("    .option rvc");
    out("    ", insn);
    if (size(insn) == 2) out("    .option norvc");
  }
}

// Page k holds the second part of piece k - 1, then the start of piece k and
// its first part: `bytes` bytes at the end of the page. More than that goes
// over the boundary: the rest of an instruction that straddles it.
inline void start_page(int k) {
  if (k == 0) out("    .balign 4096\nbnd_start:");
  out("page_", k, ":");
}
inline void end_page(int k, const Code& first_part, int bytes) {
  out("    j pre_", k);
  out("    .org ", k == 0 ? "bnd_start" : cat("bnd_", k - 1), " + ", kPage - bytes);
  out("pre_", k, ":");
  out("    .set bnd_", k, ", pre_", k, " + ", bytes);
  emit(first_part);
}

// What init_data copies into the data pages.
inline void data_image(int dwords) {
  out("    .data\n    .balign 64\ndata_img:");
  for (uint64_t page = 0; page < 16; ++page)
    for (int j = 0; j < dwords; ++j)
      out("    .dword ", hex(j % 8 == 0 ? kData + (page + 5) % 16 * kPage + (j * 8 + 192) % 1024
                                        : (0x0101010101010101u * j) ^ (page << 48) ^ 0x123456789ABC));
}

#endif  // SLOP_CORE_TESTS_GEN_PAGE_H_
