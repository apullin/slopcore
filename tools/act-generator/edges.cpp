// Values at the edges of what an operand can hold (generator.h).
// Derived from riscv-arch-test: copyright, licences and changes in generator.h.
#include "generator.h"

using std::string;

const Lines kVectorEdges = {"zero", "one",   "two", "ones",  "onesm1",   "min",
                            "minm1", "max", "maxm1", "walkeven", "walkodd", "random"};
const Lines kLoadStoreEdges = {"zero_emul8", "random_within_2vlmax"};

namespace {

struct NamedFloat {
  const char* name;
  uint32_t f32;
  uint64_t f64;
};
constexpr NamedFloat kFloats[] = {
    {"pos0", 0x00000000, 0x0000000000000000},
    {"neg0", 0x80000000, 0x8000000000000000},
    {"pos1", 0x3f800000, 0x3ff0000000000000},
    {"neg1", 0xbf800000, 0xbff0000000000000},
    {"posminnorm", 0x00800000, 0x0010000000000000},
    {"negmaxnorm", 0xff7fffff, 0xffefffffffffffff},
    {"posinfinity", 0x7f800000, 0x7ff0000000000000},
    {"neginfinity", 0xff800000, 0xfff0000000000000},
    {"pos0p5", 0x3f000000, 0x3fe0000000000000},
    {"pos1p5", 0x3fc00000, 0x3ff8000000000000},
    {"neg2", 0xc0000000, 0xc000000000000000},
    {"pi", 0x40490fdb, 0x400921fb54442d18},
    {"twoToEmax", 0x7f000000, 0x7fe0000000000000},
    {"onePulp", 0x3f800001, 0x3ff0000000000001},
    {"largestsubnorm", 0x007fffff, 0x000fffffffffffff},
    {"negSubnormLeadingOne", 0x80400000, 0x8008000000000000},
    {"min_subnorm", 0x00000001, 0x0000000000000001},
    {"canonicalQNaN", 0x7fc00000, 0x7ff8000000000000},
    {"negNoncanonicalQNaN", 0xffffffff, 0xffffffffffffffff},
    {"sNaN_payload1", 0x7f800001, 0x7ff0000000000001},
};

Int IntEdge(const string& edge, int eew) {
  const Int one = 1, top = one << (eew - 1), even = Int(0x5555555555555555) & (2 * top - 1);
  if (edge == "zero" || edge == "zero_emul8") return 0;
  if (edge == "one") return 1;
  if (edge == "two") return 2;
  if (edge == "ones") return 2 * top - 1;
  if (edge == "onesm1") return 2 * top - 2;
  if (edge == "min") return top;
  if (edge == "minm1") return top + 1;
  if (edge == "max") return top - 1;
  if (edge == "maxm1") return top - 2;
  if (edge == "walkeven") return even;
  if (edge == "walkodd") return 2 * even;
  if (edge == "random_within_2vlmax") return RandomRange(3, top - 3);
  if (edge != "random") Fail("unknown edge " + edge);
  for (;;) {  // one that is not an edge itself
    Int value = RandomInt(eew, false);
    bool edge_too = value == 0x81;
    for (const string& other : kVectorEdges)
      if (other != "random") edge_too |= value == IntEdge(other, eew);
    if (!edge_too) return value;
  }
}

}  // namespace

const Lines& FloatEdges() {
  static const Lines names = [] {
    Lines all;
    for (const auto& f : kFloats) all.push_back(f.name);
    return all;
  }();
  return names;
}

Int FloatEdge(const string& name, int sew) {
  if (sew != 32 && sew != 64) Fail(F("no floating point with {} bits", sew));
  for (const auto& f : kFloats)
    if (name == f.name) return sew == 32 ? Int(f.f32) : Int(f.f64);
  Fail("unknown edge " + name);
}

const std::vector<Int>& IntEdges() {
  constexpr uint64_t kTop = uint64_t(1) << 63;
  static const std::vector<Int> edges = {
      0, 1, 2, kTop, kTop + 1, kTop - 1, kTop - 2, ~uint64_t(0), ~uint64_t(0) - 1,
      0x5bbc887763ae86f2,                                          // random
      0xaaaaaaaaaaaaaaaa, 0x5555555555555555,
      0xffffffff, 0xfffffffe, 0x100000000, 0x100000001, 0x80000000, 0x7fffffff};
  return edges;
}

const std::vector<int>& ImmEdges(bool is_signed) {
  static const std::vector<int> with_sign = {0, 1, 2, 14, 15, -1, -2, -15, -16};
  static const std::vector<int> without = {0, 1, 2, 15, 16, 30, 31};
  return is_signed ? with_sign : without;
}

string EdgeLabel(Test& t, Operand op, const string& edge, const string& suffix) {
  string label = F("{}_edge_{}_{}", NameOf(op), edge, suffix);
  if (edge.find("random") != string::npos && t.values.count(label)) return label;

  int eew = t.sew, at = int(suffix.find("emul"));
  if (at >= 0) {
    bool fraction = suffix[at + 4] == 'f';
    int emul = std::stoi(suffix.substr(at + 4 + fraction));
    eew = fraction ? eew / emul : eew * emul;
  }
  bool is_float = suffix[0] == 'f';
  // A mask is loaded as bytes, whatever SEW is.
  SetValues(t, label, eew, {is_float ? FloatEdge(edge, eew) : IntEdge(edge, suffix == "eew1" ? 8 : eew)});
  return label;
}
