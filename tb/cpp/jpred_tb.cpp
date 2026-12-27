// Slopcore in-house core: testbench of slop_jpred against the C++ predictor
// of the core model (tools/core-model/jpred.h).
//
// A small model of the pipeline (IF hands over up to two instructions, a
// queue of two in ID, EX, MEM, WB) runs made-up code: every address holds
// an instruction, given by a hash of the address. Calls push a real stack of
// return addresses, so returns go where they should, except some that leave
// several calls at once. Indirect jumps go to one place, to one that depends
// on the jumps before, or to any. Wrong guesses run into wrong code, with
// calls and returns of its own, until EX sees them; other instructions
// restart fetch from EX or trap in WB; ID, EX and MEM wait at random. In every
// cycle the RTL must give the same guesses as the model. A path, a stack or a
// number that is not restored exactly shows as another guess.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#include "verilated.h"
#include "verilated_cov.h"
#include "Vslop_jpred.h"
#include "jpred.h"

enum Kind { kPlain, kBranch, kJump, kCall, kReturn, kIndirect, kIndirectCall, kRestart, kTrap };

struct Slot {
  bool valid = false;
  Kind kind = kPlain;
  uint64_t pc = 0;
  bool guess = false;                 // IF went on somewhere else, to
  uint64_t to = 0;
};

struct Rates {        // percent
  int branch, jump, call, indirect, restart, trap;  // of the instructions
  int id_wait, ex_wait, mem_wait, fetch_wait;       // of the cycles
};

static std::mt19937_64 rng(0x182);
static bool chance(int percent) { return int(rng() % 100) < percent; }

static uint64_t hash(uint64_t x) {
  x = (x ^ 0x5bd1e995) * 0x9e3779b97f4a7c15u;
  x = (x ^ x >> 29) * 0xbf58476d1ce4e5b9u;
  return x ^ x >> 32;
}

static bool Is(Kind k, Kind a, Kind b) { return k == a || k == b; }
static bool IsIndirect(Kind k) { return Is(k, kIndirect, kIndirectCall); }
static bool IsCall(Kind k) { return Is(k, kCall, kIndirectCall); }

struct Bench {
  Vslop_jpred* dut;
  VerilatedContext* ctx;
  Jpred ref;
  Rates rates;
  uint64_t code = 0;                  // which made-up code
  uint64_t size = 0;                  // of the code in bytes
  uint64_t base = 0;                  // where it lies
  uint64_t pc = 0;
  Slot id[2], ex, mem, wb;
  int waiting = 0;                    // instructions in id
  std::vector<uint64_t> calls;        // the program's own stack
  uint64_t jumps_so_far = 0;          // hash of the last real targets
  long cycles = 0, returns = 0, wrong_returns = 0, jumps = 0, wrong_jumps = 0, repairs = 0,
       traps = 0, restarts = 0, fails = 0;

  uint64_t H(uint64_t at) const { return hash(at ^ code << 40); }
  uint64_t Len(uint64_t at) const { return H(at) & 1 ? 4 : 2; }
  uint64_t Wrap(uint64_t at) const { return base + (at - base) % size; }
  Kind What(uint64_t at) const {
    int r = int(H(at) >> 8 & 0xffff) % 100;
    if ((r -= rates.branch) < 0) return kBranch;
    if ((r -= rates.jump) < 0) return kJump;
    if ((r -= rates.call) < 0) return kCall;
    if ((r -= rates.call) < 0) return kReturn;
    if ((r -= rates.indirect) < 0) return H(at) & 2 ? kIndirect : kIndirectCall;
    if ((r -= rates.restart) < 0) return kRestart;
    return (r -= rates.trap) < 0 ? kTrap : kPlain;
  }
  uint64_t Target(uint64_t h) const { return base + (h >> 24) % size / 2 * 2; }

  // Where the instruction in EX really goes.
  uint64_t Next(const Slot& s) {
    const uint64_t h = H(s.pc), next = Wrap(s.pc + Len(s.pc));
    switch (s.kind) {
      case kBranch: return rng() % 4 < (h >> 44 & 3) ? Target(h) : next;
      case kJump: case kCall: return Target(h);
      case kReturn: {
        for (int leave = chance(3) ? int(rng() % 4) : 0; leave > 0 && calls.size() > 1; leave--)
          calls.pop_back();
        if (calls.empty()) return Target(h);
        const uint64_t to = calls.back();
        calls.pop_back();
        return to;
      }
      case kIndirect: case kIndirectCall:
        if ((h >> 44 & 3) == 0) return Target(h);
        if ((h >> 44 & 3) == 1) return Target(hash(h ^ rng() % 4));
        return Target(hash(h ^ jumps_so_far % 5));
      default: return next;
    }
  }

  void Fail(const char* what, uint64_t got, uint64_t want) {
    if (fails++ < 15)
      std::printf("FAIL %s in cycle %ld: got %llx, expected %llx\n", what, cycles,
                  (unsigned long long)got, (unsigned long long)want);
  }

  // What IF does with an instruction: where it goes on.
  Slot Guess(uint64_t at) const {
    Slot s = {true, What(at), at, false, 0};
    const uint64_t to = Target(H(at));
    if (s.kind == kBranch) s.guess = H(at) >> 46 & 1, s.to = to;
    else if (Is(s.kind, kJump, kCall)) s.guess = true, s.to = to;
    else if (s.kind == kReturn) s.guess = true, s.to = ref.Return();
    else if (IsIndirect(s.kind) && ref.known) s.guess = true, s.to = ref.to;
    if (!s.guess) s.to = Wrap(at + Len(at));
    return s;
  }

  void Cycle() {
    // What moves in this cycle.
    const bool trap = wb.valid && wb.kind == kTrap;
    const bool mem_go = !chance(rates.mem_wait);
    const bool ex_go = mem_go && !trap && !chance(rates.ex_wait);
    const bool done = ex.valid && ex_go;
    JpredIn in;
    in.pc = pc;
    in.mem_go = mem_go;
    in.trap = trap;
    bool restart = trap;
    uint64_t to = Target(H(wb.pc ^ 0x55554));
    if (done) {
      const uint64_t next = Next(ex);
      in.done = true;
      in.taken = ex.kind != kBranch ? ex.kind > kBranch && ex.kind < kRestart
                                    : next != Wrap(ex.pc + Len(ex.pc));
      in.was_call = IsCall(ex.kind);
      in.was_ret = ex.kind == kReturn;
      in.was_indirect = IsIndirect(ex.kind);
      in.target = in.taken ? next : rng();
      in.guessed = ex.guess;
      in.wrong = in.taken != ex.guess || next != ex.to;
      if (in.was_call) calls.push_back(Wrap(ex.pc + Len(ex.pc)));
      if (calls.size() > 40) calls.erase(calls.begin());
      if (in.was_ret) returns++, wrong_returns += in.wrong;
      if (in.was_indirect) {
        jumps++, wrong_jumps += in.wrong;
        jumps_so_far = hash(jumps_so_far % 5 ^ next);
      }
      if (ex.kind == kRestart) restarts++;
      if (in.wrong || ex.kind == kRestart) restart = true, to = next;
    }
    traps += trap;
    in.redirect = restart;

    // ID issues its older instruction, or both if one is plain; IF fills up.
    Slot issue;
    if (ex_go && waiting && !chance(rates.id_wait)) {
      issue = id[0];
      int leave = 1;
      if (waiting == 2 && chance(50) && (id[0].kind == kPlain || id[1].kind == kPlain)) {
        if (id[0].kind == kPlain) issue = id[1];
        leave = 2;
      }
      waiting -= leave;
      if (waiting) id[0] = id[1];
    }
    const int room = restart || chance(rates.fetch_wait) ? 0 : 2 - waiting;
    // No second instruction behind a jump, guessed or not.
    const Slot one = Guess(pc), two = Guess(Wrap(pc + Len(pc)));
    const bool give1 = room >= 1;
    const bool give2 = room == 2 && !one.guess && !IsIndirect(one.kind) && chance(80);
    const Slot& last = give2 ? two : one;
    if (give1) {
      in.jump = last.guess;
      in.call = IsCall(last.kind);
      in.ret = last.kind == kReturn;
      in.indirect = IsIndirect(last.kind);
    }
    in.after = in.call ? Wrap(last.pc + Len(last.pc)) : rng();

    dut->pc_i = pc >> 1 & 0x3ffff;
    dut->jump_i = in.jump;
    dut->call_i = in.call;
    dut->after_i = in.after >> 1 & 0x3fffffffff;
    dut->ret_i = in.ret;
    dut->ind_i = in.indirect;
    // Without an instruction leaving EX the others mean nothing.
    dut->done_i = in.done;
    dut->ex_jump_i = in.done ? in.taken : rng() & 1;
    dut->ex_to_i = in.target >> 1 & 0x3fffffffff;
    dut->ex_call_i = in.done ? in.was_call : rng() & 1;
    dut->ex_ret_i = in.done ? in.was_ret : rng() & 1;
    dut->ex_ind_i = in.done ? in.was_indirect : rng() & 1;
    dut->ex_guessed_i = in.done ? in.guessed : rng() & 1;
    dut->ex_wrong_i = in.done ? in.wrong : rng() & 1;
    dut->redirect_i = restart;
    dut->trap_i = trap;
    dut->mem_go_i = mem_go;
    dut->eval();
    const auto full = [](uint64_t va) { return Jpred::Kept(va << 1); };
    if (full(dut->ret_o) != ref.Return()) Fail("return", full(dut->ret_o), ref.Return());
    if (dut->known_o != ref.known) Fail("a guess", dut->known_o, ref.known);
    else if (ref.known && full(dut->to_o) != ref.to) Fail("jump", full(dut->to_o), ref.to);
    dut->clk_i = 1;
    dut->eval();
    ctx->timeInc(1);
    dut->clk_i = 0;
    dut->eval();
    ctx->timeInc(1);
    const int64_t pops = ref.now.pops;
    ref.Clock(in);
    repairs += restart && pops != ref.now.pops;

    // The pipeline registers.
    if (trap) {
      mem.valid = wb.valid = ex.valid = false;
    } else if (mem_go) {
      wb = mem;
      mem = ex;
      mem.valid = done;
      if (ex_go) ex = restart ? Slot() : issue;
    }
    if (restart) waiting = 0;
    if (give1) id[waiting++] = one;
    if (give2) id[waiting++] = two;
    if (restart) pc = to;
    else if (give1) pc = last.to;
    cycles++;
  }
};

int main(int argc, char** argv) {
  VerilatedContext context;
  context.commandArgs(argc, argv);
  const char* cov_path = std::getenv("COV_FILE");
  Bench b;
  b.ctx = &context;
  b.dut = new Vslop_jpred{&context};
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
  // with traps and restarts; from tight loops to code with more jumps than a
  // table has entries, at user, bare and kernel addresses.
  const Rates mixes[] = {
      {15, 5, 8, 8, 0, 0, 0, 0, 0, 0},      {10, 5, 15, 5, 0, 0, 10, 0, 0, 0},
      {15, 5, 6, 10, 2, 0, 20, 5, 10, 10},  {10, 2, 20, 8, 3, 3, 20, 10, 20, 10},
      {10, 5, 5, 10, 3, 3, 50, 30, 50, 50}, {0, 0, 5, 30, 3, 3, 5, 5, 5, 5},
  };
  const uint64_t sizes[] = {64, 512, 4096, 1 << 17};
  const uint64_t bases[] = {0x80000000, 0x3ffff7a000, 0xffffffff80200000};
  int run = 0;
  for (int round = 0; round < 6; round++)
    for (const Rates& r : mixes)
      for (uint64_t size : sizes) {
        b.rates = r;
        b.size = size;
        b.base = bases[run % 3];
        b.code = ++run;
        const long jumps = b.jumps, wrong_jumps = b.wrong_jumps, returns = b.returns,
                   wrong_returns = b.wrong_returns;
        for (int i = 0; i < 40000; i++) b.Cycle();
        if (round == 0)
          std::printf("  %6llu bytes: %5ld indirect jumps, %5.1f%% not guessed, %5ld returns, "
                      "%5.1f%% wrong\n",
                      (unsigned long long)size, b.jumps - jumps,
                      100.0 * double(b.wrong_jumps - wrong_jumps) / double(b.jumps - jumps + 1),
                      b.returns - returns,
                      100.0 * double(b.wrong_returns - wrong_returns) / double(b.returns - returns + 1));
      }
  if (cov_path) context.coveragep()->write(cov_path);
  const bool reached = b.repairs > 10000 && b.traps > 10000 && b.restarts > 10000 &&
                       b.jumps - b.wrong_jumps > 10000 && b.returns - b.wrong_returns > 10000;
  std::printf("JPRED TB %s: %ld cycles, %ld indirect jumps, %ld not guessed, %ld returns, "
              "%ld wrong, %ld stack repairs, %ld traps, %ld restarts, %ld fails\n",
              b.fails || !reached ? "FAIL" : "PASS", b.cycles, b.jumps, b.wrong_jumps, b.returns,
              b.wrong_returns, b.repairs, b.traps, b.restarts, b.fails);
  delete b.dut;
  return b.fails || !reached;
}
