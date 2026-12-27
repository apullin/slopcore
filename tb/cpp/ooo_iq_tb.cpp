// Testbench of the integer queue (rtl/ooo/slop_ooo_iq.sv) against a plain
// list of waiting instructions. The testbench plays the rest of the core:
// it gives out register numbers and branch bits, answers for loads and
// multiplies, and says which branches were right. Every cycle the picked
// instructions, their lanes and the room for the next group must be equal.
#include <algorithm>
#include <vector>

#include "Vslop_ooo_iq_top.h"
#include "ooo_tb.h"

// The size of this build: LANES (per pair), PAIRS, ENTRIES (per pair),
// TAG_W, BRANCHES, BR_PICKS, WAKES, from sim/Makefile.
constexpr int kAll = PAIRS * LANES;
constexpr int kRegs = 1 << TAG_W;
constexpr int kDataW = 16;
constexpr uint64_t kNever = ~uint64_t(0);

struct Insn {
  bool valid = false, branch = false;
  int src[2] = {0, 0}, dst = 0;
  uint32_t mask = 0, data = 0;
  int bit = -1;       // of a branch: its bit in the masks
  uint64_t seq = 0;   // program order
};
struct Inputs {
  Insn ins[kAll];
  int away[kAll] = {}, wake[WAKES] = {};
  uint32_t resolve = 0, flush = 0;
};
struct Outputs {
  bool room[PAIRS] = {};
  Insn pick[kAll];
};

// ---- Reference: what the queue should do ----
struct Queue {
  std::vector<Insn> waiting[PAIRS];     // oldest first
  uint64_t usable[PAIRS][kRegs] = {};   // from this cycle on, a pair may start a user
};

static Outputs Step(Queue* q, const Inputs& in, uint64_t now) {
  Outputs out;
  for (int p = 0; p < PAIRS; p++) {
    std::vector<Insn>& list = q->waiting[p];
    const int before = int(list.size());
    int lane = 0, branches = 0;
    for (size_t i = 0; i < list.size() && lane < LANES;) {
      Insn x = list[i];
      if (q->usable[p][x.src[0]] > now || q->usable[p][x.src[1]] > now ||
          (x.branch && branches == BR_PICKS)) {
        i++;
        continue;
      }
      branches += x.branch;
      for (int o = 0; x.dst && o < PAIRS; o++) q->usable[o][x.dst] = now + 1 + (o != p);
      x.valid = !(x.mask & in.flush);
      x.mask &= ~in.resolve;
      out.pick[p * LANES + lane++] = x;
      list.erase(list.begin() + long(i));
    }
    int coming = 0;
    for (int l = 0; l < LANES; l++) coming += in.ins[p * LANES + l].valid;
    out.room[p] = ENTRIES - before + lane - coming >= LANES;
    for (int l = 0; l < LANES; l++) {
      const Insn& x = in.ins[p * LANES + l];
      if (x.valid && !in.flush) list.push_back(x);
    }
    list.erase(std::remove_if(list.begin(), list.end(),
                              [&](const Insn& x) { return x.mask & in.flush; }), list.end());
    for (Insn& x : list) x.mask &= ~in.resolve;
  }
  for (int p = 0; p < PAIRS; p++) {
    for (int w : in.wake)
      if (w) q->usable[p][w] = now + 1;
    for (const Insn& x : in.ins)
      if (x.valid && x.dst) q->usable[p][x.dst] = kNever;
    for (int a : in.away)
      if (a) q->usable[p][a] = kNever;
  }
  return out;
}

// ---- The rest of the core ----
struct Branch {
  int bit;
  uint64_t seq, resolve_at;
  uint32_t mask;
};
struct Outside {      // a load or multiply on its way
  int dst;
  uint64_t seq, done_at;
};
struct Core {
  std::vector<int> recent;       // registers that new instructions read
  std::vector<int> free_regs;
  std::vector<Branch> branches;  // not resolved yet, oldest first
  std::vector<Outside> outside;
  uint64_t seq = 0;
  bool room[PAIRS] = {};
};
// Percentages of what comes in.
struct Mix {
  unsigned busy, branch, away, chain, wrong;
  uint64_t slow;                 // longest time outside
};

static uint32_t OpenMask(const Core& c) {
  uint32_t m = 0;
  for (const Branch& b : c.branches) m |= 1u << b.bit;
  return m;
}

static Inputs NextInputs(Core* c, const Mix& mix, uint64_t now) {
  Inputs in;
  // Branches that ran: right ones in any order, one wrong one.
  uint64_t flushed_from = kNever;
  for (size_t i = 0; i < c->branches.size(); i++) {
    const Branch& b = c->branches[i];
    if (b.resolve_at > now) continue;
    if (Percent(mix.wrong)) {
      in.flush = 1u << b.bit;
      flushed_from = b.seq;
      break;
    }
    in.resolve |= 1u << b.bit;
  }
  // Results from outside, some of them back to back.
  int w = 0;
  for (Outside& o : c->outside)
    if (w < WAKES && o.done_at <= now && o.seq < flushed_from) {
      in.wake[w++] = o.dst;
      o.dst = 0;
    }
  c->outside.erase(std::remove_if(c->outside.begin(), c->outside.end(),
                                  [](const Outside& o) { return o.dst == 0; }), c->outside.end());

  // A new group. In the cycle of a flush it is ignored.
  bool room = true;
  for (bool r : c->room) room = room && r;
  if (room && Percent(mix.busy)) {
    for (int l = 0; l < kAll; l++) {
      if (Percent(12)) continue;
      Insn x;
      x.seq = c->seq++;
      for (int& s : x.src) {
        if (Percent(20) || c->recent.empty()) continue;
        const size_t n = c->recent.size();
        s = c->recent[Percent(mix.chain) ? n - 1 - Rnd(std::min<size_t>(n, 3)) : Rnd(n)];
      }
      x.mask = OpenMask(*c);
      x.data = uint32_t(Rnd(1 << kDataW));
      const bool away = Percent(mix.away);
      if (!away && Percent(mix.branch)) {
        int bit = 0;
        while (x.mask >> bit & 1) bit++;
        if (bit < BRANCHES) {
          x.branch = true;
          x.bit = bit;
          c->branches.push_back({bit, x.seq, kNever, x.mask});
        }
      }
      if ((!x.branch || Percent(20)) && c->free_regs.size() > 0) {
        const size_t k = Rnd(c->free_regs.size());
        x.dst = c->free_regs[k];
        c->free_regs.erase(c->free_regs.begin() + long(k));
        c->recent.push_back(x.dst);
      }
      if (away) {
        in.away[l] = x.dst;
        if (x.dst) c->outside.push_back({x.dst, x.seq, now + 1 + Rnd(mix.slow)});
      } else {
        x.valid = true;
        in.ins[l] = x;
      }
    }
  }
  // Forget what is younger than the wrong branch.
  if (in.flush) {
    auto dead = [&](uint64_t seq) { return seq > flushed_from; };
    c->outside.erase(std::remove_if(c->outside.begin(), c->outside.end(),
        [&](const Outside& o) { return dead(o.seq); }), c->outside.end());
    c->branches.erase(std::remove_if(c->branches.begin(), c->branches.end(),
        [&](const Branch& b) { return dead(b.seq); }), c->branches.end());
  }
  c->branches.erase(std::remove_if(c->branches.begin(), c->branches.end(),
      [&](const Branch& b) { return (in.resolve | in.flush) >> b.bit & 1; }), c->branches.end());
  return in;
}

// After the reference has moved: which branches ran, which registers can
// be given out again.
static void Settle(Core* c, const Queue& q, const Outputs& out, uint64_t now) {
  for (const Insn& x : out.pick)
    if (x.valid && x.branch)
      for (Branch& b : c->branches)
        if (b.seq == x.seq) b.resolve_at = now + 1 + Rnd(3);
  for (int p = 0; p < PAIRS; p++) c->room[p] = out.room[p];
  // Free: nobody waits to write it and nobody waits to read it.
  bool used[kRegs] = {true};
  for (const auto& list : q.waiting)
    for (const Insn& x : list) used[x.src[0]] = used[x.src[1]] = used[x.dst] = true;
  for (const Outside& o : c->outside) used[o.dst] = true;
  const size_t keep = std::min<size_t>(c->recent.size(), kRegs / 3);
  c->recent.erase(c->recent.begin(), c->recent.end() - long(keep));
  // A register of a dropped instruction is never written: nobody may read it.
  c->recent.erase(std::remove_if(c->recent.begin(), c->recent.end(), [&](int r) {
    return !used[r] && q.usable[0][r] == kNever;
  }), c->recent.end());
  for (int r : c->recent) used[r] = true;
  c->free_regs.clear();
  for (int r = 1; r < kRegs; r++)
    if (!used[r]) c->free_regs.push_back(r);
}

static void Drive(Vslop_ooo_iq_top* dut, const Inputs& in) {
  for (int l = 0; l < kAll; l++) {
    const Insn& x = in.ins[l];
    // Without a valid instruction the other wires may be anything.
    const bool v = x.valid;
    Put(dut->ins_valid_i, l, 1, v);
    Put(dut->ins_branch_i, l, 1, v ? x.branch : Rnd(2));
    for (int s = 0; s < 2; s++)
      Put(dut->ins_src_i, (2 * l + s) * TAG_W, TAG_W, v ? x.src[s] : Rnd(kRegs));
    Put(dut->ins_dst_i, l * TAG_W, TAG_W, v ? x.dst : Rnd(kRegs));
    Put(dut->ins_mask_i, l * BRANCHES, BRANCHES, v ? x.mask : rng());
    Put(dut->ins_data_i, l * kDataW, kDataW, v ? x.data : rng());
    Put(dut->away_dst_i, l * TAG_W, TAG_W, in.away[l]);
  }
  for (int w = 0; w < WAKES; w++) Put(dut->wake_dst_i, w * TAG_W, TAG_W, in.wake[w]);
  dut->resolve_i = in.resolve;
  dut->flush_i = in.flush;
}

static void Compare(Vslop_ooo_iq_top* dut, const Outputs& want) {
  for (int p = 0; p < PAIRS; p++) Check("room", p, Get(dut->room_o, p, 1), want.room[p]);
  for (int l = 0; l < kAll; l++) {
    const Insn& x = want.pick[l];
    Check("valid", l, Get(dut->pick_valid_o, l, 1), x.valid);
    if (!x.valid) continue;
    Check("branch", l, Get(dut->pick_branch_o, l, 1), x.branch);
    for (int s = 0; s < 2; s++)
      Check("src", 2 * l + s, Get(dut->pick_src_o, (2 * l + s) * TAG_W, TAG_W), uint64_t(x.src[s]));
    Check("dst", l, Get(dut->pick_dst_o, l * TAG_W, TAG_W), uint64_t(x.dst));
    Check("mask", l, Get(dut->pick_mask_o, l * BRANCHES, BRANCHES), x.mask);
    Check("data", l, Get(dut->pick_data_o, l * kDataW, kDataW), x.data);
  }
}

static void Reset(Vslop_ooo_iq_top* dut) {
  dut->rst_ni = 0;
  Drive(dut, {});
  Clock(dut);
  Clock(dut);
  dut->rst_ni = 1;
  Clock(dut);
  Clock(dut);
}

// N additions, each of the one before: one starts per cycle.
static void Chain(Vslop_ooo_iq_top* dut) {
  const int n = 60;
  int sent = 0, done = 0;
  uint64_t first = 0, last = 0;
  for (int t = 0; done < n && t < 400; t++) {
    Inputs in;
    // One pair does it. As many come as start: a group every LANES cycles.
    if (t % LANES == 0)
      for (int l = 0; l < LANES && sent < n; l++) {
        Insn& x = in.ins[l];
        x.valid = true;
        x.src[0] = x.src[1] = sent ? 1 + (sent - 1) % 40 : 0;
        x.dst = 1 + sent % 40;
        x.data = uint32_t(sent++);
      }
    Drive(dut, in);
    Clock(dut);
    for (int l = 0; l < LANES; l++) {
      if (!Get(dut->pick_valid_o, l, 1)) continue;
      Check("order of a chain", l, Get(dut->pick_data_o, l * kDataW, kDataW), uint64_t(done));
      if (!done++) first = cycle;
      last = cycle;
    }
  }
  Check("length of a chain", 0, last - first, n - 1);
}

int main(int argc, char** argv) {
  VerilatedContext context;
  context.commandArgs(argc, argv);
  auto* dut = new Vslop_ooo_iq_top{&context};
  const Mix mixes[] = {
      {100, 15, 20, 60, 10, 6},    // everything
      {100, 0, 0, 100, 0, 1},      // long chains
      {100, 0, 0, 0, 0, 1},        // hardly any dependency: full speed
      {100, 60, 10, 30, 5, 4},     // branches
      {100, 25, 30, 50, 50, 10},   // many wrong ones
      {100, 10, 70, 80, 10, 25},   // slow loads: the queue fills up
      {30, 15, 20, 60, 10, 6},     // almost empty
  };
  Reset(dut);
  Chain(dut);
  long picked = 0, flushes = 0, full = 0;
  for (const Mix& mix : mixes) {
    Reset(dut);
    Queue q;
    Core core;
    Outputs want;
    for (bool& r : core.room) r = true;
    for (int r = 1; r < kRegs; r++) core.free_regs.push_back(r);
    for (uint64_t now = 1; now < 20000; now++) {
      const Inputs in = NextInputs(&core, mix, now);
      Drive(dut, in);
      Clock(dut);                  // now they are in the input registers
      if (now > 1) Compare(dut, want);
      want = Step(&q, in, now);
      Settle(&core, q, want, now);
      for (const Insn& x : want.pick) picked += x.valid;
      flushes += in.flush != 0;
      full += !want.room[0];
    }
  }
  Happened("instructions picked", picked);
  Happened("flushes", flushes);
  Happened("cycles without room", full);
  return Finish(dut, "integer queue");
}
