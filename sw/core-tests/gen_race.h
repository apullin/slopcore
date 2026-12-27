// The frame of the tests whose data accesses race the fetch walk of the next
// code page (gen_walk_race.cpp, gen_mem53r_race.cpp).
#ifndef SLOP_CORE_TESTS_GEN_RACE_H_
#define SLOP_CORE_TESTS_GEN_RACE_H_

#include "gen.h"

// From reset to the first variant, and the end of the test. Code runs in S. A
// failed check jumps to `fail` with t0 = the variant's number and s9 = where
// to go on. The test fills in {ENABLE} (CSRs), {TABLES} (page tables, data)
// and {SANITY} (a check before the first variant).
const char kRaceDriver[] = R"(_start:
    la sp, stack_top
    la t1, handler_m
    csrw mtvec, t1
{ENABLE}
    li t1, -1
    csrw pmpaddr15, t1
    li t1, 0x1f
    slli t1, t1, 56
    csrw pmpcfg2, t1
    li t1, PGROOT
    li t2, PGROOT + 0x5000
1:  sd x0, 0(t1)
    addi t1, t1, 8
    blt t1, t2, 1b
{TABLES}
    li t1, (8 << 60) | (PGROOT >> 12)
    csrw satp, t1
    sfence.vma
    la t1, s_main
    csrw mepc, t1
    li t1, (3 << 11)
    csrc mstatus, t1
    li t1, (1 << 11)
    csrs mstatus, t1
    mret
s_main:
{SANITY}
    li s10, 0
    li s11, 0
    j v0_start
pass:
    li t1, EXIT
    sd x0, 0(t1)
1:  j 1b
fail:                          // record and continue with the next variant
    bnez s10, 1f
    mv s10, t0
1:  addi s11, s11, 1
    jr s9
final:
    beqz s11, pass
    slli s11, s11, 16
    or t0, s10, s11
    li t1, EXIT
    sd t0, 0(t1)
1:  j 1b
handler_m:                     // any trap fails (cause in t0 high bits)
    csrr t1, mcause
    slli t1, t1, 16
    or t0, t0, t1
    li t1, EXIT
    sd t0, 0(t1)
1:  j 1b
    .p2align 12
v0_page:)";

inline void start_variant(int v, const string& what) {
  out("\nv", v, "_start:                       // ", what);
  out("    li t0, ", v + 1, "\n    la s9, v", v, "_next");
}

// Ends the code page with SFENCE.VMA, `pre` NOPs, the accesses and `post`
// NOPs. The checks follow, on the next page.
inline void race(int v, int pre, const Code& accesses, int post) {
  Code code(pre + 1, "nop");
  code[0] = "sfence.vma";
  code.insert(code.end(), accesses.begin(), accesses.end());
  code.insert(code.end(), post, "nop");
  out("    j v", v, "_blk\n    .skip 4096 - ", 4 * code.size(), " - (. - v", v, "_page), 0\nv", v, "_blk:");
  for (const string& insn : code) out("    ", insn);
  out("v", v + 1, "_page:");
  out("v", v, "_chk:                         // first instruction on the next page\n    nop");
}

inline void end_variant(int v, bool last) {
  out("v", v, "_next:\n    j ", last ? "final" : cat("v", v + 1, "_start"));
}

#endif  // SLOP_CORE_TESTS_GEN_RACE_H_
