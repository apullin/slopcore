// Vf32 and Vf64: vector floating point.
// Derived from riscv-arch-test: copyright, licences and changes in generator.h.
#include <algorithm>
#include <cmath>

#include "generator.h"
#include "privileged.h"

using std::string;

namespace {

Int Bits(const Test& t, uint32_t f32, uint64_t f64) { return t.sew == 32 ? Int(f32) : Int(f64); }

// Puts code between the setup of the last test case and its label.
void InsertBeforeTest(Test& t, Chunk& chunk, const Lines& code) {
  auto label = std::find(chunk.code.begin(), chunk.code.end(), t.label + ":");
  chunk.code.insert(label, code.begin(), code.end());
}

// A test with this value in vs2.
void TestValue(Test& t, const string& label, Int value, const string& what, const string& bin,
                 Params preset = {}, const Overlaps& apart = {}) {
  SetValues(t, label, int(t.sew * SizeOf(t, kVs2)), {value});
  preset.values(kVs2) = label;
  RandomCase(t, 1, preset, apart, what, bin);
}

// ---- f registers, frm and fflags ----

// cp_fd, cp_fs1
void FloatRegister(Test& t) {
  const Operand op = OperandOf(t.coverpoint.substr(3));
  for (int f = 0; f < 32; f++) {
    t.f.Claim(f);
    Params preset;
    preset[op] = f;
    RandomCase(t, BaseLmul(t), preset, {},
               F("{} (Test {} {} = f{})", t.coverpoint, op == kFd ? "destination" : "source", NameOf(op), f),
               F("b{}", f));
  }
}

void Fs1Edges(Test& t) {
  if (Suffix(t, "cp_fs1_edges") != "v") Unknown(t);
  for (const string& edge : FloatEdges()) {
    Params preset;
    preset.fs1 = FloatEdge(edge, t.sew);
    RandomCase(t, BaseLmul(t), preset, {},
               F("{} (Test source fs1 value = {} ({}))", t.coverpoint, Hex(*preset.fs1, t.sew), edge), edge);
  }
}

// _wf: vs2 is wide.
void CrossedWithFs1(Test& t) {
  const string suffix = Suffix(t, "cr_vs2_fs1_edges");
  if (!suffix.empty() && suffix != "wf") Unknown(t);
  for (const string& vs2 : FloatEdges()) {
    Params preset;
    preset.values(kVs2) = EdgeLabel(t, kVs2, vs2, suffix.empty() ? "f" : "f_emul2");
    for (const string& fs1 : FloatEdges()) {
      preset.fs1 = FloatEdge(fs1, t.sew);
      RandomCase(t, 1, preset, {{kVd, kVs2}}, F("{} (vs2={}, fs1={})", t.coverpoint, vs2, fs1),
                 F("cp_vs2_fs1_edges_b{}_{}", vs2, fs1));
    }
  }
}

void RoundingModes(Test& t) {
  if (Suffix(t, "cp_csr_frm") != "v") Unknown(t);
  const Lines names = {"rne", "rtz", "rdn", "rup", "rmm"};
  for (int frm = 0; frm < 5; frm++) {
    Params preset;
    preset.frm = frm;
    RandomCase(t, BaseLmul(t), preset, {}, F("{} (Test dynamic frm, fcsr.frm = {})", t.coverpoint, frm),
               names[frm]);
  }
}

// cp_csr_fflags_vdon: the flags are set before the instruction. The letters
// say which: inValid, Divide by zero, Overflow, Underflow, iNexact.
void FlagsAlreadySet(Test& t) {
  if (t.instr == "vfmacc.vf" || t.instr == "vfnmacc.vf" || t.instr == "vfmsac.vf" || t.instr == "vfnmsac.vf") {
    // Nothing else makes these underflow.
    Params preset;
    preset.values(kVs2) = EdgeLabel(t, kVs2, "min_subnorm", "f");
    preset.values(kVd) = EdgeLabel(t, kVd, "pos0", "f");
    preset.fs1 = FloatEdge("min_subnorm", t.sew);
    RandomCase(t, BaseLmul(t), preset, {{kVd, kVs2}}, "fflags hardcoded test", "underflow");
  }
  const string kFlags = "vdoun";
  string flags = "00000";
  for (char c : Suffix(t, "cp_csr_fflags")) {
    if (kFlags.find(c) == string::npos) Unknown(t);
    flags[kFlags.find(c)] = '1';
  }
  Chunk& chunk = RandomCase(t, BaseLmul(t), {}, {}, F("{} (fflags = {})", t.coverpoint, flags), "b" + flags);
  InsertBeforeTest(t, chunk, {F("csrsi fcsr, 0b{} # set fflags", flags)});
}

// The original writes nothing for these: the other tests reach the flags.
void NoTests(Test&) {}

// The flags of a masked element stay clear: 0 would set DZ.
void InactiveFlags(Test& t) {
  if (t.instr != "vfrsqrt7.v") Unknown(t);
  TestValue(t, F("custom_flag_one_sew{}", t.sew), FloatEdge("pos1", t.sew),
            t.coverpoint + " spacer (clears stale fcsr)", "spacer");
  Params preset;
  preset.mask = kMaskZeros;
  TestValue(t, F("custom_flag_zero_sew{}", t.sew), 0, t.coverpoint + " (vfrsqrt7.v vs2=0, masked)", "masked",
            preset, {{kVs2, kV0}, {kVd, kV0}});
}

// Writing an f register makes mstatus.FS dirty.
void MakesStateDirty(Test& t) {
  Params preset;
  preset.values(kVs2) = t.coverpoint + "_pos1";
  SetValues(t, preset.values(kVs2), t.sew, {FloatEdge("pos1", t.sew)});
  Params p = RandomParams(t, 1, preset);
  Chunk& chunk = WriteCase(t, p, "", "");
  chunk.code[0] = F("# {} (FS=Clean pre-instruction)", t.coverpoint);
  const string x = F("x{}", p.temp);
  InsertBeforeTest(t, chunk, {"# Clear mstatus.fs", F("li {}, 0x6000", x), TsbiCall("csrc mstatus, " + x),
                              "# Set mstatus.fs = clean", F("li {}, 0x4000", x), TsbiCall("csrs mstatus, " + x)});
  ReturnRegisters(t, p);
}

// ---- special values in vs2 ----

struct Input {
  const char* bin;
  uint32_t f32;
  uint64_t f64;
  bool sets_flags = false;
  const char* what = "";
};

void NanInput(Test& t) {
  constexpr Input kInputs[] = {{"sNaN", 0x7fa00000, 0x7ff0000000000001}, {"qNaN", 0x7fc00000, 0x7ff8000000000000}};
  const bool wide = t.sew * SizeOf(t, kVs2) == 64;
  for (const Input& i : kInputs)
    TestValue(t, F("cp_custom_vfp_NaN_input_{}", i.bin), wide ? Int(i.f64) : Int(i.f32),
              F("NaN Input: {}", i.bin), i.bin, {}, {{kVs2, kVs1}});
}

void Classes(Test& t) {
  constexpr Input kInputs[] = {
      {"neg_inf", 0xff800000, 0xfff0000000000000},       {"neg_normal", 0xbf800000, 0xbff0000000000000},
      {"neg_subnormal", 0x80000001, 0x8000000000000001}, {"neg_zero", 0x80000000, 0x8000000000000000},
      {"pos_zero", 0x00000000, 0x0000000000000000},      {"pos_subnormal", 0x00000001, 0x0000000000000001},
      {"pos_normal", 0x3f800000, 0x3ff0000000000000},    {"pos_inf", 0x7f800000, 0x7ff0000000000000},
      {"sNaN", 0x7f800001, 0x7ff0000000000001},          {"qNaN", 0x7fc00000, 0x7ff8000000000000}};
  for (const Input& i : kInputs)
    TestValue(t, F("{}_{}", t.coverpoint, i.bin), Bits(t, i.f32, i.f64), F("{} ({})", t.coverpoint, i.bin), i.bin);
}

// All 128 entries of the tables of vfrec7.v and vfrsqrt7.v. The index is the
// top of the significand, for vfrsqrt7.v after the lowest bit of the exponent.
void EstimateTable(Test& t) {
  const int fraction = t.sew == 32 ? 23 : 52, index_bits = Starts(t.coverpoint, "cp_custom_FpRecS") ? 6 : 7;
  const Int two = Bits(t, 0x40000000, 0x4000000000000000);
  for (int i = 0; i < 128; i++) {
    const string sig = "sig" + Pad(i, 3);
    TestValue(t, t.coverpoint + "_" + sig, two | Int(i) << (fraction - index_bits),
              F("{} (sig={})", t.coverpoint, Pad(i, 3)), sig);
  }
}

// After an input that sets flags comes one that does not: the check reads
// fcsr, and old flags would stay in it.
void EstimateFlags(Test& t, const std::vector<Input>& inputs, Int no_flags) {
  // The name of the spacer is the same for both instructions.
  const string spacer = "cp_custom_FpRecSqrtEst_flag_edges_spacer";
  for (const Input& i : inputs) {
    const string what = *i.what ? F("{} ({})", i.bin, i.what) : i.bin;
    TestValue(t, F("{}_{}", t.coverpoint, i.bin), Bits(t, i.f32, i.f64), F("{} ({})", t.coverpoint, what), i.bin);
    if (i.sets_flags)
      TestValue(t, spacer, no_flags, F("{} (spacer after {})", t.coverpoint, what), F("{}_spacer", i.bin));
  }
}

void RootEstimateFlags(Test& t) {
  EstimateFlags(t, {{"neg_finite", 0xbf800000, 0xbff0000000000000, true, "-1.0"},
                    {"neg_inf", 0xff800000, 0xfff0000000000000, true, "-Inf"},
                    {"neg_zero", 0x80000000, 0x8000000000000000, true, "-0.0"},
                    {"pos_zero", 0x00000000, 0x0000000000000000, true, "+0.0"},
                    {"pos_inf", 0x7f800000, 0x7ff0000000000000, false, "+Inf"},
                    {"pos_finite", 0x3f800000, 0x3ff0000000000000, false, "+1.0"},
                    {"qNaN", 0x7fc00000, 0x7ff8000000000000, false, "canonical"},
                    {"sNaN", 0x7f800001, 0x7ff0000000000001, true}},
                FloatEdge("posinfinity", t.sew));
}

void ReciprocalEstimateFlags(Test& t) {
  EstimateFlags(t, {{"neg_inf", 0xff800000, 0xfff0000000000000},
                    {"neg_sub_tiny", 0x80000001, 0x8000000000000001, true},
                    {"neg_sub_big", 0x807fffff, 0x800fffffffffffff},
                    {"neg_norm_small", 0xbf800000, 0xbff0000000000000},
                    {"neg_norm_big", 0xff7fffff, 0xffefffffffffffff},
                    {"neg_zero", 0x80000000, 0x8000000000000000, true},
                    {"pos_inf", 0x7f800000, 0x7ff0000000000000},
                    {"pos_sub_tiny", 0x00000001, 0x0000000000000001, true},
                    {"pos_sub_big", 0x007fffff, 0x000fffffffffffff},
                    {"pos_norm_small", 0x3f800000, 0x3ff0000000000000},
                    {"pos_norm_big", 0x7f7fffff, 0x7fefffffffffffff},
                    {"pos_zero", 0x00000000, 0x0000000000000000, true},
                    {"qNaN", 0x7fc00000, 0x7ff8000000000000},
                    {"sNaN", 0x7fa00000, 0x7ff0000000000001, true}},
                FloatEdge("neginfinity", t.sew));
}

// cp_custom_vfncvt_rup_overflow, cp_custom_vfncvt_rod_overflow: numbers that
// are too large for the narrow type.
void NarrowingOverflow(Test& t) {
  if (t.sew != 32) return;
  const bool rup = Ends(t.coverpoint, "rup_overflow");
  if (!rup && !Ends(t.coverpoint, "rod_overflow")) Unknown(t);
  if (t.instr != "vfncvt.f.f.w" && t.instr != "vfncvt.rod.f.f.w") Unknown(t);
  struct Value {
    const char* bin;
    uint64_t bits;
  };
  for (const Value& v : {Value{"positive_overflow", 0x47f0000000000000},
                         Value{"negative_overflow", 0xc7f0000000000000}}) {
    Params preset;
    if (rup) preset.frm = 3;
    TestValue(t, F("{}_{}", t.coverpoint, v.bin), v.bits, F("{} ({}{})", t.coverpoint, v.bin, rup ? ", frm=RUP" : ""),
              v.bin, preset);
  }
}

// ---- reductions ----

// maxNorm - maxNorm + 1 is 1 in this order; in another one it may be 0.
void OrderedSum(Test& t) {
  Params preset;
  preset.length = true;
  preset.vl = 2;
  preset.values(kVs1) = t.coverpoint + "_maxnorm";
  SetValues(t, preset.values(kVs1), t.sew, {Bits(t, 0x7f7fffff, 0x7fefffffffffffff)});
  preset.values(kVs2) = t.coverpoint + "_negmaxnorm_small";
  SetValues(t, preset.values(kVs2), t.sew, {FloatEdge("negmaxnorm", t.sew), FloatEdge("pos1", t.sew)});
  RandomCase(t, 2, preset, {}, t.coverpoint + " (maxNorm + (-maxNorm) + small)", "ordered_sum");
}

// Without elements the result is vs1[0] as it is, also a NaN.
void ReductionOfNothing(Test& t) {
  const int sew = int(t.sew * SizeOf(t, kVs1));
  Params preset;
  preset.vl = 0;
  preset.values(kVs1) = F("{}_sew{}", t.coverpoint, sew);
  SetValues(t, preset.values(kVs1), sew, {FloatEdge("canonicalQNaN", sew)});
  RandomCase(t, 1, preset, {}, F("{} ({}, vl=0, vs1[0]=qNaN retained)", t.coverpoint, t.instr), "vl0_qnan");
}

// n numbers >= 0 with this sum: the distances between random points.
std::vector<Int> Parts(Int sum, int n) {
  std::vector<Int> points = {0, sum};
  for (int i = 1; i < n; i++) points.push_back(RandomRange(0, sum));
  std::sort(points.begin(), points.end());
  std::vector<Int> parts;
  for (size_t i = 1; i < points.size(); i++) parts.push_back(points[i] - points[i - 1]);
  return parts;
}

Int IntToFloat(Int v, int bits) {
  if (v == 0) return 0;
  const int fraction = bits == 32 ? 23 : 52, bias = bits == 32 ? 127 : 1023;
  const Int sign = v < 0 ? Int(1) << (bits - 1) : 0;
  if (v < 0) v = -v;
  int exponent = 0;
  while (v >> (exponent + 1)) exponent++;
  const Int one = Int(1) << fraction;
  return sign | Int(bias + exponent) << fraction | ((v << (fraction - exponent)) & (one - 1));
}

// An unordered sum may be rounded in any order. These numbers are integers so
// small that no partial sum is rounded.
std::vector<Int> ExactSum(int count, int eew, Operand op) {
  const Int exact = Int(1) << (eew == 32 ? 24 : 53);
  std::vector<Int> numbers;
  if (op == kVs1) {
    numbers.assign(count, 0);
    numbers[0] = RandomRange(-exact / 4, exact / 4);
  } else if (count == 1) {
    return {RandomInt(eew)};
  } else {
    const Int negative = RandomRange(exact / 2, exact * 3 / 4), positive = RandomRange(exact / 2, exact * 3 / 4);
    for (Int part : Parts(negative, (count + 1) / 2)) numbers.push_back(-part);
    for (Int part : Parts(positive, count / 2)) numbers.push_back(part);
    Shuffle(numbers);
  }
  for (Int& n : numbers) n = IntToFloat(n, eew);
  return numbers;
}

// ---- moves of one element ----

// cp_custom_fmv_sf_vd_all_lmul, cp_custom_fmv_fs_vs2_all_lmul: any register,
// whatever LMUL is.
void MoveAnyLmul(Test& t) {
  const Operand op = OperandOf(Split(t.coverpoint, '_')[4]);
  for (int e : {0, 1, 2, 3, -1}) {
    if (e < 0 && t.sew == 64) continue;
    const Num lmul = std::pow(2.0, e);
    for (int v = e ? 1 : 0; v < (e ? 2 : 32); v++) {
      t.v.Allocate(op, v, 1);
      Params preset;
      preset[op] = v;
      RandomCase(t, lmul, preset, {}, F("{} ({}=v{}, lmul={})", t.coverpoint, NameOf(op), v, lmul),
                 F("{}{}_lmul{}", NameOf(op), v, lmul));
    }
  }
}

}  // namespace

const std::vector<Coverpoint> kVfCoverpoints = {
    {"cp_fd", FloatRegister},
    {"cp_fs1", FloatRegister},
    {"cp_fs1_edges", Fs1Edges},
    {"cr_vs2_fs1_edges", CrossedWithFs1},
    {"cp_csr_frm", RoundingModes},
    {"cp_csr_fflags", FlagsAlreadySet},
    {"cp_custom_vfp_flags", NoTests},
    {"cp_custom_vfp_flags_inactive_not_set", InactiveFlags},
    {"cp_custom_vfp_state", MakesStateDirty},
    {"cp_custom_vfp_NaN_input", NanInput},
    {"cp_custom_vfclass_onehot", Classes},
    {"cp_custom_FpRecSqrtEst_edges", EstimateTable},
    {"cp_custom_FpRecipEst_edges", EstimateTable},
    {"cp_custom_FpRecSqrtEst_flag_edges", RootEstimateFlags},
    {"cp_custom_FpRecipEst_flag_edges", ReciprocalEstimateFlags},
    {"cp_custom_vfncvt_", NarrowingOverflow},
    {"cp_custom_vfredosum_ordered_sum", OrderedSum},
    {"cp_custom_vfredosum_NAN_vl0", ReductionOfNothing},
    {"cp_custom_fmv_", MoveAnyLmul},
};

// The letters after the first F are the widths of vd, vs2 and the second
// source: V is SEW, W is 2*SEW, M a mask, F an f register.
const std::vector<Format> kVfFormats = {
    // type, function, operands, that must not overlap, wide, masks, scalars, flags, values
    {"FVVV", Arithmetic, kVV, {}, 0, 0, 0, kFloat},
    {"FWVV", Arithmetic, kVV, {{kVd | kBottom, kVs1}, {kVd | kBottom, kVs2}}, kVd, 0, 0, kFloat},
    {"FWWV", Arithmetic, kVV, {{kVd | kBottom, kVs1}, {kVs1, kVs2}}, kVd | kVs2, 0, 0, kFloat},
    {"FVVV_ACC", Arithmetic, kVV, {}, 0, 0, 0, kFloat | kSourceFirst},
    {"FWVV_ACC", Arithmetic, kVV, {{kVd, kVs1}, {kVd, kVs2}}, kVd, 0, 0, kFloat | kSourceFirst},

    {"FVVF", Arithmetic, kVF, {}, 0, 0, 0, kFloat},
    {"FWVF", Arithmetic, kVF, {{kVd | kBottom, kVs2}}, kVd, 0, 0, kFloat},
    {"FWWF", Arithmetic, kVF, {}, kVd | kVs2, 0, 0, kFloat},
    {"FVVFM", Arithmetic, kVF | kMask, {{kVd, kV0}, {kVs2, kV0}}, 0, 0, 0, kFloat},
    {"FVVF_ACC", Arithmetic, kVF, {}, 0, 0, 0, kFloat | kSourceFirst},
    {"FWVF_ACC", Arithmetic, kVF, {{kVd, kVs2}}, kVd, 0, 0, kFloat | kSourceFirst},
    {"FVVFP", Arithmetic, kVF, {{kVd, kVs2}}, 0, 0, 0, kFloat | kKeepsAll},
    {"FVVFP_DOWN", Arithmetic, kVF, {}, 0, 0, 0, kFloat | kKeepsAll},

    {"FVV", Arithmetic, kVd | kVs2, {}, 0, 0, 0, kFloat},
    {"FWV", Arithmetic, kVd | kVs2, {{kVd | kBottom, kVs2}}, kVd, 0, 0, kFloat},
    {"FVW", Arithmetic, kVd | kVs2, {{kVd, kVs2 | kTop}}, kVs2, 0, 0, kFloat},
    {"FVMVVF", Arithmetic, kVd | kFs1, {}, 0, 0, 0, kFloat},
    {"FVMVSF", Arithmetic, kVd | kFs1, {}, 0, 0, kVd, kFloat},

    {"FMVV", MaskResult, kVV, {{kVd, kNotFirst1}, {kVd, kNotFirst2}}, 0, kVd, 0, kFloat},
    {"FMVF", MaskResult, kVF, {{kVd, kNotFirst2}}, 0, kVd, 0, kFloat},

    {"FVVSR", Reduction, kVV, {}, 0, 0, kVd | kVs1, kFloat},
    {"FWVWSR", Reduction, kVV, {{kVs2, kVs1}}, kVd | kVs1, 0, kVd | kVs1, kFloat},
    {"FVVSRU", Reduction, kVV, {}, 0, 0, kVd | kVs1, kFloat, ExactSum},
    {"FWVWSRU", Reduction, kVV, {{kVs2, kVs1}}, kVd | kVs1, 0, kVd | kVs1, kFloat, ExactSum},

    {"FVMVFS", ToScalar, kFd | kVs2, {}, 0, 0, kVs2, kFloat},
};
