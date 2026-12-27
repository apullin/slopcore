// Testbench of register renaming (rtl/ooo/slop_ooo_rename.sv). The
// reference knows nothing of rings and snapshots: it keeps a copy of the
// whole map for every open branch and asks four things in every cycle.
//   - Does every source name the register of the last instruction before
//     it that wrote this x register and is still wanted?
//   - Is a new register really free: neither in the committed map nor
//     held by an unfinished instruction?
//   - Is the mask exactly the set of older open branches, and the bit of a
//     new branch unused?
//   - Is there room exactly when there should be? With it no register can
//     get lost, however many wrong guesses and traps there were.
#include <algorithm>
#include <array>
#include <deque>
#include <vector>

#include "Vslop_ooo_rename.h"
#include "ooo_tb.h"

// The size of this build, from sim/Makefile: LANES, TAG_W, BRANCHES.
constexpr int kRegs = 32 + 16 * LANES;

struct Insn {
  bool valid = false, branch = false;
  int src[2] = {0, 0}, dst = 0;     // x registers
  // What the circuit gave it:
  int reg = 0;                      // 0: writes nothing
  uint32_t bit = 0;
  bool open = false;                // a branch that has not been checked
};
using Map = std::array<int, 32>;
struct InFlight {
  Insn insn;
  Map after;                        // the map just after it, for a branch
};

struct Inputs {
  Insn group[LANES];
  uint32_t resolve = 0, flush = 0;
  bool trap = false;
  std::vector<Insn> done;
};

static Vslop_ooo_rename* dut;
static Map map_now, map_done;
static std::deque<InFlight> window;  // renamed, not finished, oldest first
static long flushes = 0, traps = 0, nested = 0, no_room = 0, renamed = 0;

static uint32_t OpenBits() {
  uint32_t m = 0;
  for (const InFlight& f : window) if (f.insn.open) m |= f.insn.bit;
  return m;
}

static bool InUse(int reg) {
  if (std::find(map_done.begin(), map_done.end(), reg) != map_done.end()) return true;
  for (const InFlight& f : window) if (f.insn.reg == reg) return true;
  return false;
}

static void Drive(const Inputs& in) {
  for (int l = 0; l < LANES; l++) {
    const Insn& x = in.group[l];
    Put(dut->in_valid_i, l, 1, x.valid);
    Put(dut->in_branch_i, l, 1, x.valid ? x.branch : Rnd(2));
    for (int s = 0; s < 2; s++)
      Put(dut->in_src_i, (2 * l + s) * 5, 5, x.valid ? uint64_t(x.src[s]) : Rnd(32));
    Put(dut->in_dst_i, l * 5, 5, x.valid ? uint64_t(x.dst) : Rnd(32));
    const bool c = l < int(in.done.size());
    const Insn d = c ? in.done[size_t(l)] : Insn();
    Put(dut->com_valid_i, l, 1, c);
    Put(dut->com_dst_i, l * 5, 5, c ? uint64_t(d.dst) : Rnd(32));
    Put(dut->com_new_i, l * TAG_W, TAG_W, c ? uint64_t(d.reg) : Rnd(kRegs));
  }
  dut->resolve_i = in.resolve;
  dut->flush_i = in.flush;
  dut->trap_i = in.trap;
}

// One cycle: the circuit, then the reference, then the questions.
static void Cycle(const Inputs& in) {
  const uint32_t open_before = OpenBits();
  Drive(in);
  Clock(dut);

  const bool dropped = in.flush || in.trap;
  if (!dropped)
    for (int l = 0; l < LANES; l++) {
      Insn x = in.group[l];
      Check("valid", l, Get(dut->out_valid_o, l, 1), x.valid);
      if (!x.valid) continue;
      renamed++;
      for (int s = 0; s < 2; s++)
        Check("source", 2 * l + s, Get(dut->out_src_o, (2 * l + s) * TAG_W, TAG_W),
              uint64_t(map_now[size_t(x.src[s])]));
      x.reg = int(Get(dut->out_dst_o, l * TAG_W, TAG_W));
      if (x.dst) {
        Check("new register in use", l, x.reg == 0 || x.reg >= kRegs || InUse(x.reg), 0);
        map_now[size_t(x.dst)] = x.reg;
      } else {
        Check("register for x0", l, uint64_t(x.reg), 0);
      }
      Check("mask", l, Get(dut->out_mask_o, l * BRANCHES, BRANCHES), OpenBits() & ~in.resolve);
      x.bit = uint32_t(Get(dut->out_branch_o, l * BRANCHES, BRANCHES));
      Check("one bit per branch", l, uint64_t(__builtin_popcount(x.bit)), x.branch);
      Check("bit in use", l, x.bit & (OpenBits() | open_before), 0);
      x.open = x.branch;
      window.push_back({x, map_now});
    }
  else
    Check("group during a flush", 0, uint64_t(dut->out_valid_o), 0);

  // Room for a full group: 16 * LANES registers can be given out before
  // one comes back, and each half of the bits needs one for a branch. What
  // finishes in this cycle counts one cycle later.
  size_t given = 0;
  for (const InFlight& f : window) given += f.insn.reg != 0;
  const uint32_t half = 0x55555555u & ((1u << BRANCHES) - 1);
  const uint32_t open = OpenBits();
  const bool room = !dropped && given + LANES <= 16 * LANES && (~open & half) &&
                    (~open & (half << 1) & ((1u << BRANCHES) - 1));
  Check("room", 0, dut->room_o, room);
  no_room += !room && !dropped;

  // Finished instructions, then branches, then a trap.
  for (const Insn& d : in.done) {
    if (d.dst) map_done[size_t(d.dst)] = d.reg;
    window.pop_front();
  }
  for (InFlight& f : window) if (f.insn.bit & in.resolve) f.insn.open = false;
  if (in.flush) {
    size_t i = 0;
    while (!(window[i].insn.open && window[i].insn.bit == in.flush)) i++;
    for (size_t k = i + 1; k < window.size(); k++) nested += window[k].insn.open;
    map_now = window[i].after;
    window[i].insn.open = false;
    window.resize(i + 1);
    flushes++;
  }
  if (in.trap) {
    map_now = map_done;
    window.clear();
    traps++;
  }
}

struct Mix {
  unsigned busy, branch, writes, finish, check, wrong, trap;
};

static Inputs NextInputs(const Mix& mix) {
  Inputs in;
  if (Rnd(1000) < mix.trap) {
    in.trap = true;
  } else {
    // In program order, branches only after their check.
    for (size_t i = 0; i < window.size() && in.done.size() < LANES; i++) {
      if (window[i].insn.open || !Percent(mix.finish)) break;
      in.done.push_back(window[i].insn);
    }
  }
  // Also in the cycle of a trap, which wins.
  for (size_t i = in.done.size(); i < window.size(); i++) {
    const Insn& x = window[i].insn;
    if (!x.open || !Percent(mix.check)) continue;
    if (Percent(mix.wrong)) {
      in.flush = x.bit;
      break;
    }
    in.resolve |= x.bit;
  }
  if (dut->room_o && Percent(mix.busy)) {
    int branches = 0;
    for (Insn& x : in.group) {
      if (Percent(10)) continue;
      x.valid = true;
      // Few registers: many dependencies inside the group.
      const uint64_t n = Percent(50) ? 4 : 32;
      for (int& s : x.src) s = int(Rnd(n));
      x.dst = Percent(mix.writes) ? int(Rnd(n)) : 0;
      x.branch = branches < 2 && Percent(mix.branch);
      branches += x.branch;
    }
  }
  return in;
}

int main(int argc, char** argv) {
  VerilatedContext context;
  context.commandArgs(argc, argv);
  dut = new Vslop_ooo_rename{&context};
  const Mix mixes[] = {
      {90, 20, 80, 70, 30, 10, 5},     // everything
      {100, 0, 100, 100, 0, 0, 0},     // full speed
      {100, 5, 100, 5, 50, 10, 2},     // no registers left
      {100, 50, 60, 80, 10, 20, 2},    // no branch bits left
      {100, 40, 90, 60, 15, 60, 10},   // wrong guesses inside wrong guesses
      {50, 20, 80, 90, 50, 10, 50},    // traps
  };
  for (const Mix& mix : mixes) {
    dut->rst_ni = 0;
    Drive({});
    Clock(dut);
    Clock(dut);
    dut->rst_ni = 1;
    window.clear();
    for (int r = 0; r < 32; r++) map_now[size_t(r)] = map_done[size_t(r)] = r;
    int wait = 0;                     // the free list is filled
    while (!dut->room_o && wait++ < 40) Clock(dut);
    Check("room after reset", 0, dut->room_o, 1);
    for (int i = 0; i < 12000; i++) Cycle(NextInputs(mix));
    // At the end all registers must still be there: empty the window,
    // then take every one of them.
    Inputs trap;
    trap.trap = true;
    Cycle(trap);
    Cycle({});
    for (int i = 0; i < 16; i++) {
      Inputs in;
      for (int l = 0; l < LANES; l++) {
        in.group[l].valid = true;
        in.group[l].dst = 1 + (i * LANES + l) % 31;
      }
      Check("room for the last ones", i, dut->room_o, 1);
      Cycle(in);
    }
    Check("room with nothing left", 0, dut->room_o, 0);
  }
  Happened("instructions renamed", renamed);
  Happened("flushes", flushes);
  Happened("open branches behind a flushed one", nested);
  Happened("traps", traps);
  Happened("cycles without room", no_room);
  return Finish(dut, "rename");
}
