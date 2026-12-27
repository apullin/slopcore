// The coverpoints that more than one vector suite has (generator.h).
// Derived from riscv-arch-test: copyright, licences and changes in generator.h.
#include <algorithm>
#include <cmath>

#include "generator.h"

using std::string;

string Suffix(const Test& t, const string& name) {
  if (t.coverpoint == name) return "";
  if (!Starts(t.coverpoint, name + "_")) Unknown(t);
  return t.coverpoint.substr(name.size() + 1);
}

int NumberIn(const string& word, const string& before, const string& after) {
  if (word.size() <= before.size() + after.size() || !Starts(word, before) || !Ends(word, after)) return -1;
  string digits = word.substr(before.size(), word.size() - before.size() - after.size());
  return digits.find_first_not_of("0123456789") == string::npos ? std::stoi(digits) : -1;
}

void Unknown(const Test& t) {
  Fail(F("{} {}: unknown coverpoint {}", t.suite, t.instr, t.coverpoint));
}

namespace {

// ---- registers ----

// The register numbers that the end of a coverpoint's name leaves:
// nv0, lte29, emul4.
struct Range {
  int first = 0, last = 31, step = 1;
};
bool Limit(Range& range, const string& word) {
  if (word == "nv0") range.first = 1;
  else if (NumberIn(word, "lte") >= 0) range.last = NumberIn(word, "lte");
  else if (NumberIn(word, "emul") > 0) range.step = NumberIn(word, "emul");
  else return word.empty();
  return true;
}

// cp_vd, cp_vs1, cp_vs2, cp_vs3: every register
void VectorRegister(Test& t) {
  Operand op = OperandOf(Split(t.coverpoint, '_')[1]);
  Range range;
  if (!Limit(range, Suffix(t, F("cp_{}", NameOf(op))))) Unknown(t);
  const char* name = op == kVs3 ? "vd" : NameOf(op);  // so it is in the original
  for (int v = range.first; v <= range.last; v += range.step) {
    Num lmul = BaseLmul(t);
    t.v.Allocate(op, v, Whole(lmul));
    Params preset;
    preset[op] = v;
    RandomCase(t, lmul, preset, {},
               F("cp_{} (Test {} {} = v{})", name, op & (kVd | kVs3) ? "destination" : "source", NameOf(op), v),
               F("cp_{}_b{}", name, v));
  }
}

// cmp_vd_vs2, cmp_vd_vs1_vs2 and so on: the same register for all of them
void SameRegister(Test& t) {
  Range range;
  std::vector<Operand> ops;
  Lines names, words = Split(t.coverpoint, '_');
  bool only_equal_eew = false;
  for (size_t i = 1; i < words.size(); i++) {
    if (words[i][0] == 'v') {
      ops.push_back(OperandOf(words[i]));
      names.push_back(words[i]);
    } else if (words[i] == "eew" && i + 2 < words.size() && words[i + 1] == "eq" && words[i + 2] == "sew") {
      only_equal_eew = true;
      i += 2;
    } else if (NumberIn(words[i], "sew") > 0) {
      if (NumberIn(words[i], "sew") != t.sew) return;
    } else if (!Limit(range, words[i])) {
      Unknown(t);
    }
  }
  if (only_equal_eew && (t.info.index_eew ? t.info.index_eew : t.info.eew) != t.sew) return;

  const Num lmul = BaseLmul(t);
  for (int v = range.first; v <= range.last; v += range.step) {
    Params preset;
    for (Operand op : ops) preset[op] = v;
    if (Overlapping(t, preset, KeepApart(t), lmul)) continue;
    for (Operand op : ops) t.v.Allocate(op, v, Whole(lmul), op != ops[0]);
    RandomCase(t, lmul, preset, {},
               F("cmp_{} (Test {} = v{})", Join(names, "_"), Join(names, " = "), v),
               F("cp_{}_b{}", Join(names, "_"), v));
  }
}

// cp_rd, cp_rs1, cp_rs2
void IntRegister(Test& t) {
  Operand op = OperandOf(Split(t.coverpoint, '_')[1]);
  string suffix = Suffix(t, F("cp_{}", NameOf(op)));
  if (!suffix.empty() && suffix != "nx0") Unknown(t);
  for (int x = suffix == "nx0"; x < 32; x++) {
    Lines moves = t.x.Claim(1u << x);
    Params preset;
    preset[op] = x;
    Chunk& chunk = RandomCase(t, BaseLmul(t), preset, {},
                              F("{} (Test {} {} = x{})", t.coverpoint, op == kRd ? "destination" : "source",
                                NameOf(op), x),
                              F("b{}", x));
    chunk.code.insert(chunk.code.begin(), moves.begin(), moves.end());
  }
}

// ---- values ----

// cp_vd_edges, cp_vs1_edges, cp_vs2_edges
void VectorEdges(Test& t) {
  const Operand op = OperandOf(Split(t.coverpoint, '_')[1]);
  string suffix = Suffix(t, F("cp_{}_edges", NameOf(op)));
  const Lines* edges = &kVectorEdges;
  Params preset;
  preset.vl = 1;
  if (suffix == "f" || suffix == "f_emul2") {
    edges = &FloatEdges();
  } else if (suffix == "ls") {
    edges = &kLoadStoreEdges;
    suffix += "_emul" + LmulFlag(SizeOf(t, op));
  } else if (suffix == "eew1") {
    preset.vl = 8;
  } else if (!suffix.empty() && NumberIn(suffix, "emul") < 0 && NumberIn(suffix, "emulf") < 0) {
    Unknown(t);
  }
  for (const string& edge : *edges) {
    preset.values(op) = EdgeLabel(t, op, edge, suffix);
    RandomCase(t, BaseLmul(t), preset, Has(t, kStore) ? Overlaps{{kVs3, kVs2}} : Overlaps{},
               F("cp_{}_edges (Test source {} value = {})", NameOf(op), NameOf(op), edge),
               F("cp_{}_edges_b{}", NameOf(op), edge));
  }
}

// cr_vs2_vs1_edges
void CrossedEdges(Test& t) {
  struct Variant {
    const char *suffix, *vs2, *vs1;  // of the coverpoint and of the values
  };
  constexpr Variant kVariants[] = {
      {"", "emul1", "emul1"},   {"wv", "emul2", "emul1"},  {"wred", "emul1", "emul2"},
      {"mm", "eew1", "eew1"},   {"f", "f", "f"},           {"fwv", "f_emul2", "f"},
      {"fwred", "f", "f_emul2"}};
  const string suffix = Suffix(t, "cr_vs2_vs1_edges");
  const Variant* variant = nullptr;
  for (const Variant& v : kVariants)
    if (suffix == v.suffix) variant = &v;
  if (!variant) Unknown(t);
  const Lines& edges = suffix[0] == 'f' ? FloatEdges() : kVectorEdges;
  Params preset;
  for (const string& vs2 : edges) {
    preset.values(kVs2) = EdgeLabel(t, kVs2, vs2, variant->vs2);
    for (const string& vs1 : edges) {
      preset.values(kVs1) = EdgeLabel(t, kVs1, vs1, variant->vs1);
      RandomCase(t, 1, preset, {{kVs1, kVs2}, {kVd, kVs1}, {kVd, kVs2}},
                 F("{} (vs2={}, vs1={})", t.coverpoint, vs2, vs1),
                 F("cp_vs2_vs1_edges_b{}_{}", vs2, vs1));
    }
  }
}

// ---- masks, vl and vtype ----

void MaskEdges(Test& t) {
  const string random = "cp_mask_random";
  SetRandomValues(t, random, t.sew, kVlenMax / t.sew);
  for (const string& mask : {string(kMaskOnes), string(kMaskZeros), string(kMaskAllButOne),
                             string(kMaskHalfAndOne), random}) {
    Params preset;
    preset.length = true;
    preset.mask = mask;
    preset.vl = kVlmax;
    preset.ma = RandomRange(0, 1) == 1;
    preset.ta = RandomRange(0, 1) == 1;
    RandomCase(t, BaseLmul(t), preset, kNotTheMask, F("cp_masking_edges (Test v0 = {})", mask),
               F("cp_masking_edges_maskval_{}", mask));
  }
}

// The exponents of LMUL that the end of the name leaves, e.g. e16_emul4max:
// 16-bit data with an EMUL of up to 4. nomask: the instruction has none.
struct LmulRange {
  int first, last;
  bool mask = true;
};
LmulRange Lmuls(const Test& t, const string& name) {
  LmulRange range;
  double most = 8, wider = 1;
  for (const string& word : Split(Suffix(t, name), '_')) {
    int limit = std::max(NumberIn(word, "lmul", "max"), NumberIn(word, "emul", "max"));
    if (word == "nomask") range.mask = false;
    else if (limit > 0) most = limit;
    else if (NumberIn(word, "e") > 0) wider = std::max(1.0, double(NumberIn(word, "e")) / t.sew);
    else if (!word.empty()) Unknown(t);
  }
  range.last = int(std::log2(most / wider));
  range.first = int(std::log2(t.sew)) - 6;  // LMUL >= SEW / ELEN
  return range;
}

// cr_vl_lmul: every LMUL with VL = VLMAX, 1 and a random one
void VlAndLmul(Test& t) {
  const LmulRange range = Lmuls(t, "cr_vl_lmul");
  for (int e = range.first; e <= range.last; e++)
    for (int vl : {int(kVlmax), 1, int(kRandomVl)}) {
      Params preset;
      preset.length = true;
      preset.vl = vl;
      preset.ta = RandomRange(0, 1) == 1;
      preset.ma = RandomRange(0, 1) == 1;
      if (range.mask && RandomRange(0, 1) == 1) preset.mask = kMaskAllButOne;
      const Num lmul = std::pow(2.0, e);
      RandomCase(t, lmul, preset, preset.mask.empty() ? Overlaps{} : kNotTheMask,
                 F("cr_vl_lmul (Test lmul = {}, vl = {})", lmul, VlName(vl)),
                 F("cp_vl_lmul_vl_{}_lmul_{}", VlName(vl), lmul));
    }
}

// cr_vtype_agnostic: what happens to the tail and to masked elements
void Agnostic(Test& t) {
  const LmulRange range = Lmuls(t, "cr_vtype_agnostic");
  for (int ta : {0, 1})
    for (int ma : {0, 1}) {
      Params preset;
      preset.length = true;
      preset.vl = kRandomVl;
      preset.ta = ta;
      preset.ma = ma;
      if (range.mask) preset.mask = kMaskAllButOne;
      const Num lmul = std::pow(2.0, range.first + int(Below(range.last - range.first + 1)));
      RandomCase(t, lmul, preset, kNotTheMask, F("cr_vtype_agnostic (Test vta = {}, vma = {})", ta, ma),
                 F("cp_vtype_agnostic_vta_{}_vma_{}", ta, ma));
    }
}

void VlZero(Test& t) {
  Params preset;
  preset.length = true;
  preset.vl = 0;
  RandomCase(t, BaseLmul(t), preset, {}, "cp_vl_0 (Test vl = 0)", "cp_vl_0");
}

// ---- operands that overlap or are no groups ----

// cp_custom_vdOverlapTopVs2_vd_vs2_lmul4: vs2 is the upper half of a vd of
// twice the width. Btm: vd is the lower half of vs2. all: every such vd, not
// just a random one.
void HalfOverlap(Test& t) {
  const Lines words = Split(t.coverpoint, '_');
  if (words.size() != 6) Unknown(t);
  const Operand source = OperandOf(words[4]);
  const string kind = source == kVs1 ? "verlapTopVs1" : "verlapTopVs2";
  const bool all = Starts(words[2], "all"), top = Ends(words[2], kind);
  const int lmul = NumberIn(words[5], "lmul");
  if (lmul < 1 || (!top && !Ends(words[2], "verlapBtmVs2"))) Unknown(t);

  const int groups = 32 / (2 * lmul), chosen = all ? 0 : int(Below(groups));
  for (int i = chosen; i < (all ? groups : chosen + 1); i++) {
    Params preset;
    const int vd = preset[kVd] = i * 2 * lmul;
    const int vs = preset[source] = top ? vd + lmul : vd;
    Overlaps apart = {{kVs1, kVs2}};
    if (top) apart = {{kVd, source == kVs1 ? kVs2 : kVs1}};
    RandomCase(t, lmul, preset, apart, F("{} (vd=v{}, {}=v{})", t.coverpoint, vd, words[4], vs),
               t.coverpoint + (all ? F("_vd_v{}_{}_v{}", vd, words[4], vs) : ""));
  }
}

// cp_custom_voffgroup_vd_lmul4: an operand of one element may be in any
// register, also in one that no group of LMUL 4 starts with.
void OffGroup(Test& t) {
  const Lines words = Split(t.coverpoint, '_');
  if (words.size() != 5 || NumberIn(words[4], "lmul") < 1) Unknown(t);
  const Operand op = OperandOf(words[3]);
  const int lmul = NumberIn(words[4], "lmul");
  for (int v = 0; v < 32; v++) {
    if (v % lmul == 0) continue;
    t.v.Allocate(op, v, 1);
    Params preset;
    preset.length = true;
    preset.vl = kVlmax;
    preset[op] = v;
    RandomCase(t, lmul, preset, {}, F("{} (lmul={}, {}=v{})", t.coverpoint, lmul, words[3], v),
               F("{}_b{}", t.coverpoint, v));
  }
}

// vd is the mask register.
void OverwriteMask(Test& t) {
  Params preset;
  preset.length = true;
  preset.vl = kVlmax;
  preset[kVd] = 0;
  preset.mask = kMaskOnes;
  t.v.Allocate(kVd, 0, 1);
  RandomCase(t, 1, preset, {{kVs1, kV0}, {kVs2, kV0}}, t.coverpoint + " (vd=v0, mask=ones)", t.coverpoint);
}

// The mask does not hide the scalar element of a reduction.
void MaskedReduction(Test& t) {
  Params preset;
  preset.length = true;
  preset.vl = kVlmax;
  preset.mask = kMaskOnes;
  RandomCase(t, 1, preset, {{kVd, kV0}, {kVs1, kV0}, {kVs2, kV0}},
             t.coverpoint + " (maskval=ones, vl=vlmax)", t.coverpoint);
}

// LMUL 8 would be 16 for the wide operands, but they are only one element.
void WideReduction(Test& t) {
  Params preset;
  preset.length = true;
  RandomCase(t, 8, preset, {}, t.coverpoint + " (lmul=8)", t.coverpoint);
}

}  // namespace

const std::vector<Coverpoint> kCommonCoverpoints = {
    {"cp_vd", VectorRegister},
    {"cp_vs1", VectorRegister},
    {"cp_vs2", VectorRegister},
    {"cp_vs3", VectorRegister},
    {"cmp_v", SameRegister},
    {"cp_rd", IntRegister},
    {"cp_rs1", IntRegister},
    {"cp_rs2", IntRegister},
    {"cp_vd_edges", VectorEdges},
    {"cp_vs1_edges", VectorEdges},
    {"cp_vs2_edges", VectorEdges},
    {"cr_vs2_vs1_edges", CrossedEdges},
    {"cp_masking_edges", MaskEdges},
    {"cr_vl_lmul", VlAndLmul},
    {"cr_vtype_agnostic", Agnostic},
    {"cp_vl_0", VlZero},
    {"cp_custom_vdOverlap", HalfOverlap},
    {"cp_custom_allVdOverlap", HalfOverlap},
    {"cp_custom_voffgroup", OffGroup},
    {"cp_custom_vmask_write_v0_masked", OverwriteMask},
    {"cp_custom_element0Masked", MaskedReduction},
    {"cp_custom_vreductionw_vd_vs1_emul_16", WideReduction},
};
