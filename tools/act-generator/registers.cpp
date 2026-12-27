// Which registers are in use (generator.h).
// Derived from riscv-arch-test: copyright, licences and changes in generator.h.
#include "generator.h"

namespace {

std::vector<int> List(RegSet regs) {
  std::vector<int> list;
  for (int r = 0; r < 32; r++)
    if (regs >> r & 1) list.push_back(r);
  return list;
}

RegSet Regs(int first, int count) { return RegSet(((uint64_t(1) << count) - 1) << first); }

// Places for the temporary register; the link register is the next one. The
// failure handler of the suite knows only these.
constexpr RegSet kTemps = 1u << 4 | 1u << 7 | 1u << 13;
constexpr RegSet kTempsAndLinks = kTemps | kTemps << 1;

}  // namespace

int Registers::Take(RegSet from) {
  int reg = Choice(List(free & from));
  free &= ~(1u << reg);
  return reg;
}

// random.sample, or random.choice for a single one
std::vector<int> Registers::TakeSome(int count, RegSet from) {
  if (count == 1) return {Take(from)};
  std::vector<int> pool = List(free & from), result;
  size_t n = pool.size();
  if (size_t(count) > n) Fail("not enough free registers");
  if (count > 5 || n <= 21) {
    for (int i = 0; i < count; i++) {
      size_t j = Below(n - i);
      result.push_back(pool[j]);
      pool[j] = pool[n - i - 1];
    }
  } else {
    RegSet seen = 0;
    while (result.size() < size_t(count)) {
      int reg = pool[Below(n)];
      if (!(seen >> reg & 1)) result.push_back(reg);
      seen |= 1u << reg;
    }
  }
  for (int reg : result) free &= ~(1u << reg);
  return result;
}

void Registers::ClaimPlain(RegSet regs) {
  if (regs & ~free) Fail(F("register {} is in use", List(regs & ~free)[0]));
  free &= ~regs;
}

void Registers::Return(const std::vector<int>& regs) {
  for (int reg : regs) Return(1u << reg);
}

Lines IntRegisters::Claim(RegSet regs) {
  IntRegisters old = *this;
  bool sig_moves = regs >> sig & 1, data_moves = regs >> data & 1;
  bool temp_moves = regs >> temp & 1 || regs >> link & 1;
  if (sig_moves) Return(1u << sig);
  if (data_moves) Return(1u << data);
  if (temp_moves) Return(1u << temp | 1u << link);
  ClaimPlain(regs);

  Lines code;
  auto move = [&code](int to, int from, const char* what) {
    code.push_back(F("mv x{}, x{} # switch {} register to avoid conflict with test", to, from, what));
  };
  if (sig_moves) {
    sig = Take(~(kTempsAndLinks | 1));
    move(sig, old.sig, "signature pointer");
  }
  if (data_moves) {
    data = Take(~(kTempsAndLinks | 1));
    move(data, old.data, "data pointer");
  }
  if (temp_moves) {
    temp = Take(kTemps & free >> 1);
    link = temp + 1;
    ClaimPlain(1u << link);
    move(temp, old.temp, "temp");
    move(link, old.link, "link pointer");
  }
  return code;
}

void FloatRegisters::Claim(int reg) {
  bool moves = reg == temp;
  if (moves) Return(1u << temp);
  ClaimPlain(1u << reg);
  if (moves) temp = Take(kTemps);
}

// ---- vector registers ----

Operand OperandOf(const std::string& name) {
  for (Operand op : {kVd, kVs1, kVs2, kVs3, kRd, kRs1, kRs2, kFd, kFs1})
    if (name == NameOf(op)) return op;
  Fail("unknown operand " + name);
}

const char* NameOf(Operand op) {
  constexpr const char* kNames[] = {"vd", "vs1", "vs2", "vs3", "rd", "rs1", "rs2", "fd", "fs1"};
  return kNames[__builtin_ctz(op)];
}

std::vector<int> VectorRegisters::FreeGroups(int lmul, int segments) const {
  std::vector<int> groups;
  int width = lmul * segments;
  for (int reg = 0; reg + width <= 32; reg += lmul)
    if (!(Regs(reg, width) & ~free)) groups.push_back(reg);
  return groups;
}

int VectorRegisters::TakeGroup(int lmul, RegSet from) {
  RegSet starts = 0;
  for (int reg : FreeGroups(lmul, 1)) starts |= 1u << reg;
  int first = Take(from & starts);
  ClaimPlain(Regs(first, lmul) & ~(1u << first));
  taken[first] = lmul;
  return first;
}

void VectorRegisters::ReturnGroup(int reg) {
  auto group = taken.find(reg);
  Return(Regs(reg, group == taken.end() ? 1 : group->second));
  if (group != taken.end()) taken.erase(group);
}

void VectorRegisters::Allocate(Operand op, int reg, int count, bool may_overlap) {
  if (reg + count > 32 || (!may_overlap && (Regs(reg, count) & ~free)))
    Fail(F("no place for {} in v{}, {} registers", NameOf(op), reg, count));
  free &= ~Regs(reg, count);
  operand[__builtin_ctz(op)] = {reg, count};
}

void VectorRegisters::Release(Operand op) {
  auto& mine = operand[__builtin_ctz(op)];
  RegSet regs = Regs(mine.first, mine.count);
  mine = {};
  for (const auto& other : operand) regs &= ~Regs(other.first, other.count);
  for (const auto& other : taken) regs &= ~Regs(other.first, other.second);
  Return(regs);
}
