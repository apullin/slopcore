// Testbench of register read, forwarding and ALUs (rtl/ooo/slop_ooo_exec.sv).
// The reference computes every instruction at once on a plain array of
// registers. The testbench starts instructions as the queue would: a
// result of the own pair may be used one cycle after its instruction
// started, one of the other pair after two, one from outside in the cycle
// it comes. Most operands are used at the first moment they may be.
#include <deque>
#include <vector>

#include "Vslop_ooo_exec_top.h"
#include "ooo_tb.h"

// The size of this build, from sim/Makefile: LANES, NEAR (lanes per pair),
// REGS, TAG_W, EXT.
constexpr uint64_t kNever = ~uint64_t(0);

// The order of op_e in slop_ooo_pkg.sv.
enum Op {
  ADD, SUB, ADDW, SUBW, ADD_UW, SH1ADD, SH2ADD, SH3ADD, SH1ADD_UW, SH2ADD_UW, SH3ADD_UW, SLT,
  SLTU, MIN, MINU, MAX, MAXU, AND, OR, XOR, ANDN, ORN, XNOR, COPY_B, SLL, SRL, SRA, ROL, ROR,
  SLL_UW, BEXT, SLLW, SRLW, SRAW, ROLW, RORW, BSET, BCLR, BINV, SEXT_B, SEXT_H, ORC_B, REV8,
  BREV8, CZERO_EQZ, CZERO_NEZ, PACK, PACKH, PACKW, kOps
};

// What the instruction set says.
static uint64_t Golden(int op, uint64_t a, uint64_t b) {
  const int64_t sa = int64_t(a), sb = int64_t(b);
  const uint32_t aw = uint32_t(a), bw = uint32_t(b);
  const int s = int(b & 63), sw = int(b & 31);
  auto word = [](uint32_t v) { return uint64_t(int64_t(int32_t(v))); };
  uint64_t r = 0;
  switch (op) {
    case ADD: return a + b;
    case SUB: return a - b;
    case ADDW: return word(aw + bw);
    case SUBW: return word(aw - bw);
    case ADD_UW: return uint64_t(aw) + b;
    case SH1ADD: return a * 2 + b;
    case SH2ADD: return a * 4 + b;
    case SH3ADD: return a * 8 + b;
    case SH1ADD_UW: return uint64_t(aw) * 2 + b;
    case SH2ADD_UW: return uint64_t(aw) * 4 + b;
    case SH3ADD_UW: return uint64_t(aw) * 8 + b;
    case SLT: return sa < sb;
    case SLTU: return a < b;
    case MIN: return sa < sb ? a : b;
    case MINU: return a < b ? a : b;
    case MAX: return sa > sb ? a : b;
    case MAXU: return a > b ? a : b;
    case AND: return a & b;
    case OR: return a | b;
    case XOR: return a ^ b;
    case ANDN: return a & ~b;
    case ORN: return a | ~b;
    case XNOR: return ~(a ^ b);
    case COPY_B: return b;
    case SLL: return a << s;
    case SRL: return a >> s;
    case SRA: return uint64_t(sa >> s);
    case ROL: return s ? a << s | a >> (64 - s) : a;
    case ROR: return s ? a >> s | a << (64 - s) : a;
    case SLL_UW: return uint64_t(aw) << s;
    case BEXT: return a >> s & 1;
    case SLLW: return word(aw << sw);
    case SRLW: return word(aw >> sw);
    case SRAW: return word(uint32_t(int32_t(aw) >> sw));
    case ROLW: return word(sw ? aw << sw | aw >> (32 - sw) : aw);
    case RORW: return word(sw ? aw >> sw | aw << (32 - sw) : aw);
    case BSET: return a | uint64_t(1) << s;
    case BCLR: return a & ~(uint64_t(1) << s);
    case BINV: return a ^ uint64_t(1) << s;
    case SEXT_B: return uint64_t(int64_t(int8_t(a)));
    case SEXT_H: return uint64_t(int64_t(int16_t(a)));
    case ORC_B:
      for (int i = 0; i < 64; i += 8) r |= (a >> i & 255) ? uint64_t(255) << i : 0;
      return r;
    case REV8:
      for (int i = 0; i < 64; i += 8) r |= (a >> i & 255) << (56 - i);
      return r;
    case BREV8:
      for (int i = 0; i < 64; i++) r |= (a >> i & 1) << (i ^ 7);
      return r;
    case CZERO_EQZ: return b == 0 ? 0 : a;
    case CZERO_NEZ: return b != 0 ? 0 : a;
    case PACK: return b << 32 | aw;
    case PACKH: return (b & 255) << 8 | (a & 255);
    case PACKW: return word(bw << 16 | (aw & 0xffff));
    default: std::abort();
  }
}

struct Insn {
  bool valid = false, use_imm = false;
  int op = 0, src[2] = {0, 0}, dst = 0;
  uint32_t imm = 0;
  uint64_t result = 0;
};
struct Reg {
  uint64_t value = 0;
  uint64_t written = 0;               // cycle in which its instruction started or it came
  uint64_t usable[LANES / NEAR] = {};  // first cycle in which a pair may start a user
  bool outside = false;
};

static Vslop_ooo_exec_top* dut;
static Reg regs[REGS];
static std::deque<std::vector<Insn>> on_the_way;  // started, result not compared yet
// How often an operand was used so many cycles after its instruction
// started: own pair, other pair, outside; the last column is 5 and more.
static long used_after[3][6];

static uint64_t Value() {
  static const uint64_t edges[] = {0, 1, ~0ULL, 1ULL << 63, ~0ULL >> 1, 1ULL << 31, 1ULL << 32,
      0xFFFFFFFFULL, 0x7FFFFFFFULL, 0xFFFFFFFF80000000ULL, 63, 64, 31, 32, 0x80, 0x8000};
  switch (Rnd(4)) {
    case 0: return edges[Rnd(sizeof edges / sizeof *edges)];
    case 1: return rng() >> Rnd(64);
    default: return rng();
  }
}

// A register that nothing on its way writes any more.
static int FreeReg(uint64_t now) {
  for (;;) {
    const int r = 1 + int(Rnd(REGS - 1));
    if (regs[r].written + 4 < now) return r;
  }
}

static void Cycle(uint64_t now, std::vector<Insn> start, const std::vector<int>& come) {
  start.resize(LANES);
  for (int e = 0; e < EXT; e++) {
    const int r = e < int(come.size()) ? come[size_t(e)] : 0;
    Put(dut->ext_dst_i, e * TAG_W, TAG_W, uint64_t(r));
    Put(dut->ext_data_i, e * 64, 64, r ? regs[r].value : rng());
  }
  for (int l = 0; l < LANES; l++) {
    Insn& x = start[size_t(l)];
    if (x.valid) {
      uint64_t v[2];
      for (int s = 0; s < 2; s++) {
        const Reg& r = regs[x.src[s]];
        v[s] = x.src[s] ? r.value : 0;
        if (x.src[s] && !(s && x.use_imm)) {
          const uint64_t d = now - r.written;
          const int from = r.outside ? 2 : r.usable[l / NEAR] == r.written + 1 ? 0 : 1;
          used_after[from][d < 5 ? d : 5]++;
        }
      }
      if (x.use_imm) v[1] = uint64_t(int64_t(int32_t(x.imm)));
      x.result = Golden(x.op, v[0], v[1]);
    }
    Put(dut->valid_i, l, 1, x.valid);
    Put(dut->op_i, l * 6, 6, x.valid ? uint64_t(x.op) : Rnd(64));
    for (int s = 0; s < 2; s++)
      Put(dut->src_i, (2 * l + s) * TAG_W, TAG_W, x.valid ? uint64_t(x.src[s]) : Rnd(REGS));
    Put(dut->dst_i, l * TAG_W, TAG_W, x.valid ? uint64_t(x.dst) : Rnd(REGS));
    Put(dut->use_imm_i, l, 1, x.use_imm);
    Put(dut->imm_i, l * 32, 32, x.imm);
  }
  // Only now: nobody uses a result in the cycle in which it starts.
  for (int l = 0; l < LANES; l++) {
    const Insn& x = start[size_t(l)];
    if (!x.valid || !x.dst) continue;
    Reg& r = regs[x.dst];
    r.value = x.result;
    r.written = now;
    r.outside = false;
    for (int p = 0; p < LANES / NEAR; p++) r.usable[p] = now + 1 + (p != l / NEAR);
  }
  on_the_way.push_back(start);
  Clock(dut);
  // Started here: input registers. Then READ, ALU, result register.
  if (on_the_way.size() < 3) return;
  const std::vector<Insn>& done = on_the_way.front();
  for (int l = 0; l < LANES; l++) {
    const Insn& x = done[size_t(l)];
    Check("valid", l, Get(dut->res_valid_o, l, 1), x.valid);
    if (!x.valid) continue;
    Check("dst", l, Get(dut->res_dst_o, l * TAG_W, TAG_W), uint64_t(x.dst));
    Check("result of op", x.op, Get(dut->res_data_o, l * 64, 64), x.result);
  }
  on_the_way.pop_front();
}

static int Outside(uint64_t now, uint64_t value) {
  const int r = FreeReg(now);
  regs[r].value = value;
  regs[r].written = now;
  regs[r].outside = true;
  for (uint64_t& u : regs[r].usable) u = now;
  return r;
}

int main(int argc, char** argv) {
  VerilatedContext context;
  context.commandArgs(argc, argv);
  dut = new Vslop_ooo_exec_top{&context};
  dut->rst_ni = 0;
  uint64_t now = 10;
  for (int i = 0; i < 3; i++) Cycle(now++, {}, {});
  dut->rst_ni = 1;
  for (int i = 0; i < 3; i++) Cycle(now++, {}, {});

  // Every register written once, by a lane and from outside.
  for (int from_lane = 0; from_lane < 2; from_lane++)
    for (int r = 1; r < REGS; r++) {
      Insn x;
      if (from_lane) {
        x = {true, true, ADD, {0, 0}, r, uint32_t(rng()), 0};
        Cycle(now, {x}, {});
      } else {
        regs[r].value = rng();
        regs[r].written = now;
        regs[r].outside = true;
        Cycle(now, {}, {r});
      }
      now++;
    }
  now += 5;
  for (int i = 0; i < 5; i++) Cycle(now++, {}, {});

  // Every operation with pairs of hard operands.
  for (int op = 0; op < kOps; op++)
    for (int i = 0; i < 150; i += LANES) {
      const int a = Outside(now, Value()), b = Outside(now, Value());
      std::vector<Insn> start;
      for (int l = 0; l < LANES; l++)
        start.push_back({true, l == 1 && i % 8 == 0, op, {a, b}, 0, uint32_t(Value()), 0});
      if (a != b) Cycle(now, start, {a, b});
      now++;
    }
  // All together, with long chains.
  std::vector<int> recent;
  for (int phase = 0; phase < 4; phase++) {
    const unsigned busy = phase & 1 ? 95 : 50, late = phase & 2 ? 50 : 10;
    for (int i = 0; i < 12000; i++, now++) {
      std::vector<int> come;
      std::vector<Insn> start(LANES);
      for (int e = 0; e < EXT; e++)
        if (Percent(20)) {
          come.push_back(Outside(now, Value()));
          recent.push_back(come.back());
        }
      if (recent.size() > 24) recent.erase(recent.begin(), recent.end() - 24);
      std::vector<int> made;
      for (int l = 0; l < LANES; l++) {
        if (!Percent(busy)) continue;
        Insn& x = start[size_t(l)];
        x.valid = true;
        x.op = int(Rnd(kOps));
        x.use_imm = Percent(25);
        x.imm = uint32_t(Value());
        for (int& s : x.src) {
          // The newest one that this pair may use, or any older one.
          for (size_t k = recent.size(); k-- > 0;)
            if (regs[recent[k]].usable[l / NEAR] <= now && !Percent(late)) {
              s = recent[k];
              break;
            }
          if (!s && Percent(70)) {
            const int r = 1 + int(Rnd(REGS - 1));
            if (regs[r].usable[l / NEAR] <= now) s = r;
          }
        }
        if (Percent(90)) {
          x.dst = FreeReg(now);
          regs[x.dst].written = now;   // taken
          for (uint64_t& u : regs[x.dst].usable) u = kNever;
          made.push_back(x.dst);
        }
      }
      Cycle(now, start, come);
      recent.insert(recent.end(), made.begin(), made.end());
    }
  }
  // Nothing is worth anything if some way to an operand was never taken.
  for (int from = 0; from < 3; from++)
    for (int d = from == 0 ? 1 : from == 1 ? 2 : 0; d < 6 && (from != 1 || LANES > NEAR); d++)
      Check("operand never used after n cycles, n =", d, used_after[from][d] > 0, 1);
  return Finish(dut, "register read and ALUs");
}
