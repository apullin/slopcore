// Vx8 to Vx64: integer, fixed point, mask and permutation instructions.
// Derived from riscv-arch-test: copyright, licences and changes in generator.h.
#include "generator.h"

using std::string;

namespace {

// ---- values in x registers and immediates ----

void Rs1Edges(Test& t) {
  if (!Suffix(t, "cp_rs1_edges").empty()) Unknown(t);
  for (Int edge : IntEdges()) {
    Params preset;
    preset.rs1 = edge;
    RandomCase(t, BaseLmul(t), preset, {},
               F("cp_rs1_edges (Test source rs1 value = {})", Hex(edge, 64)), Hex(edge, 4));
  }
}

// cr_vs2_rs1_edges, cr_vs2_imm_edges, and with vxrm all of the rounding modes:
// cr_vxrm_vs2_vs1_edges, cr_vxrm_vs2_rs1_edges, cr_vxrm_vs2_imm_edges.
// w..: vs2 is wide. u: the immediate has no sign, which its format says too.
void CrossedWithVs2(Test& t) {
  const bool rounds = Starts(t.coverpoint, "cr_vxrm_");
  const Lines words = Split(t.coverpoint, '_');
  const string other = words[2 + rounds], name = rounds ? "cr_vxrm_vs2_" + other + "_edges"
                                                        : "cr_vs2_" + other + "_edges";
  const string suffix = Suffix(t, name);
  if (!suffix.empty() && suffix != "u" && suffix != "wv" && suffix != "wx" && suffix != "wi" && suffix != "wiu")
    Unknown(t);
  const string width = suffix[0] == 'w' ? "emul2" : "emul1", title = rounds ? name : t.coverpoint;

  std::vector<string> values;
  if (other == "vs1") values = kVectorEdges;
  else if (other == "rs1") for (Int edge : IntEdges()) values.push_back(Str(edge));
  else for (int edge : ImmEdges(!Has(t, kUnsigned))) values.push_back(Str(edge));

  for (const string& vxrm : rounds ? Lines{"rnu", "rne", "rdn", "rod"} : Lines{""})
    for (const string& vs2 : kVectorEdges) {
      Params preset;
      preset.vxrm = vxrm;
      preset.values(kVs2) = EdgeLabel(t, kVs2, vs2, width);
      for (size_t i = 0; i < values.size(); i++) {
        if (other == "vs1") preset.values(kVs1) = EdgeLabel(t, kVs1, values[i], "emul1");
        if (other == "imm") preset.imm = ImmEdges(!Has(t, kUnsigned))[i];
        if (other == "rs1" && !rounds) preset.rs1 = IntEdges()[i];
        Params p = RandomParams(t, 1, preset, other == "vs1" ? Overlaps{{kVs1, kVs2}} : Overlaps{});
        // With vxrm the original draws a random rs1 first and replaces it.
        if (other == "rs1") p.rs1 = IntEdges()[i];
        const string mode = rounds ? "vxrm=" + vxrm + ", " : "";
        WriteCase(t, p, F("{} ({}vs2={}, {}={})", title, mode, vs2, other, values[i]),
                  F("cp_{}_b{}{}_{}", name.substr(3), rounds ? vxrm + "_" : "", vs2, values[i]));
        ReturnRegisters(t, p);
      }
    }
}

void AllImmediates(Test& t) {
  const string suffix = Suffix(t, "cp_imm_5bit");
  if (!suffix.empty() && suffix != "u") Unknown(t);
  const int first = suffix == "u" ? 0 : -16;
  for (int imm = first; imm < first + 32; imm++) {
    Params preset;
    preset.imm = imm;
    RandomCase(t, 1, preset, {}, F("{} (Test imm={})", t.coverpoint, imm), F("imm{}", imm));
  }
}

// The other instructions saturate with the values of the edges already.
void Saturate(Test& t) {
  if (t.instr != "vsmul.vx") return;
  const Int lowest = Int(1) << (t.sew - 1);
  SetValues(t, "vs2_vxsat_1_case", t.sew, {lowest});
  Params preset;
  preset.rs1 = lowest;
  preset.values(kVs2) = "vs2_vxsat_1_case";
  RandomCase(t, 1, preset, {}, "vxsat", "1");
}

// cp_custom_vshift_upperbits_vs1_ones, _rs1_; vshiftn: narrowing. A shift
// ignores all but the lowest bits of the amount.
void ShiftUpperBits(Test& t) {
  const bool narrow = Starts(t.coverpoint, "cp_custom_vshiftn_");
  const string n = narrow ? "n" : "";
  const Operand op = OperandOf(Split(t.coverpoint, '_')[4]);
  if (t.coverpoint != F("cp_custom_vshift{}_upperbits_{}_ones", n, NameOf(op))) Unknown(t);
  const Int ones = (Int(1) << 64) - (narrow ? 2 * t.sew : t.sew);
  Params preset;
  if (op == kVs1) {
    preset.values(kVs1) = F("vs1_shift_upperbits{}_sew{}", n, t.sew);
    SetValues(t, preset.values(kVs1), t.sew, {ones & ((Int(1) << t.sew) - 1)});
  } else {
    preset.rs1 = ones;
  }
  RandomCase(t, 1, preset, {}, F("{} (upper shift bits in {} = ones)", t.coverpoint, NameOf(op)), t.coverpoint);
}

// ---- gathers with indices past the end ----

void IndexTest(Test& t, const char* values, Int index, int lmul, int vl, const string& what, const string& bin) {
  Params preset;
  preset.length = true;
  preset.vl = vl;
  preset.values(kVs1) = F("vs1_index_{}_sew{}", values, t.sew);
  SetValues(t, preset.values(kVs1), t.sew, std::vector<Int>(kVlenMax / t.sew, index));
  RandomCase(t, lmul, preset, {}, bin + " (" + what + ")", bin);
}

void IndexPastVlmax(Test& t) {
  IndexTest(t, "allones", (Int(1) << t.sew) - 1, 1, kNoVl, "vs1 all-ones: index always >= VLMAX",
            "cp_custom_vindexedges_index_ge_vlmax");
}

void IndexPastVl(Test& t) {
  IndexTest(t, "two", 2, 2, 1, "vs1=2, lmul=2: index > VL < VLMAX",
            "cp_custom_vindexedges_index_gt_vl_lt_vlmax");
}

void IndexCorners(Test& t) {
  IndexPastVlmax(t);
  IndexPastVl(t);
}

// ---- others ----

// vcpop.m and so on write rd even if vl is 0.
void WriteRdWithoutElements(Test& t) {
  Params preset;
  preset.length = true;
  preset.vl = 0;
  RandomCase(t, 1, preset, {}, t.coverpoint + " (vstart=vl=0)", t.coverpoint);
}

// A mask is one register, whatever LMUL is.
void MaskIsOneRegister(Test& t) {
  for (int lmul : {1, 2, 4, 8}) {
    Params preset;
    preset.length = true;
    preset.vl = kVlmax;
    RandomCase(t, lmul, preset, {}, F("{} (lmul={})", t.coverpoint, lmul), F("{}_lmul_{}", t.coverpoint, lmul));
  }
}

// cp_custom_vext4_overlapping_vd_vs2: vs2 is the last quarter of vd.
void ExtendOverlap(Test& t) {
  const int factor = NumberIn(Split(t.coverpoint, '_')[2], "vext");
  if (factor < 2 || t.coverpoint != F("cp_custom_vext{}_overlapping_vd_vs2", factor)) Unknown(t);
  for (int lmul = factor; lmul <= 8; lmul *= 2) {
    const int part = lmul / factor;
    Params preset;
    const int vd = preset[kVd] = int(Below(32 / lmul)) * lmul;
    const int vs2 = preset[kVs2] = vd + lmul - part;
    t.v.Allocate(kVd, vd, lmul, true);
    t.v.Allocate(kVs2, vs2, part, true);
    RandomCase(t, lmul, preset, {}, F("{} (lmul={}, vd=v{}, vs2=v{})", t.coverpoint, lmul, vd, vs2),
               F("{}_lmul{}", t.coverpoint, lmul));
  }
}

}  // namespace

const std::vector<Coverpoint> kVxCoverpoints = {
    {"cp_rs1_edges", Rs1Edges},
    {"cr_vs2_rs1_edges", CrossedWithVs2},
    {"cr_vs2_imm_edges", CrossedWithVs2},
    {"cr_vxrm_vs2_", CrossedWithVs2},
    {"cp_imm_5bit", AllImmediates},
    {"cp_csr_vxsat", Saturate},
    {"cp_custom_vshift", ShiftUpperBits},
    {"cp_custom_vindexedges_index_ge_vlmax", IndexPastVlmax},
    {"cp_custom_vindexedges_index_gt_vl_lt_vlmax", IndexPastVl},
    {"cp_custom_vindexCorners", IndexCorners},
    {"cp_custom_gprWriting_vstart_eq_vl", WriteRdWithoutElements},
    {"cp_custom_vmask_write_lmulge1", MaskIsOneRegister},
    {"cp_custom_vext", ExtendOverlap},
};

// The letters of a type are the widths of vd, vs2 and the second source: V is
// SEW, W is 2*SEW, M a mask, X an x register, I an immediate.
const std::vector<Format> kVxFormats = {
    // type, function, operands, that must not overlap, wide, masks, scalars, flags
    {"VVV", Arithmetic, kVV},
    {"WVV", Arithmetic, kVV, {{kVd | kBottom, kVs1}, {kVd | kBottom, kVs2}}, kVd},
    {"VWV", Arithmetic, kVV, {{kVd, kVs2 | kTop}, {kVs1, kVs2}}, kVs2},
    {"WWV", Arithmetic, kVV, {{kVd | kBottom, kVs1}, {kVs1, kVs2}}, kVd | kVs2},
    {"VVVM", Arithmetic, kVV | kMask, {{kVd, kV0}, {kVs1, kV0}, {kVs2, kV0}}},
    {"VVV_ACC", Arithmetic, kVV, {}, 0, 0, 0, kSourceFirst},
    {"WVV_ACC", Arithmetic, kVV, {{kVd, kVs2}, {kVd, kVs1}}, kVd, 0, 0, kSourceFirst},
    {"VVV_SAT", Arithmetic, kVV, {}, 0, 0, 0, kSaturates},
    {"VVVP", Arithmetic, kVV, {{kVd, kVs1}, {kVd, kVs2}}, 0, 0, 0, kKeepsAll},
    {"VCOMPRESS", Arithmetic, kVV, {{kVd, kVs1}, {kVd, kVs2}, {kVs1, kVs2}}, 0, 0, 0, kCompress},

    {"VVX", Arithmetic, kVX},
    {"WVX", Arithmetic, kVX, {{kVd | kBottom, kVs2}}, kVd},
    {"VWX", Arithmetic, kVX, {{kVd, kVs2 | kTop}}, kVs2},
    {"WWX", Arithmetic, kVX, {}, kVd | kVs2},
    {"VVXM", Arithmetic, kVX | kMask, {{kVd, kV0}, {kVs2, kV0}}},
    {"VVX_ACC", Arithmetic, kVX, {}, 0, 0, 0, kSourceFirst},
    {"WVX_ACC", Arithmetic, kVX, {{kVd, kVs2}}, kVd, 0, 0, kSourceFirst},
    {"VVX_SAT", Arithmetic, kVX, {}, 0, 0, 0, kSaturates},
    {"VVXP", Arithmetic, kVX, {{kVd, kVs2}}, 0, 0, 0, kKeepsAll},
    {"VVXP_DOWN", Arithmetic, kVX, {}, 0, 0, 0, kKeepsAll},

    {"VVI", Arithmetic, kVI},
    {"VVIU", Arithmetic, kVI, {}, 0, 0, 0, kUnsigned},
    {"VWI", Arithmetic, kVI, {{kVd, kVs2 | kTop}}, kVs2, 0, 0, kUnsigned},
    {"VVIM", Arithmetic, kVI | kMask, {{kVd, kV0}, {kVs2, kV0}}},
    {"VVI_SAT", Arithmetic, kVI, {}, 0, 0, 0, kSaturates},
    {"VVIP", Arithmetic, kVI, {{kVd, kVs2}}, 0, 0, 0, kUnsigned | kKeepsAll},
    {"VVIP_DOWN", Arithmetic, kVI, {}, 0, 0, 0, kUnsigned | kKeepsAll},

    {"VMVR", Arithmetic, kVd | kVs2, {}, 0, 0, 0, kMoveWhole | kKeepsAll},
    {"VEXT", Arithmetic, kVd | kVs2, {{kVd | kBottom, kVs2}}},
    {"VM", Arithmetic, kVd | kVs2, {{kVd, kVs2}}, 0, kVs2},
    {"VID", Arithmetic, kVd},
    {"VMVVV", Arithmetic, kVd | kVs1},
    {"VMVVX", Arithmetic, kVd | kRs1},
    {"VMVSX", Arithmetic, kVd | kRs1, {}, 0, 0, kVd},
    {"VMVVI", Arithmetic, kVd | kImm},

    {"MMM", MaskResult, kVV, {}, 0, kVV},
    {"MM", MaskResult, kVd | kVs2, {{kVd, kVs2}}, 0, kVd | kVs2},
    {"MVV", MaskResult, kVV, {{kVd, kNotFirst1}, {kVd, kNotFirst2}}, 0, kVd},
    {"MVX", MaskResult, kVX, {{kVd, kNotFirst2}}, 0, kVd},
    {"MVI", MaskResult, kVI, {{kVd, kNotFirst2}}, 0, kVd},
    {"MVVC", MaskResult, kVV, {{kVd, kNotFirst1}, {kVd, kNotFirst2}}, 0, kVd},
    {"MVXC", MaskResult, kVX, {{kVd, kNotFirst2}}, 0, kVd},
    {"MVIC", MaskResult, kVI, {{kVd, kNotFirst2}}, 0, kVd},
    {"MVVM", MaskResult, kVV | kMask, {{kVs2, kV0}, {kVs1, kV0}, {kVd, kNotFirst1}, {kVd, kNotFirst2}}, 0, kVd},
    {"MVXM", MaskResult, kVX | kMask, {{kVs2, kV0}, {kVd, kNotFirst2}}, 0, kVd},
    {"MVIM", MaskResult, kVI | kMask, {{kVs2, kV0}, {kVd, kNotFirst2}}, 0, kVd},

    {"VVSR", Reduction, kVV, {}, 0, 0, kVd | kVs1},
    {"WVWSR", Reduction, kVV, {{kVs2, kVs1}}, kVd | kVs1, 0, kVd | kVs1},

    {"XV", ToScalar, kRd | kVs2},
    {"VMVXS", ToScalar, kRd | kVs2, {}, 0, 0, kVs2},
};
