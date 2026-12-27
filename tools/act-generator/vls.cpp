// Vls8 to Vls64: vector loads and stores.
// Derived from riscv-arch-test: copyright, licences and changes in generator.h.
#include <algorithm>
#include <cstdlib>

#include "generator.h"

using std::string;

namespace {

// ---- how a load or a store is written ----

// The index values are random. This brings them into the memory of the test:
// below 2*VLMAX, and aligned to the elements.
Lines LimitIndex(Test& t, const Params& p, Num index_emul, int vl_reg) {
  const int index = p[kVs2], temp = p.temp;
  const string vtype = F("e{}, m{}", t.info.index_eew, LmulFlag(index_emul));
  Lines code = {
      "# Ensure that the data in vs2 is within the range [0, 2*vlmax) and sew-aligned",
      F("vsetvli x{}, x0, e{}, m{}, ta, ma", temp, t.sew, LmulFlag(p.lmul)),
      F("add x{}, x{}, x{}", temp, temp, temp),
  };
  if (p.vl == kVlmax) {
    const int reg = t.x.Take(kNotX0);
    code.push_back(F("vsetvli x{}, x0, {}, tu, mu", reg, vtype));
    t.x.Return(1u << reg);
  } else if (p.vl == kRandomVl) {
    code.push_back(F("vsetvli x0, x{}, {}, tu, mu", vl_reg, vtype));
  } else {
    code.push_back(F("vsetivli x0, {}, {}, tu, mu", p.vl, vtype));
  }
  code.push_back(F("vremu.vx v{}, v{}, x{}", index, index, temp));
  if (Has(t, kStore)) {  // no two elements may overlap
    int shift = 0;
    while (1 << shift < t.sew / 8 * t.info.segments) shift++;
    code.push_back(F("vsll.vi v{}, v{}, {}", index, index, shift));
  } else {
    code.push_back(F("vand.vi v{}, v{}, {}", index, index, -t.sew / 8));
  }
  return code;
}

// A store is checked by loading what it has written into vd.
Code LoadOrStore(Test& t, Params& p) {
  const InstructionInfo& info = t.info;
  const bool store = Has(t, kStore), indexed = Has(t, kIndexed), is_mask = t.format->masks;
  const bool masked = !p.mask.empty() && !info.whole;  // whole registers ignore a mask
  const Operand data = store ? kVs3 : kVd;
  const int eew = info.eew ? info.eew : t.sew;
  const Num emul = is_mask      ? Num(1)
                   : info.whole ? Num(info.whole)
                   : indexed    ? p.lmul
                                : p.lmul * info.eew / t.sew;
  const Num index_emul = p.lmul * info.index_eew / t.sew;

  UseValues(t, p.base);
  if (indexed) UseValues(t, p.values(kVs2));
  UseValues(t, p.values(data));
  Code c;
  if (masked) c.setup = SetMask(t, p);
  if (store) {
    p[kVd] = Choice(t.v.FreeGroups(Whole(emul), info.segments));
    t.v.Allocate(kVd, p[kVd], Whole(emul) * info.segments);
  }

  std::vector<Load> loads = {{data, p.length ? int(kVlmax) : p.vl, eew, Max(emul, 1), info.segments}};
  if (store) loads.push_back({kVd, p.vl, eew, Max(emul, 1), info.segments, true});
  if (indexed) loads.push_back({kVs2, p.vl, info.index_eew, index_emul});
  int vl_reg;
  Add(c.setup, LoadVectors(t, p, loads, &vl_reg));
  if (indexed) Add(c.setup, LimitIndex(t, p, index_emul, vl_reg));
  c.setup.push_back(F("LA (x{}, {})", p[kRs1], p.base));
  if (Has(t, kStrided)) c.setup.push_back(F("LI (x{}, {})", p[kRs2], *p.rs2));
  c.setup.push_back(SetVtype(p, t.sew, vl_reg));
  if (vl_reg >= 0) t.x.Return(1u << vl_reg);

  string address = F(", (x{})", p[kRs1]);
  if (indexed) address += F(", v{}", p[kVs2]);
  if (Has(t, kStrided)) address += F(", x{}", p[kRs2]);
  if (masked) address += ", v0.t";
  c.test = {F("{} v{}", t.instr, p[data]) + address};
  if (store) {
    const string load = info.whole ? F("vl{}re{}.v", info.whole, t.sew) : "vl" + t.instr.substr(2);
    c.test.push_back(F("{} v{}", load, p[kVd]) + address);
  }

  // The check of a group of 8 needs the registers of the index.
  if (store && indexed) t.v.Release(kVs2);
  CheckOptions options;
  options.mask_result = is_mask;
  options.segments = info.segments;
  c.check = CheckVector(t, p, emul, eew, options);
  if (is_mask && p.length) {
    Add(c.check, {
        "# Mask-producing SIGUPD Requires a VLMAX variant of the instruction. But, for vlm.v specifically, the",
        "# spec does not allow the vlm.v variant. So, we fill the VLMAX sigupd with the same value",
    });
    Add(c.check, CheckMaskAtVlmax(t, p));
  }
  if (masked) t.v.Return(1);
  OnlyIfSupported(c, p.lmul, indexed ? info.index_eew : info.eew, info.index_eew);
  return c;
}

// An unordered store must not write to one place twice: the first VLMAX values
// are different modulo 2*VLMAX, for every VLMAX. With 8 bits there are not
// enough values for that. The original makes the data (vs3) in this way too.
std::vector<Int> DifferentValues(int count, int eew, Operand) {
  const Int most = (Int(1) << eew) - 1;
  std::vector<Int> values;
  for (int i = 0; i < count; i++) {
    int bits = 1;
    while (i >> (bits - 1)) bits++;
    Int value = std::min(RandomInt(bits, false), most);
    while (i <= most && std::find(values.begin(), values.end(), value) != values.end())
      value = RandomInt(std::min(bits, eew), false);
    values.push_back(value);
  }
  return values;
}

// ---- coverpoints ----

// cp_rs2_edges_ls_e16: strides of up to two elements, forwards and backwards
void StrideEdges(Test& t) {
  const int eew = NumberIn(Suffix(t, "cp_rs2_edges_ls"), "e");
  if (eew < 8) Unknown(t);
  for (int stride : {-eew / 4, -eew / 8, 0, eew / 8, eew / 4}) {
    Params preset;
    preset.rs2 = stride;
    // Python counts the sign as one of the digits.
    const string value = stride < 0 ? "0x-" + Hex(-stride, 60).substr(2) : Hex(stride, 64);
    RandomCase(t, BaseLmul(t), preset, {}, F("{} (Test source rs2 value = {})", t.coverpoint, value),
               (stride < 0 ? "-" : "") + Hex(std::abs(stride), 4));
  }
}

// The end sew_ge16 of a coverpoint's name: only for SEW >= 16.
bool SewIsEnough(const Test& t, const string& name) {
  const string suffix = Suffix(t, name);
  if (!suffix.empty() && NumberIn(suffix, "sew_ge") < 0) Unknown(t);
  return t.sew >= NumberIn(suffix, "sew_ge");
}

// A mask with only the given bits of the first element.
string FirstMask(Test& t, const string& label, int bits) {
  std::vector<Int> elements(kVlenMax / t.sew, 0);
  elements[0] = bits;
  SetValues(t, label, t.sew, elements);
  return label;
}

void FaultOnlyFirst(Test& t) {
  if (!SewIsEnough(t, "cp_custom_ffLS_update_vl")) return;
  if (t.info.eew * 2 * t.info.segments > 8 * t.sew) Fail(t.instr + ": too many registers for " + t.coverpoint);
  Params preset;
  preset.length = true;
  preset.vl = kVlmax;
  preset.mask = FirstMask(t, "ffLS_update_vl_mask", 1);
  RandomCase(t, 2, preset, kNotTheMask, "ffLS update vl", "");
}

// A load from an address without memory. Element 0 is masked, so there is no
// trap, but vl changes.
void FaultChangesVl(Test& t) {
  if (!Suffix(t, "cp_custom_ffLS").empty()) Unknown(t);
  const int eew = t.info.eew;
  const bool fits = eew * 2 * t.info.segments <= 8 * t.sew;  // with LMUL 2
  Params preset;
  preset.length = true;
  preset.vl = kVlmax;
  preset.mask = FirstMask(t, "ffLS_mask", 2);
  Params p = RandomParams(t, fits ? 2 : 1, preset, kNotTheMask);

  Chunk& chunk = Begin(t);
  const string label = AddCase(t, "", t.coverpoint);
  const Code code = t.format->write(t, p);
  chunk.signature = 1;  // the check of vd is not used
  const int vl = t.x.Take(kNotX0);

  chunk.code = {"#ifdef RVMODEL_ACCESS_FAULT_ADDRESS"};
  // With LMUL 1 a small VLEN has only one element.
  const bool needs_vlen = !fits && eew * 2 > std::max(32, t.sew);
  if (needs_vlen) chunk.code.push_back(F("#ifdef ZVL{}B_SUPPORTED", eew * 2));
  chunk.code.push_back("# Testcase fault-only-first updates vl");
  Add(chunk.code, code.setup);
  Add(chunk.code, {F("LI (x{}, RVMODEL_ACCESS_FAULT_ADDRESS)", p[kRs1]), label});
  Add(chunk.code, code.test);
  Add(chunk.code, {F("csrr x{}, vl", vl), CheckInt(t, vl), "#endif", "#endif"});
  if (needs_vlen) chunk.code.push_back("#endif");
  End(t);
  t.x.Return(1u << vl);
  ReturnRegisters(t, p);
}

// Indices of 64 bits are cut to XLEN, which only RV32 can show.
void TruncatedIndex(Test& t) {
  if (t.info.index_eew != 64) Unknown(t);
}

// cp_custom_indexed_overlap_eew16: every vd that overlaps the index, which is
// in its last registers if it is narrower, and in the same ones otherwise.
void IndexOverlap(Test& t) {
  const int index_eew = t.info.index_eew;
  if (NumberIn(Suffix(t, "cp_custom_indexed_overlap"), "eew") != index_eew || Has(t, kStore)) Unknown(t);
  for (int lmul : {1, 2, 4, 8}) {
    const bool narrow = index_eew < t.sew;
    const int index_emul = lmul * index_eew / t.sew;  // 0: less than a register
    if (index_emul > 8 || (narrow && index_emul < 1)) continue;
    for (int vd = 0; vd < 32; vd += std::max(lmul, index_emul)) {
      const int vs2 = narrow ? vd + lmul - index_emul : vd;
      Params preset;
      preset[kVd] = vd;
      preset[kVs2] = vs2;
      t.v.Allocate(kVd, vd, lmul);
      t.v.Allocate(kVs2, vs2, index_emul, true);
      RandomCase(t, lmul, preset, {}, "Index Register Overlap",
                 narrow ? F("_vd_{}_vs2_{}_lmul{}", vd, vs2, lmul) : F("_v{}_lmul{}", vd, lmul));
    }
  }
}

// EMUL * segments <= 8 holds for the data, not for the index.
void LargestSegments(Test& t) {
  if (!SewIsEnough(t, "cp_custom_indexed_emul_data_only")) return;
  const int segments = t.info.segments, lmul = 8 / segments;
  if ((segments != 2 && segments != 4 && segments != 8) || t.info.index_eew * lmul / t.sew > 8) return;
  RandomCase(t, lmul, {}, {}, "EMUl x NF Constraint Only Applies to Data Register", F("lmul_{}", lmul));
}

// Two elements at the same address, in order.
void SameIndex(Test& t) {
  Params preset;
  preset.length = true;
  preset.vl = 2;
  preset.values(kVs2) = "custom_index_overlap";
  SetValues(t, preset.values(kVs2), t.sew, {0, 0});
  RandomCase(t, 1, preset, {}, "Data Overlap of Index Elements", "zeros");
}

// Whole registers can be loaded and stored with an invalid vtype.
void WholeWithVill(Test& t) {
  Params preset;
  preset.length = true;
  preset.vl = 2;
  Params p = RandomParams(t, 1, preset);
  Chunk& chunk = Begin(t);
  const string label = AddCase(t, "1", t.coverpoint);
  const Code code = t.format->write(t, p);
  const std::vector<int> x = t.x.TakeSome(2, kNotX0);
  // The first line is what the original writes.
  chunk.code = {"# Testcase fault-only-first updates vl", "# Whole Register Load Store (vill=1)"};
  Add(chunk.code, code.setup);
  Add(chunk.code, {"# Force a vector configuration with vill = 1", F("csrr x{}, vl", x[0]),
                   F("csrr x{}, vtype", x[1]), F("LI (x{}, {})", p.temp, Int(1) << 63),
                   F("vsetvl x0, x0, x{}", p.temp), label});
  Add(chunk.code, code.test);
  chunk.code.push_back(F("vsetvl x0, x{}, x{}", x[0], x[1]));
  Add(chunk.code, code.check);
  t.x.Return(x);
  End(t);
  ReturnRegisters(t, p);
}

void WithEveryLmul(Test& t, int first, const char* what) {
  for (int lmul = first; lmul <= 8; lmul *= 2) {
    Params preset;
    preset.length = true;
    preset.vl = kVlmax;
    RandomCase(t, lmul, preset, {}, F("{} lmul={}", what, lmul), F("lmul_{}", lmul));
  }
}

void WholeWithLmul(Test& t) { WithEveryLmul(t, 1, "Whole Register Load/Store"); }

void MaskWithLmul(Test& t) {
  if (t.sew > 8) WithEveryLmul(t, 2, "Mask LS");
}

constexpr unsigned kLoads = kVd | kRs1, kStores = kVs3 | kRs1;

}  // namespace

const std::vector<Coverpoint> kVlsCoverpoints = {
    {"cp_rs2_edges", StrideEdges},
    {"cp_custom_ffLS_update_vl", FaultOnlyFirst},
    {"cp_custom_ffLS", FaultChangesVl},
    {"cp_custom_ls_indexed_truncated", TruncatedIndex},
    {"cp_custom_indexed_overlap", IndexOverlap},
    {"cp_custom_indexed_emul_data_only", LargestSegments},
    {"cp_custom_ordered_index_overlap", SameIndex},
    {"cp_custom_vwholeRegLS_vill", WholeWithVill},
    {"cp_custom_vwholeRegLS_lmul", WholeWithLmul},
    {"cp_custom_maskLS", MaskWithLmul},
};

// US: unit stride, S: strided, OX and UX: indexed, ordered and not, SEG:
// several fields, FF: fault only first, M: a mask, R: whole registers.
const std::vector<Format> kVlsFormats = {
    // type, function, operands, that must not overlap, wide, masks, scalars, flags, elements
    {"VLUS", LoadOrStore, kLoads, {}, 0, 0, 0, kLoad},
    {"VLSEG", LoadOrStore, kLoads, {}, 0, 0, 0, kLoad},
    {"VLSFF", LoadOrStore, kLoads, {}, 0, 0, 0, kLoad},
    {"VLSEGFF", LoadOrStore, kLoads, {}, 0, 0, 0, kLoad},
    {"VLM", LoadOrStore, kLoads, {}, 0, kVd, 0, kLoad},
    {"VLR", LoadOrStore, kLoads, {}, 0, 0, 0, kLoad},
    {"VLS", LoadOrStore, kLoads | kRs2, {}, 0, 0, 0, kLoad | kStrided},
    {"VLSSEG", LoadOrStore, kLoads | kRs2, {}, 0, 0, 0, kLoad | kStrided},
    {"VLOX", LoadOrStore, kLoads | kVs2, {}, 0, 0, 0, kLoad | kIndexed},
    {"VLUX", LoadOrStore, kLoads | kVs2, {}, 0, 0, 0, kLoad | kIndexed},
    {"VLOXSEG", LoadOrStore, kLoads | kVs2, {{kVd, kVs2}}, 0, 0, 0, kLoad | kIndexed},
    {"VLUXSEG", LoadOrStore, kLoads | kVs2, {{kVd, kVs2}}, 0, 0, 0, kLoad | kIndexed},

    {"VSUS", LoadOrStore, kStores, {}, 0, 0, 0, kStore},
    {"VSSEG", LoadOrStore, kStores, {}, 0, 0, 0, kStore},
    {"VSM", LoadOrStore, kStores, {}, 0, kVs3, 0, kStore},
    {"VSR", LoadOrStore, kStores, {}, 0, 0, 0, kStore},
    {"VSS", LoadOrStore, kStores | kRs2, {}, 0, 0, 0, kStore | kStrided},
    {"VSSSEG", LoadOrStore, kStores | kRs2, {}, 0, 0, 0, kStore | kStrided},
    {"VSOX", LoadOrStore, kStores | kVs2, {}, 0, 0, 0, kStore | kIndexed},
    {"VSOXSEG", LoadOrStore, kStores | kVs2, {}, 0, 0, 0, kStore | kIndexed},
    {"VSUX", LoadOrStore, kStores | kVs2, {}, 0, 0, 0, kStore | kIndexed, DifferentValues},
    {"VSUXSEG", LoadOrStore, kStores | kVs2, {}, 0, 0, 0, kStore | kIndexed, DifferentValues},
};
