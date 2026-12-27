// The operands of a vector instruction, their random choice, and the pieces
// that all vector tests consist of (generator.h).
// Derived from riscv-arch-test: copyright, licences and changes in generator.h.
#include <algorithm>
#include <cmath>
#include <regex>

#include "generator.h"

using std::string;

const char kMaskZeros[] = "PresetMask.ZEROS", kMaskOnes[] = "PresetMask.ONES",
           kMaskAllButOne[] = "PresetMask.VLMAX_M1_ONES",
           kMaskHalfAndOne[] = "PresetMask.VLMAX_D2_P1_ONES";

namespace {

const string kMemory = "vector_ls_random_base";  // where loads and stores go

// The LMUL that counts for the registers. Whole register moves, loads and
// stores do not care about the one in vtype.
Num RegisterLmul(const Test& t, Num lmul) {
  if (Has(t, kMoveWhole)) return t.instr[3] - '0';
  if (t.info.whole) return 1;
  return lmul;
}

// Registers of one field of the operand. May be less than 1.
double Emul(const Test& t, Operand op, Num lmul) {
  if ((t.format->masks | t.format->scalars) & op) return 1;
  if (t.info.whole) return t.info.whole;
  return std::max(lmul.value * SizeOf(t, op), 1.0);
}

int Eew(const Test& t, Operand op) {
  return t.format->masks & op ? 1 : int(t.sew * SizeOf(t, op));
}

int Fields(const Test& t, Operand op) {
  return Has(t, kIndexed) && op == kVs2 ? 1 : t.info.segments;
}

// The registers that `side` of a pair in Overlaps stands for.
RegSet Occupied(const Test& t, const Params& p, unsigned side, Num lmul) {
  if (side == kV0) return 1;
  Operand op = Operand(side & kVectors);
  int first = p[op];
  if (first < 0) return 0;

  double smallest = 1;
  if (t.info.extends) smallest = std::min(smallest, t.info.extends);
  if (t.info.eew) smallest = std::min(smallest, double(t.info.eew) / t.sew);
  if (t.info.index_eew) smallest = std::min(smallest, double(t.info.index_eew) / t.sew);
  int part = int(smallest * lmul.value);
  int count = int(std::ceil(SizeOf(t, op) * lmul.value)) * t.info.segments;
  if (t.info.whole) count = t.info.whole;

  int from = 0, to = count;
  if (side == op && (t.format->masks | t.format->scalars) & op) to = 1;
  else if (side & kNotFirst) from = 1;
  else if (side & kTop) from = part;
  else if (side & kBottom) to = count - part;
  // An index counts once per segment here, as in the original, which can go
  // past v31. Nothing else is there.
  RegSet regs = 0;
  for (int r = first + from; r < std::min(first + to, 32); r++) regs |= 1u << r;
  return regs;
}

int TakeVector(Test& t, Operand op, int preset, Num lmul) {
  int emul = int(Emul(t, op, lmul)), fields = Fields(t, op);
  if (preset >= 0) {
    if (preset + emul * fields > 32 || preset % emul)
      Fail(F("{} of {} cannot be v{}", NameOf(op), t.instr, preset));
    return preset;
  }
  // Not taken from the free ones yet: the operands may overlap.
  return Choice(t.v.FreeGroups(std::max(emul, int(lmul.value)), fields));
}

// The order of these choices is that of the suite's generator.
Params TakeRegisters(Test& t, const Params& preset, Num lmul) {
  Params p = preset;
  unsigned needs = t.format->needs;
  for (Operand op : {kVs3, kVs2, kVs1, kVd})
    if (needs & op) p[op] = TakeVector(t, op, preset[op], lmul);
  if (needs & kRs2) {
    if (p[kRs2] < 0) p[kRs2] = t.x.Take(kNotX0);
    if (!p.rs2) {
      int bytes = t.info.eew / 8;
      if (!Has(t, kStrided)) p.rs2 = RandomInt(64);
      else if (Has(t, kStore)) p.rs2 = RandomRange(-2, 3, true) * bytes * t.info.segments;
      else p.rs2 = RandomRange(-2, 3) * bytes;
    }
  }
  if (needs & kRs1) {
    if (p[kRs1] < 0) p[kRs1] = t.x.Take(kNotX0);
    if (p.base.empty() && Has(t, kLoad | kStore)) {
      p.base = kMemory;
      if (!t.values.count(kMemory)) SetRandomValues(t, kMemory, t.sew, kVlenMax / t.sew);
    } else if (!p.rs1) {
      p.rs1 = RandomInt(64);
    }
  }
  if (needs & kRd && p[kRd] < 0) p[kRd] = t.x.Take(kNotX0);
  if (needs & kFs1) {
    if (p[kFs1] < 0) p[kFs1] = t.f.Take();
    if (!p.fs1) p.fs1 = RandomInt(t.sew, false);
  }
  if (needs & kFd && p[kFd] < 0) p[kFd] = t.f.Take();
  return p;
}

string Policy(const Params& p) { return F("{}, {}", p.ta ? "ta" : "tu", p.ma ? "ma" : "mu"); }

// Makes a mask of as many ones as x[count] says. Comparing vid.v with it
// would not do: the result may be tail agnostic whatever vtype says.
Lines SetLowestBits(Test& t, int count) {
  std::vector<int> temps = t.x.TakeSome(2, kNotX0);
  int a = temps[0], b = temps[1], v = t.v.TakeGroup(1);
  t.v.ReturnGroup(v);
  t.x.Return(temps);
  return {
      "# Calculate the mask value by hand: start with a single whole register zeroed out",
      F("vsetvli x{}, x0, e8, m1, ta, ma", a),
      F("vmv.v.i v{}, 0", v),
      "vsetivli x0, 1, e8, m1, tu, ma",
      "# Calculate which bit is the barrier between the ones and zeros",
      F("andi x{}, x{}, 0x7", a, count),
      F("addi x{}, x0, 1", b),
      F("sll x{}, x{}, x{}", a, b, a),
      "# Get something of the form 0b0011111 to prepare for a slideup",
      F("addi x{}, x{}, -1", a, a),
      F("vmv.v.x v{}, x{}", v, a),
      F("vsetvli x{}, x0, e8, m1, ta, ma", a),
      "# Prepare and execute a slide up, filling 0xff",
      F("LI (x{}, 0xff)", a),
      F("vmv.v.x v0, x{}", a),
      F("srli x{}, x{}, 3", a, count),
      F("vslideup.vx v0, v{}, x{}", v, a),
  };
}

// Code that puts p.mask into v0.
Lines MaskCode(Test& t, const Params& p) {
  const int x = p.temp;
  if (p.mask == kMaskZeros)
    return {F("# Set mask value to zero, x{} = VLMAX", x),
            F("vsetvli x{}, x0, e{}, m1, tu, mu", x, t.sew), "vmv.v.i v0, 0"};
  if (p.mask == kMaskOnes)
    return {F("# Set mask value to one, x{} = VLMAX", x),
            F("vsetvli x{}, x0, e{}, m1, tu, mu", x, t.sew),
            "# Sign extension makes the vector all ones", "vmv.v.i v0, -1"};
  if (p.mask == kMaskAllButOne || p.mask == kMaskHalfAndOne) {
    Lines code = {F("# x{} = VLMAX", x),
                  F("vsetvli x{}, x0, e{}, m{}, tu, mu", x, t.sew, LmulFlag(p.lmul))};
    if (p.mask == kMaskAllButOne)
      Add(code, {F("# x{} = VLMAX - 1", x), F("addi x{}, x{}, -1", x, x)});
    else
      Add(code, {F("# x{} = VLMAX / 2", x), F("srli x{}, x{}, 1", x, x),
                 F("# x{} = VLMAX / 2 + 1", x), F("addi x{}, x{}, 1", x, x)});
    Add(code, SetLowestBits(t, x));
    return code;
  }
  UseValues(t, p.mask);
  return {F("# x{} = VLEN", x), F("vsetvli x{}, x0, e8, m8, tu, mu", x), F("LA(x{}, {})", x, p.mask),
          "# Load mask value into v0", F("vlm.v v0, (x{})", x)};
}

// Entries of 8 bytes that a check of `bytes` takes up in the signature.
int SignatureEntries(int bytes) { return (((bytes + 4 + 7) & ~7) + 7) / 8; }

}  // namespace

string VlName(int vl) {
  return vl == kVlmax ? "vlmax" : vl == kRandomVl ? "random" : std::to_string(vl);
}

bool Has(const Test& t, unsigned flag) { return t.format->flags & flag; }

InstructionInfo ReadName(const string& instr, const string& type) {
  static const std::regex segments(R"(v[ls]\w*seg(\d+)\w*.v)"), eew(R"(v[ls]\w*e(\d+)(?:ff)?.v)"),
      index_eew(R"(v\w*ei(\d+).v)"), whole(R"(v[ls](\d)r)");
  auto number = [&instr](const std::regex& pattern, int otherwise) {
    std::smatch match;
    return std::regex_search(instr, match, pattern) ? std::stoi(match[1]) : otherwise;
  };
  InstructionInfo info;
  info.segments = number(segments, 1);
  info.eew = instr == "vlm.v" || instr == "vsm.v" ? 8 : number(eew, 0);
  info.index_eew = number(index_eew, 0);
  info.whole = number(whole, 0);
  if (type == "VEXT") info.extends = 1.0 / (instr.back() - '0');
  return info;
}

Num BaseLmul(const Test& t) {
  if (Has(t, kMoveWhole)) return RegisterLmul(t, 1);
  int eew = t.info.index_eew ? t.info.index_eew : t.info.eew;
  return t.sew < eew ? Num(double(t.sew) / eew) : Num(1);
}

double SizeOf(const Test& t, Operand op) {
  if (t.info.extends && op == kVs2) return t.info.extends;
  if (t.info.index_eew && op == kVs2) return double(t.info.index_eew) / t.sew;
  if (t.info.eew && op & (kVs3 | kVd)) return double(t.info.eew) / t.sew;
  return t.format->wide & op ? 2 : 1;
}

Overlaps KeepApart(const Test& t) {
  Overlaps apart = t.format->apart;
  if (!t.info.index_eew || t.info.index_eew == t.sew) return apart;
  // The index has another EEW than the data. No source may overlap it, and vd
  // only at the lowest part of a wider or the highest part of a narrower one.
  bool vd_is_apart = false;
  for (auto [a, b] : apart) vd_is_apart |= a == kVd && b == kVs2;
  for (Operand source : {kVs1, kVs3})
    if (t.format->needs & source) apart.push_back({kVs2, source});
  if (vd_is_apart) return apart;
  if (t.info.index_eew > t.sew) apart.push_back({kVd, kVs2 | kTop});
  else apart.push_back({kVd | kBottom, kVs2});
  return apart;
}

bool Overlapping(const Test& t, const Params& p, const Overlaps& apart, Num lmul) {
  for (auto [a, b] : apart) {
    if ((a | b) & (kVectors | kV0) ? (Occupied(t, p, a, lmul) & Occupied(t, p, b, lmul)) != 0
                                   : p[Operand(a)] == p[Operand(b)])
      return true;
  }
  return false;
}

Params RandomParams(Test& t, Num wanted_lmul, const Params& preset, const Overlaps& more_apart) {
  const Format& format = *t.format;
  const Num lmul = RegisterLmul(t, wanted_lmul);
  const string name = F("random_{}_{}", preset.length ? "length" : "base", Pad(t.cases, 3));
  Overlaps apart = KeepApart(t);
  apart.insert(apart.end(), more_apart.begin(), more_apart.end());

  Params p = TakeRegisters(t, preset, lmul);
  for (int tries = 0; Overlapping(t, p, apart, lmul); tries++) {
    if (tries == 1000) Fail(F("{} {}: found no registers", t.instr, t.coverpoint));
    for (Operand op : {kRd, kRs1, kRs2})
      if (p[op] != preset[op]) t.x.Return(1u << p[op]);
    for (Operand op : {kFd, kFs1})
      if (p[op] != preset[op]) t.f.Return(1u << p[op]);
    p = TakeRegisters(t, preset, lmul);
  }
  p.lmul = wanted_lmul;

  // "When source and destination registers overlap and have different EEW, the
  // instruction is mask- and tail-agnostic", whatever vtype says.
  if (format.needs & kVd)
    for (Operand source : {kVs1, kVs2})
      p.agnostic |= Eew(t, source) != Eew(t, kVd) && Overlapping(t, p, {{kVd, source}}, lmul);

  for (Operand op : kVectorList) {
    if (!(format.needs & op)) continue;
    if (p[op] != preset[op])
      t.v.Allocate(op, p[op], int(std::ceil(Emul(t, op, lmul))) * Fields(t, op), true);
    if (!p.values(op).empty()) continue;
    p.values(op) = F("{}_{}", NameOf(op), name);
    int eew = int(t.sew * SizeOf(t, op));
    int count = p.length ? int(std::ceil(kVlenMax * lmul.value / t.sew)) : 1;
    if (format.elements) SetValues(t, p.values(op), eew, format.elements(count, eew, op));
    else SetRandomValues(t, p.values(op), eew, count);
  }
  if (format.needs & kImm && !p.imm) p.imm = int(RandomInt(5, !Has(t, kUnsigned)));
  if (Has(t, kFloat) && !p.frm) p.frm = int(RandomRange(0, 4));
  if (format.needs & kMask && p.mask.empty()) {
    p.mask = "maskval_" + name;
    SetRandomValues(t, p.mask, t.sew, kVlenMax / t.sew);
  }
  p.temp = t.x.Take(kNotX0);
  if (p.vl == kNoVl) p.vl = 1;
  return p;
}

void SetValues(Test& t, const string& label, int eew, const std::vector<Int>& elements) {
  auto [old, is_new] = t.values.insert({label, {elements, eew}});
  if (!is_new && (old->second.eew != eew || old->second.elements != elements))
    Fail("two different values for " + label);
}

void SetRandomValues(Test& t, const string& label, int eew, int count) {
  std::vector<Int> elements;
  for (int i = 0; i < count; i++) elements.push_back(RandomInt(eew));
  SetValues(t, label, eew, elements);
}

void UseValues(Test& t, const string& label) {
  auto values = t.values.find(label);
  if (values == t.values.end()) Fail("no values for " + label);
  t.chunk.values.push_back(&*values);
}

string LmulFlag(Num lmul) {
  return lmul < 1 ? F("f{}", int(1 / lmul.value)) : std::to_string(int(lmul.value));
}

Lines LoadVectors(Test& t, const Params& p, const std::vector<Load>& loads, int* vl_reg) {
  // One group per vtype, in the order in which they come up.
  struct Group {
    int vl, sew;
    Num lmul;
    Lines code;
  };
  std::vector<Group> groups;
  auto group = [&groups](int vl, int sew, Num lmul) -> Lines& {
    for (Group& g : groups)
      if (g.vl == vl && g.sew == sew && g.lmul == lmul) return g.code;
    groups.push_back({vl, sew, lmul, {}});
    return groups.back().code;
  };
  for (const Load& load : loads) {
    const int reg = p[load.op], step = Whole(load.lmul);
    if (!load.only_tail) {
      Lines& code = group(load.vl, load.sew, load.lmul);
      code.push_back(F("LA (x{}, {})", p.temp, p.source[__builtin_ctz(load.op)]));
      for (int i = 0; i < load.segments; i++)
        code.push_back(F("vle{}.v v{}, (x{})", load.sew, reg + i * step, p.temp));
    }
    if (load.vl != kVlmax || load.only_tail)  // a known value in the tail
      for (int i = 0; i < load.segments; i++)
        group(kVlmax, load.sew, Max(load.lmul, 1)).push_back(F("vmv.v.i v{}, 0xd", reg + i * step));
  }

  Lines code;
  auto add_groups = [&](auto wanted, const char* set, auto vl_text) {
    for (const Group& g : groups) {
      if (!wanted(g.vl)) continue;
      code.push_back(F("{} x{}, {}, e{}, m{}, tu, mu", set, p.temp, vl_text(g.vl), g.sew, LmulFlag(g.lmul)));
      Add(code, g.code);
    }
  };
  add_groups([](int vl) { return vl == kVlmax; }, "vsetvli", [](int) { return string("x0"); });

  bool is_random = p.vl == kRandomVl;
  for (const Group& g : groups) is_random |= g.vl == kRandomVl;
  *vl_reg = -1;
  if (is_random) {
    const int reg = *vl_reg = t.x.Take(kNotX0);
    Add(code, {
        "# Load vl=random",
        F("LI(x{}, {})", reg, RandomInt(32, false)),
        F("vsetvli x{}, x0, e{}, m{}, tu, mu", p.temp, t.sew, LmulFlag(p.lmul)),
        "# VLMAX should be a power of 2, so taking a remainder is simple",
        F("addi x{}, x{}, -1", p.temp, p.temp),
        F("and x{}, x{}, x{}", reg, reg, p.temp),
        F("ori x{}, x{}, 0x2", reg, reg),
    });
  }
  add_groups([](int vl) { return vl == kRandomVl; }, "vsetvli", [&](int) { return F("x{}", *vl_reg); });
  add_groups([](int vl) { return vl >= 0; }, "vsetivli", [](int vl) { return Str(vl); });
  return code;
}

string SetVtype(const Params& p, int sew, int vl_reg, bool vlmax) {
  bool in_code = !vlmax && p.vl >= 0;
  string vl = vlmax || p.vl == kVlmax ? "x0" : in_code ? Str(p.vl) : F("x{}", vl_reg);
  return F("{} x{}, {}, e{}, m{}, {}", in_code ? "vsetivli" : "vsetvli", p.temp, vl, sew,
           LmulFlag(p.lmul), Policy(p));
}

Lines SetMask(Test& t, const Params& p, bool vd_is_v0) {
  if (!vd_is_v0) t.v.ClaimPlain(1);
  // The original holds a group meanwhile that it does not use. If none is
  // left it takes vd, without a random number.
  const int lmul = Whole(p.lmul);
  const bool one_left = !t.v.FreeGroups(lmul, 1).empty();
  if (!one_left && p[kVd] % lmul) Fail(F("{} {}: no register left for the mask", t.instr, t.coverpoint));
  const int held = one_left ? t.v.TakeGroup(lmul) : -1;
  Lines code = MaskCode(t, p);
  if (one_left) t.v.ReturnGroup(held);
  return code;
}

Lines CheckVector(Test& t, const Params& p, Num lmul, int sew, const CheckOptions& options) {
  const int sig = t.x.sig, link = t.x.link, temp = t.x.temp;
  const int reg = p[kVd];
  const string pointers = F("x{} is the signature ptr, x{} is the link ptr", sig, link);

  if (!p.length) {
    t.chunk.signature += SignatureEntries(sew / 8);
    std::vector<int> v = t.v.TakeSome(2, kNotV0);
    t.v.Return(v);
    return {
        F("# set SEW={}, LMUL=1, VL=1 before signature check", sew),
        F("vsetivli x0, 1, e{}, m1, tu, mu", sew),
        F("# Check if v{} contains the expected result. {}, x{} is a temp reg.", p[kVd], pointers, temp),
        F("# v{} is a temporary register holding the mask of the comparison result and v{} will hold "
          "the signature result, and {} is the SEW", v[1], v[0], sew),
        F("RVTEST_SIGUPD_V({}, x{}, x{}, x{}, v{}, v{}, {}, v{}, {}, {}_str)",
          options.mask_result ? "vmxor.mm" : "vmsne.vv", sig, link, temp, v[0], v[1], sew, reg,
          t.label, t.label),
    };
  }

  const int step = Whole(lmul);
  t.chunk.signature +=
      SignatureEntries(kVlenMax / 8 * (options.mask_result ? 8 : step)) * options.segments;
  std::vector<int> x = t.x.TakeSome(2, kNotX0);
  int v = t.v.TakeGroup(step);
  std::vector<int> m = t.v.TakeSome(3, kNotV0);
  const int vs1 = std::max(p[kVs1], 0);
  Lines code = {
      F("# Check if v{} contains the expected result. {}, x{}, x{}, and x{} are a temp regs.", p[kVd],
        pointers, temp, x[0], x[1]),
      F("# v{} will hold the signature result, v{}, v{}, and v{} are temporary mask registers holding "
        "the masks to aid error detection. v{} was VS1 in the instruction", v, m[2], m[1], m[0], vs1),
      F("# under test and is used to compute the evl for vcompress, v{} is the register holding the "
        "mask for the instruction under test. In order the flags are: mask_producing,", options.mask_reg),
      F("# masked and vcompress. VDSEW={}, signature lmul = {}, a flag for if the destination register "
        "is used as a scalar vector register, and a flag to force the", sew, Max(1, lmul)),
      "# instruction to be tail and mask agnostic.",
  };
  if (options.segments != 1)
    code.push_back(F("# Do this for each segment of the result, incrementing by {} register(s) each time", step));
  for (int i = 0; i < options.segments; i++)
    code.push_back(F("RVTEST_SIGUPD_V_LEN(x{}, x{}, x{}, x{}, x{}, v{}, v{}, v{}, v{}, v{}, v{}, v{}, "
                     "{}, {}, {}, {}, {}, {}, {}, {}, {}_str)",
                     sig, link, temp, x[0], x[1], v, m[2], m[1], m[0], reg + i * step, vs1,
                     options.mask_reg, options.mask_result, !p.mask.empty() && !options.scalar,
                     options.compress, sew, step, options.scalar, p.agnostic, t.label, t.label));
  t.x.Return(x);
  t.v.ReturnGroup(v);
  t.v.Return(m);
  return code;
}

Lines CheckMaskAtVlmax(Test& t, const Params& p) {
  t.chunk.signature += SignatureEntries(kVlenMax);
  return {
      F("# Special SIGUPD variant that stores a mask in SIGRUN mode and no-ops in SELFCHECK mode. x{} is the", t.x.sig),
      F("# signature pointer, x{} is the link register, x{} is a temp register, and v{} is the result of the operation",
        t.x.link, t.x.temp, p[kVd]),
      F("RVTEST_SIGUPD_VLMAX_MASK_PROD(x{}, x{}, x{}, v{})", t.x.sig, t.x.link, t.x.temp, p[kVd]),
  };
}

void OnlyIfSupported(Code& c, Num lmul, int eew, int index_eew) {
  Lines needed;
  if (lmul < 1) needed.push_back(F("defined(TEST_LMUL{}_SUPPORTED)", LmulFlag(lmul)));
  if (eew) Add(needed, {F("(UDB_ELEN >= {})", eew), F("(UDB_SEW_MIN <= {})", eew)});
  if (index_eew) needed.push_back(F("(MAXINDEXEEW >= {})", index_eew));
  if (needed.empty()) return;
  c.setup.insert(c.setup.begin(), "#if " + Join(needed, " && "));
  c.check.push_back("#endif");
}

void SetRounding(Test& t, const Params& p, Code& c) {
  Add(c.setup, {F("fsrmi {}", *p.frm), "fsflagsi 0b00000 # clear all fflags"});
  c.check.insert(c.check.begin(), CheckFlags(t));
  auto end = c.check.end();
  while (end[-1] == "#endif") --end;
  c.check.insert(end, "fsrmi 0x0");
}

Chunk& WriteCase(Test& t, Params& p, const string& what, const string& bin) {
  Begin(t);
  string label = AddCase(t, bin, t.coverpoint);
  Code code = t.format->write(t, p);
  t.chunk.code = {"# Testcase " + what};
  Add(t.chunk.code, code.setup);
  t.chunk.code.push_back(label);
  Add(t.chunk.code, code.test);
  Add(t.chunk.code, code.check);
  return End(t);
}

void ReturnRegisters(Test& t, const Params& p) {
  for (Operand op : {kRs1, kRs2, kRd})
    if (p[op] >= 0) t.x.Return(1u << p[op]);
  t.x.Return(1u << p.temp);
  for (Operand op : {kFs1, kFd})
    if (p[op] >= 0) t.f.Return(1u << p[op]);
  for (Operand op : kVectorList) t.v.Release(op);
  if (t.v.free != kAnyReg) Fail(F("{} {}: a vector register is still in use", t.instr, t.coverpoint));
}

Chunk& RandomCase(Test& t, Num lmul, const Params& preset, const Overlaps& apart, const string& what,
                  const string& bin) {
  Params p = RandomParams(t, lmul, preset, apart);
  Chunk& chunk = WriteCase(t, p, what, bin);
  ReturnRegisters(t, p);
  return chunk;
}
