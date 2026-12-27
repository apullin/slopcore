// A chain of N additions takes N cycles (#190): the real ALU queues together
// with the real registers and ALUs. Whoever adds to the result of the one
// before must start one cycle after it, no matter which queue either is in.
// So from the first result on, every cycle must bring the next one, from the
// ALU of its queue and with the value that plain C++ gets.
#include <vector>

#include "Vslop_ooo_chain.h"
#include "ooo_tb.h"

// As in rtl/ooo/slop_ooo_pkg.sv.
constexpr int kLanes = 2, kPlaces = 6, kRegs = 64;
constexpr int kBankW = 2, kTagW = 6, kRobW = 6, kSourceW = 2 + 1 + kBankW + kTagW;

struct Add {
  int queue = 0, src[2] = {-1, -1};              // which earlier additions it needs, -1: none
  uint64_t konst = 0, sum = 0;
};
static int Tag(int i) { return 1 + i % (kRegs - 1); }  // register 0 has no value

// Additions in program order, `width` of them depend on nothing but the
// `width` before them: so many chains run side by side.
static void Run(Vslop_ooo_chain* dut, const char* what, const std::vector<Add>& program, int width) {
  const int n = int(program.size()), failed = int(fails);
  int renamed = 0, seen = 0, waiting[kLanes] = {};
  uint64_t first = 0, last = 0;
  const uint64_t end = cycle + 4 * n + 20;
  while (seen < n && cycle < end) {
    // Up to one for each queue that has room, in order.
    dut->valid_i = 0;
    int entered[kLanes] = {}, group = 0;
    for (; group < kLanes && renamed + group < n; group++) {
      const int i = renamed + group;
      const Add& add = program[size_t(i)];
      if (entered[add.queue] || waiting[add.queue] == kPlaces) break;
      entered[add.queue] = 1;
      Put(dut->valid_i, group, 1, 1);
      Put(dut->queue_i, group * kBankW, kBankW, uint64_t(add.queue));
      Put(dut->rob_i, group * kRobW, kRobW, uint64_t(i));
      Put(dut->dst_i, group * kTagW, kTagW, uint64_t(Tag(i)));
      Put(dut->konst_i, group * 64, 64, add.konst);
      for (int s = 0; s < 2; s++) {
        const int from = add.src[s];
        uint64_t source = 0;                     // {used, pair, fp, bank, tag}
        if (from >= 0)
          source = uint64_t(1) << (kSourceW - 1) | uint64_t(from >= renamed) << (kSourceW - 2) |
                   uint64_t(program[size_t(from)].queue) << kTagW | uint64_t(Tag(from));
        Put(dut->src_i, (2 * group + s) * kSourceW, kSourceW, source);
      }
    }
    dut->eval();
    for (int q = 0; q < kLanes; q++) {
      const uint64_t gone = Get(dut->places_o, q * kPlaces, kPlaces);
      waiting[q] += entered[q] - __builtin_popcountll(gone);
    }
    renamed += group;
    Clock(dut);

    // The results, `width` in every cycle once the first ones are there.
    if (!dut->valid_o && !seen) continue;
    if (!seen) first = cycle;
    last = cycle;
    int queues = 0;
    for (int k = 0; k < width && seen < n; k++, seen++) {
      const Add& add = program[size_t(seen)];
      queues |= 1 << add.queue;
      Check("the register", add.queue, Get(dut->tag_o, add.queue * kTagW, kTagW), uint64_t(Tag(seen)));
      Check("its sum", add.queue, Get(dut->data_o, add.queue * 64, 64), add.sum);
    }
    Check("which ALUs have a result", 0, dut->valid_o, uint64_t(queues));
    if (fails > failed) break;                   // the rest would be wrong, too
  }
  Check(what, 0, seen, uint64_t(n));
  std::printf("  %d additions in %d cycles: %s\n", seen, int(last - first + 1), what);
  dut->valid_i = 0;
  for (int i = 0; i < 20; i++) Clock(dut);       // empty again
}

int main(int argc, char** argv) {
  VerilatedContext context;
  context.commandArgs(argc, argv);
  context.randReset(2);                          // what nobody has written is random
  auto* dut = new Vslop_ooo_chain{&context};
  dut->valid_i = 0;
  dut->rst_ni = 0;
  for (int i = 0; i < 3; i++) Clock(dut);
  dut->rst_ni = 1;
  for (int i = 0; i < 3; i++) Clock(dut);

  constexpr int kN = 10000;
  enum Kind { kFirst, kSecond, kInTurn, kRandom, kApart, kCrossed };
  const char* names[] = {"one chain, all in queue 0", "one chain, all in queue 1",
                         "one chain, in turn over the queues", "one chain, queues at random",
                         "two chains, one in each queue", "two chains, both change the queue every time"};
  for (int kind = kFirst; kind <= kCrossed; kind++) {
    const int width = kind >= kApart ? 2 : 1;
    std::vector<Add> program(kN);
    for (int i = 0; i < kN; i++) {
      Add& add = program[size_t(i)];
      add.queue = kind == kRandom ? int(Rnd(2)) : kind >= kInTurn ? i % 2 : kind;
      add.konst = rng();
      const int before = kind == kCrossed ? (i ^ 1) - 2 : i - width;
      if (before >= 0) {
        // The other operand: a constant, the same result again, or an older
        // one, which may be in its bank only since the last cycle.
        const int other = before - int(Rnd(8));
        const int s = int(Rnd(2));
        const bool two = s == 1 || Percent(50);  // the constant is always the second one
        add.src[two ? s : 0] = before;
        if (two) add.src[1 - s] = other >= 0 ? other : before;
      }
      const uint64_t a = add.src[0] < 0 ? 0 : program[size_t(add.src[0])].sum;
      add.sum = a + (add.src[1] < 0 ? add.konst : program[size_t(add.src[1])].sum);
    }
    Run(dut, names[kind], program, width);
  }
  const int rc = Finish(dut, "chains of additions");
  delete dut;
  return rc;
}
