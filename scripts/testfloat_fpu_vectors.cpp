// Converts testfloat_gen output to fpu_tb --testfloat vector lines.
//
//   testfloat_gen ... OP | testfloat_fpu_vectors OP RMODE
//
// Output line: "op d rm aux a b c result flags" (op/d/rm/aux decimal,
// operands/result 64-bit hex as presented to / produced by
// slop_fpu: binary32 NaN-boxed, 32-bit integer results
// sign-extended, flags in RISC-V fflags order, which matches
// SoftFloat's flag bits). scripts/testfloat_fpu_vectors.sh runs it.
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

using std::string;

[[noreturn]] void fail(const string& msg) {
  std::fprintf(stderr, "testfloat_fpu_vectors: %s\n", msg.c_str());
  std::exit(1);
}

// The place of a name in a list; the list is in the order of slop_fpu's codes.
template <size_t N>
int index(const char* const (&list)[N], const string& name) {
  for (size_t i = 0; i < N; i++)
    if (name == list[i]) return static_cast<int>(i);
  return -1;
}

const char* const kRmodes[] = {"near_even", "minMag", "min", "max", "near_maxMag"};
const char* const kArith[] = {"add", "sub", "mul", "div", "sqrt"};
const char* const kInts[] = {"i32", "ui32", "i64", "ui64"};
const char* const kCompares[] = {"le", "lt", "eq"};

enum Form { kAsIs, kBox, kSignExtend };

struct Op {
  int code, d, aux;  // as slop_fpu takes them
  Form operand, result;
};

Op parse_op(const string& name) {
  const size_t cut = name.find('_');
  if (cut == string::npos) fail("unknown operation " + name);
  const string first = name.substr(0, cut), rest = name.substr(cut + 1);
  const bool is_int = index(kInts, first) >= 0;
  if (!is_int && first != "f32" && first != "f64") fail("unknown operation " + name);
  const int d = first == "f64";
  const Form form = first == "f32" ? kBox : kAsIs;
  if (rest.rfind("to_", 0) == 0) {
    const string to = rest.substr(3);
    if (!is_int && index(kInts, to) >= 0)
      return {9, d, index(kInts, to), form, to == "i32" || to == "ui32" ? kSignExtend : kAsIs};
    if (to == "f32" || to == "f64")
      return {is_int ? 10 : 11, to == "f64", is_int ? index(kInts, first) : 0, form, to == "f32" ? kBox : kAsIs};
  } else if (!is_int) {
    if (rest == "mulAdd") return {12, d, 0, form, form};
    if (index(kArith, rest) >= 0) return {index(kArith, rest), d, 0, form, form};
    if (index(kCompares, rest) >= 0) return {7, d, index(kCompares, rest), form, kAsIs};
  }
  fail("unknown operation " + name);
}

uint64_t convert(uint64_t v, Form form) {
  const uint64_t high = 0xffffffff00000000;
  return form == kBox || (form == kSignExtend && (v & 0x80000000)) ? v | high : v;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) fail("usage: testfloat_gen ... OP | testfloat_fpu_vectors OP RMODE");
  const Op op = parse_op(argv[1]);
  const int rm = index(kRmodes, argv[2]);
  if (rm < 0) fail(string("unknown rounding mode ") + argv[2]);
  char line[256];
  while (std::fgets(line, sizeof line, stdin)) {
    uint64_t v[5], operand[3] = {};  // up to three operands, result, flags
    int n = 0;
    for (char *at = line, *end; n < 5; at = end, n++) {
      v[n] = std::strtoull(at, &end, 16);
      if (end == at) break;
    }
    if (n < 3) fail(string("not a line of testfloat_gen: ") + line);
    for (int i = 0; i < n - 2; i++) operand[i] = convert(v[i], op.operand);
    std::printf("%d %d %d %d %" PRIx64 " %" PRIx64 " %" PRIx64 " %" PRIx64 " %" PRIx64 "\n", op.code, op.d, rm,
                op.aux, operand[0], operand[1], operand[2], convert(v[n - 2], op.result), v[n - 1]);
  }
  if (std::fflush(stdout) || std::ferror(stdout)) fail("cannot write the output");
  return 0;
}
