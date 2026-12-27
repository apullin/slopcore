// Slopcore in-house core: testbench of slop_bpred against the C++ predictor
// of the core model (tools/core-model/bpred.h).
//
// A small model of the pipeline (IF hands over up to two instructions, a
// queue of two in ID, EX, MEM, WB) runs made-up code: every address holds
// an instruction, given by a hash of the address. Branches follow patterns
// the tables can learn, so the entries are used. Wrong guesses run into
// wrong code until EX sees them; other instructions restart fetch from EX
// or trap in WB; an interrupt takes the place of an instruction in ID, and
// what follows it moves on until it traps; ID, EX and MEM wait at random. In every cycle the RTL must
// give the same guesses as the model, for the branches of that cycle and for
// random other addresses. A history that is not restored exactly, or an
// entry that learns something else, shows as another guess.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>

#include "verilated.h"
#include "verilated_cov.h"
#include "Vslop_bpred.h"
#include "bpred.h"

enum Kind { kPlain, kBranch, kJump, kRestart, kTrap };

struct Slot {
  bool valid = false;
  Kind kind = kPlain;
  uint64_t pc = 0;
  bool guess = false;
};

struct Rates {        // percent
  int branch, jump, restart, trap;    // of the instructions
  int id_wait, ex_wait, mem_wait, fetch_wait;  // of the cycles
};

static std::mt19937_64 rng(0x180);
static bool chance(int percent) { return int(rng() % 100) < percent; }

static uint64_t hash(uint64_t x) {
  x = (x ^ 0x5bd1e995) * 0x9e3779b97f4a7c15u;
  x = (x ^ x >> 29) * 0xbf58476d1ce4e5b9u;
  return x ^ x >> 32;
}

struct Bench {
  Vslop_bpred* dut;
  VerilatedContext* ctx;
  Bpred ref;
  Rates rates;
  uint64_t code = 0;                  // which made-up code
  uint64_t size = 0;                  // of the code in bytes
  uint64_t pc = 0x80000000;
  Slot id[2], ex, mem, wb;
  int waiting = 0;                    // instructions in id
  uint64_t taken_so_far = 0;          // real directions, newest lowest
  uint64_t seen[4096] = {};           // how often each branch ran
  long cycles = 0, branches = 0, wrong = 0, pairs = 0, traps = 0, restarts = 0, fails = 0;
  bool interrupt = false;
  int on_their_way = 0;               // branches given by IF, not yet out of MEM or thrown away
  long five = 0;                      // traps with five of them

  uint64_t H(uint64_t at) const { return hash(at ^ code << 40); }
  uint64_t Len(uint64_t at) const { return H(at) & 1 ? 4 : 2; }
  uint64_t Wrap(uint64_t at) const { return 0x80000000 + (at - 0x80000000) % size; }
  Kind What(uint64_t at) const {
    int r = int(H(at) >> 8 & 0xffff) % 100;
    if ((r -= rates.branch) < 0) return kBranch;
    if ((r -= rates.jump) < 0) return kJump;
    if ((r -= rates.restart) < 0) return kRestart;
    return (r -= rates.trap) < 0 ? kTrap : kPlain;
  }
  uint64_t Target(uint64_t at) const { return Wrap(0x80000000 + (H(at) >> 24) % size / 2 * 2); }

  // The real direction of the branch in EX: loops, earlier directions, or
  // nothing one could guess.
  bool Direction(uint64_t at) {
    const uint64_t h = H(at) >> 44, n = seen[at >> 1 & 4095]++;
    switch (h & 7) {
      case 0: return h >> 3 & 1;
      case 1: case 2: return n % (2 + (h >> 3 & 15)) != 0;
      case 3: return taken_so_far >> (h >> 3 & 7) & 1;
      case 4: return (taken_so_far >> (h >> 3 & 7) ^ taken_so_far >> (h >> 6 & 31)) & 1;
      case 5: return n >> (h >> 3 & 3) & 1;
      case 6: return rng() % 8 != 0;
      default: return rng() & 1;
    }
  }

  void Fail(const char* what, uint64_t at, int got, int want) {
    if (fails++ < 15)
      std::printf("FAIL %s at %llx in cycle %ld: got %d, expected %d\n", what,
                  (unsigned long long)at, cycles, got, want);
  }

  void Cycle() {
    // What moves in this cycle.
    const bool trap = wb.valid && wb.kind == kTrap;
    const bool mem_go = !chance(rates.mem_wait);
    const bool ex_go = mem_go && !trap && !chance(rates.ex_wait);
    const bool done = ex.valid && ex_go;
    BpredIn in;
    in.pc = pc;
    in.mem_go = mem_go;
    in.mem_pc = mem.pc;
    in.trap = trap;
    bool restart = trap;
    uint64_t to = Target(wb.pc ^ 0x55554);
    if (done && ex.kind == kBranch) {
      in.done = true;
      in.taken = Direction(ex.pc);
      in.wrong = in.taken != ex.guess;
      taken_so_far = taken_so_far << 1 | in.taken;
      branches++;
      wrong += in.wrong;
      restart |= in.wrong;
      to = in.taken ? Target(ex.pc) : ex.pc + Len(ex.pc);
    } else if (done && ex.kind == kRestart) {
      restart = true;
      restarts++;
      to = Target(ex.pc);
    }
    traps += trap;
    five += trap && on_their_way == 5;
    if (mem_go && !trap) on_their_way -= mem.valid && mem.kind == kBranch;
    in.redirect = restart;
    // Without a branch in EX these mean nothing.
    dut->done_i = in.done;
    dut->taken_i = in.done ? in.taken : rng() & 1;
    dut->wrong_i = in.done ? in.wrong : rng() & 1;
    dut->redirect_i = restart;
    dut->trap_i = trap;
    dut->mem_go_i = mem_go;
    dut->mem_pc_i = mem.pc >> 1 & 63;

    // ID issues its older instruction, or both if one is plain; IF fills up.
    Slot issue;
    if (ex_go && waiting && !chance(rates.id_wait)) {
      issue = id[0];
      int leave = 1;
      if (waiting == 2 && chance(50) && (id[0].kind == kPlain || id[1].kind == kPlain)) {
        if (id[0].kind == kPlain) issue = id[1];
        leave = 2;
      }
      // An interrupt; it may take the next ones too, until its trap.
      interrupt = rates.trap && chance(interrupt ? 50 : 3);
      if (interrupt) {
        issue = id[0];
        issue.kind = kTrap;
        leave = 1;
      }
      waiting -= leave;
      if (waiting) id[0] = id[1];
    }
    const int room = restart || chance(rates.fetch_wait) ? 0 : 2 - waiting;

    // The two instructions IF has. Any pair of addresses may be asked for.
    const uint64_t pc2 = pc + Len(pc);
    const Kind one = What(pc), two = What(pc2);
    const uint64_t other = rng() & 0xffff;
    const int at = Len(pc) == 4;
    const bool br = one == kBranch;
    dut->pc_i = pc >> 1 & 0x7fff;
    dut->br_i = br;
    dut->pc2_i = uint32_t((pc2 >> 1 & 63) << 6 * at | (other >> 1 & 63) << 6 * !at);
    dut->eval();
    const bool guess1 = ref.Guess(pc), guess2 = ref.Guess(pc2, br);
    if (dut->taken_o != guess1) Fail("first guess", pc, dut->taken_o, guess1);
    if ((dut->taken2_o >> at & 1) != guess2) Fail("second guess", pc2, dut->taken2_o >> at & 1, guess2);
    if ((dut->taken2_o >> !at & 1) != ref.Guess(other, br))
      Fail("guess elsewhere", other, dut->taken2_o >> !at & 1, ref.Guess(other, br));

    const bool leaves1 = one == kJump || (br && guess1);
    const bool leaves2 = two == kJump || (two == kBranch && guess2);
    const bool give1 = room >= 1, give2 = room == 2 && !leaves1 && chance(80);
    dut->give_i = give1 && br;
    dut->give2_i = give2 && two == kBranch;
    dut->give2_taken_i = guess2;
    dut->eval();
    dut->clk_i = 1;
    dut->eval();
    ctx->timeInc(1);
    dut->clk_i = 0;
    dut->eval();
    ctx->timeInc(1);
    ref.Clock(in);
    if (give1 && br) ref.Give(guess1);
    if (give2 && two == kBranch) ref.Give(guess2);
    pairs += give1 && br && give2 && two == kBranch;
    on_their_way += (give1 && br) + (give2 && two == kBranch);

    // The pipeline registers.
    if (trap) {
      mem.valid = wb.valid = ex.valid = false;
    } else if (mem_go) {
      wb = mem;
      mem = ex;
      mem.valid = done;
      if (ex_go) ex = restart ? Slot() : issue;
    }
    if (restart) {
      waiting = 0;
      on_their_way = mem.valid && mem.kind == kBranch;
      interrupt = false;
    }
    if (give1) id[waiting++] = {true, one, pc, guess1};
    if (give2) id[waiting++] = {true, two, pc2, guess2};
    if (restart) pc = to;
    else if (give2) pc = Wrap(leaves2 ? Target(pc2) : pc2 + Len(pc2));
    else if (give1) pc = Wrap(leaves1 ? Target(pc) : pc2);
    cycles++;
  }
};

int main(int argc, char** argv) {
  VerilatedContext context;
  context.commandArgs(argc, argv);
  const char* cov_path = std::getenv("COV_FILE");
  Bench b;
  b.ctx = &context;
  b.dut = new Vslop_bpred{&context};
  b.dut->rst_ni = 0;
  for (int i = 0; i < 4; i++) {
    b.dut->clk_i = i & 1;
    b.dut->eval();
  }
  b.dut->clk_i = 0;
  b.dut->eval();
  b.dut->rst_ni = 1;
  b.dut->eval();

  // From straight-line speed to a pipeline that hardly moves, without and
  // with traps and restarts; from tight loops to code larger than a table.
  const Rates mixes[] = {
      {30, 5, 0, 0, 0, 0, 0, 0},     {60, 5, 0, 0, 10, 0, 0, 0},   {25, 10, 2, 0, 20, 5, 10, 10},
      {50, 5, 3, 3, 20, 10, 20, 10}, {25, 5, 5, 5, 50, 30, 50, 50}, {80, 0, 5, 5, 5, 5, 5, 5},
  };
  const uint64_t sizes[] = {64, 512, 4096, 1 << 17};
  int run = 0;
  for (int round = 0; round < 4; round++)
    for (const Rates& r : mixes)
      for (uint64_t size : sizes) {
        b.rates = r;
        b.size = size;
        b.code = ++run;
        const long before = b.branches, wrong = b.wrong;
        for (int i = 0; i < 40000; i++) b.Cycle();
        if (round == 0)
          std::printf("  %3d%% branches, %6llu bytes: %6ld branches, %5.1f%% guessed wrong\n", r.branch,
                      (unsigned long long)size, b.branches - before,
                      100.0 * double(b.wrong - wrong) / double(b.branches - before + 1));
      }
  if (cov_path) context.coveragep()->write(cov_path);
  const bool reached = b.pairs > 10000 && b.traps > 10000 && b.restarts > 10000 && b.five > 1000;
  std::printf("BPRED TB %s: %ld cycles, %ld branches, %ld guessed wrong, %ld pairs, %ld traps "
              "(%ld with five branches on their way), %ld restarts, %ld fails\n",
              b.fails || !reached ? "FAIL" : "PASS", b.cycles, b.branches, b.wrong, b.pairs, b.traps,
              b.five, b.restarts, b.fails);
  delete b.dut;
  return b.fails || !reached;
}
