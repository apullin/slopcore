// Slopcore in-house core: testbench of slop_crypto_pipe against the
// golden model in bext_golden.h. A model of the two pipeline registers
// behind EX says which instruction is in MEM and in WB; in every cycle
// lo_o must be the result of the one in MEM and hi_o of the one in WB
// (for the operations that are ready there), so the latency is checked
// too. A carry-less multiply must keep the pipeline (busy_o) for exactly
// CLMUL_STEPS cycles and then have its result, whatever the operands.
// Instructions enter back to back, with idle cycles, with the pipeline
// stopped, and around traps (kill_i); unused inputs are random.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#include "verilated.h"
#include "verilated_cov.h"
#include "Vslop_crypto_pipe.h"
#include "bext_golden.h"

struct Insn {
  bool valid = false;
  int op = 0;
  uint64_t a = 0, b = 0;
  bool dead = false;               // a trap removed it: any result will do
};

static Vslop_crypto_pipe* dut;
static VerilatedContext* ctx;
static std::mt19937_64 rng(0xC4197051ULL);
static long checks = 0, fails = 0;
static Insn in_mem, in_wb;         // the instructions after EX
static const int CLMUL_STEPS = 4;
static int steps = 0;              // cycles the multiply in MEM still needs

static bool is_clmul(int op) { return op >= 29 && op <= 31; }

static void fail(const char* what, const Insn& i, uint64_t got, uint64_t want) {
  if (fails++ < 15)
    std::printf("FAIL %s op=%d a=%016llx b=%016llx got=%016llx want=%016llx\n",
                what, i.op, (unsigned long long)i.a, (unsigned long long)i.b,
                (unsigned long long)got, (unsigned long long)want);
}

// One clock cycle with ex in EX (or nothing: random inputs). go: nothing
// but the unit stops the pipeline. Says whether ex moved on.
static bool cycle(const Insn& ex, bool go, bool kill = false) {
  Insn i = ex;
  if (!i.valid) i = {false, (int)(rng() % 64), rng(), rng()};
  const bool en = go && steps == 0;
  dut->en_i = en;
  dut->kill_i = kill;
  dut->req_i = i.valid;
  dut->op_i = i.op;
  dut->a_i = i.a;
  dut->b_i = i.b;
  dut->eval();
  const uint64_t lo = dut->lo_o, hi = dut->hi_o;
  dut->clk_i = 1;
  dut->eval();
  ctx->timeInc(1);
  dut->clk_i = 0;
  dut->eval();
  ctx->timeInc(1);
  if (steps) steps--;
  if (en) {
    in_wb = in_mem;
    in_mem = i;
    if (i.valid && is_clmul(i.op)) steps = CLMUL_STEPS;
  }
  if (kill) {
    in_wb.dead = in_mem.dead = true;
    steps = 0;
  }
  checks++;
  if (dut->busy_o != (steps != 0)) fail("busy_o", in_mem, dut->busy_o, steps != 0);
  // The outputs only move for an instruction that has its result there.
  if (in_mem.valid && !gold::in_wb(in_mem.op)) {
    const uint64_t want = gold::eval(in_mem.op, in_mem.a, in_mem.b);
    checks += !steps && !in_mem.dead;
    if (!steps && !in_mem.dead && dut->lo_o != want) fail("lo_o", in_mem, dut->lo_o, want);
  } else if (checks && dut->lo_o != lo) {
    fail("lo_o moved", in_mem, dut->lo_o, lo);
  }
  if (in_wb.valid && gold::in_wb(in_wb.op)) {
    const uint64_t want = gold::eval(in_wb.op, in_wb.a, in_wb.b);
    checks += !in_wb.dead;
    if (!in_wb.dead && dut->hi_o != want) fail("hi_o", in_wb, dut->hi_o, want);
  } else if (checks && dut->hi_o != hi) {
    fail("hi_o moved", in_wb, dut->hi_o, hi);
  }
  return en;
}

static void issue(int op, uint64_t a, uint64_t b) {
  // AES64KS1I has a round number of 0 to 10; the others are reserved.
  if (op == 49) b = (b & 15) % 11;
  while (!cycle({true, op, a, b}, true)) {}
}
static void idle(int n) {
  while (n > 0) n -= cycle({}, true);
}

int main(int argc, char** argv) {
  VerilatedContext context;
  context.commandArgs(argc, argv);
  const char* cov_path = std::getenv("COV_FILE");
  ctx = &context;
  dut = new Vslop_crypto_pipe{&context};
  if (gold::check_tables()) return 1;

  std::vector<int> ops;
  for (int op = 0; op < 64; op++)
    if (gold::in_pipe(op)) ops.push_back(op);

  const uint64_t edges[] = {0, 1, ~0ULL, 0x8000000000000000ULL,
    0x00FF00FF00FF00FFULL, 0x0123456789ABCDEFULL, 0xFEDCBA9876543210ULL,
    0x00000000FFFFFFFFULL, 0xFFFFFFFF00000000ULL, 0x0000000080000000ULL,
    0x0706050403020100ULL, 0x0800F87F07FF1007ULL, 3, 63, 64};
  dut->rst_ni = 0;
  dut->eval();
  dut->rst_ni = 1;
  idle(3);
  for (int op : ops) {
    for (uint64_t x : edges)
      for (uint64_t y : edges) issue(op, x, y);
    // one bit, and everything below it, at every position (counting)
    for (int i = 0; i < 64; i++) {
      issue(op, 1ULL << i, rng());
      issue(op, (2ULL << i) - 1, rng());
      issue(op, rng() << i, rng());
      issue(op, rng() >> i, rng());
      issue(op, rng(), 1ULL << i);
    }
    // every S-box input in every lane, every round number
    for (int x = 0; x < 256; x++) issue(op, 0x0101010101010101ULL * x, 0x0101010101010101ULL * x);
    for (int rc = 0; rc <= 10; rc++) issue(op, rng(), rc);
    for (int i = 0; i < 500; i++) issue(op, rng(), rng());
  }
  // Every pair of operations back to back and one cycle apart.
  for (int p : ops)
    for (int q : ops) {
      issue(p, rng(), rng());
      issue(q, rng(), rng());
      issue(p, rng(), rng());
      idle(1);
      issue(q, rng(), rng());
    }
  // A trap in every cycle after p entered, with q in EX (removed as
  // well) or not. Then another q, at once or a cycle later.
  for (int p : ops)
    for (int q : ops)
      for (int n = 0; n < 32; n++) {
        const Insn x{true, q, rng(), q == 49 ? 3 : rng()};
        issue(p, rng(), rng());
        for (int i = 0; i < (n >> 2); i++) cycle({}, true);
        cycle((n & 1) ? x : Insn{}, true, true);
        if (n & 2) cycle({}, true);
        issue(q, rng(), rng());
        idle(2);
      }
  // Random mix with idle cycles, stops and traps.
  for (int phase = 0; phase < 8; phase++) {
    const unsigned p_idle = (phase & 1) ? 50 : 10, p_stop = (phase & 2) ? 40 : 5;
    const bool sparse = phase & 4;       // operands with few bits set
    for (int i = 0; i < 40000; i++) {
      Insn x{rng() % 100 >= p_idle, ops[rng() % ops.size()], rng(), rng()};
      if (sparse) { x.a &= rng() & rng() & rng(); x.b &= rng() & rng(); }
      if (x.op == 49) x.b = (x.b & ~15ULL) | ((x.b & 15) % 11);
      while (!cycle(x, rng() % 100 >= p_stop, rng() % 100 < 2) && rng() % 16) {}
    }
  }

  dut->final();
  if (cov_path != nullptr) context.coveragep()->write(cov_path);
  delete dut;
  if (fails) { std::printf("CRYPTO PIPE TB FAIL (%ld/%ld)\n", fails, checks);
    return 1; }
  std::printf("CRYPTO PIPE TB PASS (%ld checks)\n", checks);
  return 0;
}
