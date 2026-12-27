// Testbench of the store queue (rtl/ooo/slop_ooo_sq.sv). The reference is
// a list of all stores in program order. For every byte of a load it goes
// back through the older ones until it finds one that writes it. Few
// different addresses, many of them equal but for one bit, and all sizes
// of access, so that everything overlaps with everything.
#include <algorithm>
#include <deque>
#include <vector>

#include "Vslop_ooo_sq_top.h"
#include "ooo_tb.h"

// The size of this build, from sim/Makefile: LANES, ENTRIES, PORTS.
constexpr int kAddrW = 53;
constexpr int kIndexW = ENTRIES > 8 ? 4 : 3;

struct Store {
  bool known = false, has = false;
  uint64_t addr = 0, data = 0;
  uint32_t mask = 0;
};
// The stores in the queue. Store n of the program has place n: index
// n % ENTRIES, lap n / ENTRIES % 2.
struct Queue {
  std::deque<Store> list;
  uint64_t first = 0;            // number of the oldest one
};
struct Load {
  bool valid = false;
  uint64_t before = 0;           // number of the first store after it
  uint64_t addr = 0;
  uint32_t mask = 0;
};
struct Answer {
  bool forward = false, cache = false, wait = false;
  uint64_t data = 0;
};
struct Inputs {
  int add = 0;
  struct { bool valid; uint64_t n, addr, data; uint32_t mask; } sta[PORTS] = {}, std[PORTS] = {};
  bool pop = false, flush = false;
  uint64_t flush_at = 0;
  Load load[PORTS];
};
struct Outputs {
  bool room = false;
  uint64_t next = 0;
  Answer load[PORTS];
};

static uint64_t Place(uint64_t n) { return n % ENTRIES | (n / ENTRIES % 2) << kIndexW; }

static Answer Ask(const Queue& q, const Load& ld) {
  Answer a;
  if (!ld.valid) return a;
  bool ok = true;
  uint32_t found = 0;
  const size_t older = ld.before - q.first;
  for (size_t i = 0; i < older; i++) {
    const Store& s = q.list[i];
    ok = ok && s.known && (s.has || s.addr != ld.addr || !(s.mask & ld.mask));
  }
  for (int b = 0; b < 8; b++)
    for (size_t i = older; i-- > 0 && (ld.mask >> b & 1);) {
      const Store& s = q.list[i];
      if (!s.known || s.addr != ld.addr || !(s.mask >> b & 1)) continue;
      found |= 1u << b;
      a.data |= (s.data >> (8 * b) & 255) << (8 * b);
      break;
    }
  a.forward = ok && found == ld.mask;
  a.cache = ok && !found;
  a.wait = !a.forward && !a.cache;
  return a;
}

static Outputs Step(Queue* q, const Inputs& in) {
  Outputs out;
  for (int p = 0; p < PORTS; p++) out.load[p] = Ask(*q, in.load[p]);
  const size_t before = q->list.size();
  for (int p = 0; p < PORTS; p++) {
    if (in.sta[p].valid) {
      Store& s = q->list[in.sta[p].n - q->first];
      s.known = true;
      s.addr = in.sta[p].addr;
      s.mask = in.sta[p].mask;
    }
    if (in.std[p].valid) {
      Store& s = q->list[in.std[p].n - q->first];
      s.has = true;
      s.data = in.std[p].data;
    }
  }
  if (in.flush) q->list.resize(in.flush_at - q->first);
  else q->list.resize(before + size_t(in.add));
  out.next = Place(q->first + q->list.size());
  // The place that a pop frees counts one cycle later.
  out.room = !in.flush && before + size_t(in.add) + LANES <= ENTRIES;
  if (in.pop) {
    q->list.pop_front();
    q->first++;
  }
  return out;
}

struct Mix {
  unsigned add, address, data, pop, flush, load;
  int addresses;
};

// Addresses that differ in one bit, any of the 53.
static uint64_t Address(const Mix& mix) {
  static const uint64_t base = rng() >> (64 - kAddrW);
  const uint64_t k = Rnd(uint64_t(mix.addresses));
  return k == 0 ? base : base ^ uint64_t(1) << (k * 7 + cycle / 256) % kAddrW;
}
// 1, 2, 4 or 8 bytes, most of them aligned, cut at the end of the word.
static uint32_t Mask() {
  const int size = 1 << Rnd(4);
  const int at = int(Rnd(8)) & (Percent(80) ? ~(size - 1) : ~0);
  return ((1u << size) - 1) << at & 255;
}

static Inputs NextInputs(const Queue& q, const Mix& mix, bool room) {
  Inputs in;
  if (room && Percent(mix.add)) in.add = int(Rnd(LANES + 1));
  // Addresses and data come in any order, also for stores that a flush
  // drops in the same cycle.
  for (int p = 0; p < PORTS; p++)
    for (int what = 0; what < 2; what++) {
      auto& w = what ? in.std[p] : in.sta[p];
      if (!Percent(what ? mix.data : mix.address)) continue;
      std::vector<uint64_t> todo;
      for (size_t i = 0; i < q.list.size(); i++) {
        const uint64_t n = q.first + i;
        if (what ? q.list[i].has : q.list[i].known) continue;
        if (p && (what ? in.std[0] : in.sta[0]).valid && (what ? in.std[0] : in.sta[0]).n == n) continue;
        todo.push_back(n);
      }
      if (todo.empty()) continue;
      w.valid = true;
      w.n = todo[Rnd(todo.size())];
      w.addr = Address(mix);
      w.mask = Mask();
      w.data = rng();
    }
  const size_t size = q.list.size();
  in.pop = size && q.list[0].known && q.list[0].has && Percent(mix.pop);
  if (Percent(mix.flush)) {
    in.flush = true;
    in.flush_at = q.first + in.pop + Rnd(size - in.pop + 1);
  }
  for (Load& ld : in.load) {
    ld.valid = Percent(mix.load);
    ld.before = q.first + (Percent(50) ? size : Rnd(size + 1));
    ld.addr = Address(mix);
    ld.mask = Mask();
  }
  return in;
}

static void Drive(Vslop_ooo_sq_top* dut, const Inputs& in) {
  dut->add_i = 1u << in.add;
  dut->pop_i = in.pop;
  dut->flush_i = in.flush;
  dut->flush_at_i = in.flush ? Place(in.flush_at) : Rnd(2 * ENTRIES);
  for (int p = 0; p < PORTS; p++) {
    Put(dut->sta_valid_i, p, 1, in.sta[p].valid);
    Put(dut->sta_at_i, p * kIndexW, kIndexW, in.sta[p].n % ENTRIES);
    Put(dut->sta_addr_i, p * kAddrW, kAddrW, in.sta[p].addr);
    Put(dut->sta_mask_i, p * 8, 8, in.sta[p].mask);
    Put(dut->std_valid_i, p, 1, in.std[p].valid);
    Put(dut->std_at_i, p * kIndexW, kIndexW, in.std[p].n % ENTRIES);
    Put(dut->std_data_i, p * 64, 64, in.std[p].data);
    Put(dut->ld_valid_i, p, 1, in.load[p].valid);
    Put(dut->ld_at_i, p * (kIndexW + 1), kIndexW + 1, Place(in.load[p].before));
    Put(dut->ld_addr_i, p * kAddrW, kAddrW, in.load[p].addr);
    Put(dut->ld_mask_i, p * 8, 8, in.load[p].mask);
  }
}

int main(int argc, char** argv) {
  VerilatedContext context;
  context.commandArgs(argc, argv);
  auto* dut = new Vslop_ooo_sq_top{&context};
  const Mix mixes[] = {
      {50, 80, 80, 60, 3, 100, 4},    // everything
      {100, 95, 95, 95, 0, 100, 60},  // full speed
      {100, 90, 90, 20, 2, 100, 2},   // full, almost all to one address
      {80, 40, 90, 50, 2, 100, 3},    // addresses come late
      {80, 95, 40, 50, 2, 100, 3},    // data comes late
      {90, 90, 90, 40, 20, 100, 5},   // many flushes
  };
  long forward = 0, cache = 0, wait = 0, joined = 0, flushes = 0, full = 0;
  for (const Mix& mix : mixes) {
    dut->rst_ni = 0;
    Drive(dut, {});
    Clock(dut);
    Clock(dut);
    dut->rst_ni = 1;
    Clock(dut);
    Clock(dut);
    Queue q;
    Outputs want;
    want.room = true;
    for (int i = 0; i < 25000; i++) {
      const Inputs in = NextInputs(q, mix, want.room);
      Drive(dut, in);
      Clock(dut);                     // now they are in the input registers
      if (i > 0) {
        Check("room", 0, dut->room_o, want.room);
        Check("next", 0, dut->next_o, want.next);
        for (int p = 0; p < PORTS; p++) {
          const Answer& a = want.load[p];
          Check("forward", p, Get(dut->ld_forward_o, p, 1), a.forward);
          Check("cache", p, Get(dut->ld_cache_o, p, 1), a.cache);
          Check("wait", p, Get(dut->ld_wait_o, p, 1), a.wait);
          if (a.forward) Check("data", p, Get(dut->ld_data_o, p * 64, 64), a.data);
          forward += a.forward;
          cache += a.cache;
          wait += a.wait;
        }
      }
      // Loads that no single store covers.
      for (const Load& ld : in.load) {
        const Answer a = Ask(q, ld);
        bool one = false;
        for (size_t s = 0; s < ld.before - q.first; s++)
          one = one || (q.list[s].addr == ld.addr && (q.list[s].mask & ld.mask) == ld.mask);
        joined += a.forward && !one;
      }
      want = Step(&q, in);
      flushes += in.flush;
      full += !want.room && !in.flush;
    }
  }
  Happened("loads forwarded", forward);
  Happened("of them from several stores", joined);
  Happened("loads sent to the cache", cache);
  Happened("loads that wait", wait);
  Happened("flushes", flushes);
  Happened("cycles without room", full);
  return Finish(dut, "store queue");
}
