// Test cases, their data and the checks of scalar results (generator.h).
// Derived from riscv-arch-test: copyright, licences and changes in generator.h.
#include <cctype>

#include "generator.h"

using std::string;

Chunk& Begin(Test& t, const string& split) {
  if (t.open) End(t);
  t.chunk = {};
  t.chunk.split = split;
  t.chunk.first_sig = t.x.sig;
  t.chunk.first_data = t.x.data;
  t.open = true;
  return t.chunk;
}

Chunk& End(Test& t) {
  t.chunk.last_sig = t.x.sig;
  t.chunks.push_back(std::move(t.chunk));
  t.open = false;
  return t.chunks.back();
}

string AddCase(Test& t, const string& bin, const string& coverpoint, const string& covergroup) {
  string group = covergroup.empty() ? F("{}_{}_cg", t.suite, t.instr) : covergroup;
  t.cases++;
  t.chunk.cases++;

  t.label.clear();
  for (char c : group + "_" + coverpoint + "_" + bin) {
    if (c == '-') c = 'm';
    else if (!isalnum((unsigned char)c)) c = '_';
    if (c != '_' || (!t.label.empty() && t.label.back() != '_')) t.label += c;
  }
  if (t.label.back() == '_') t.label.pop_back();

  t.chunk.strings.push_back(F("{}_str: .string \"\\\"test: {}; cg: {}; cp: {}; bin: {}\\\"\"", t.label,
                              t.cases, group, coverpoint, bin));
  return t.label + ":";
}

string Banner(const string& title, const string& description) {
  const string line = "/////////////////////////////////";
  string text = "\n\n" + line + "\n// " + title + "\n";
  if (!description.empty())
    for (const string& s : Split(description, '\n')) text += "//   " + s + "\n";
  return text + line;
}

string LoadInt(Test& t, const string& name, int reg, Int value) {
  t.chunk.data.push_back(value);
  return F("  RVTEST_TESTDATA_LOAD_INT(x{}, x{}) # load {}: x{} = {}", t.x.data, reg, name, reg,
           Hex(value, t.xlen));
}

string LoadFloat(Test& t, const string& name, int reg, Int value, int bits) {
  t.chunk.data.push_back(value);
  const char* size = bits == 16 ? "HALF" : bits == 32 ? "SINGLE" : "DOUBLE";
  return F("  RVTEST_TESTDATA_LOAD_FLOAT_{}(x{}, f{}) # load {}: f{} = {}", size, t.x.data, reg, name,
           reg, Hex(value & ((Int(1) << bits) - 1), bits));
}

string CheckInt(Test& t, int reg) {
  t.chunk.signature++;
  return F("  # Check if x{} contains the expected result. x{} is the signature ptr, "
           "x{} is the link ptr, x{} is a temp reg.\n"
           "  RVTEST_SIGUPD(x{}, x{}, x{}, x{}, {}, {}_str)",
           reg, t.x.sig, t.x.link, t.x.temp, t.x.sig, t.x.link, t.x.temp, reg, t.label, t.label);
}

string CheckFlags(Test& t) {
  t.chunk.signature++;
  return F("  # Check fflags. x{} is the signature ptr, x{} is the link ptr, x{} is a temp reg.\n"
           "  RVTEST_SIGUPD_FFLAGS(x{}, x{}, x{}, {}, {}_str)",
           t.x.sig, t.x.link, t.x.temp, t.x.sig, t.x.link, t.x.temp, t.label, t.label);
}

string CheckFloat(Test& t, int reg) {
  t.chunk.signature += t.xlen ? 2 : 3;  // RV32 needs two entries for a double
  return F("  # Check if f{} contains the expected result. Also checks fflags. "
           "x{} is the signature ptr, x{} is the link ptr, x{} "
           "is a temp reg, f{} is a floating point temp reg.\n"
           "  RVTEST_SIGUPD_F(x{}, x{}, x{}, f{}, f{}, {}, {}_str)",
           reg, t.x.sig, t.x.link, t.x.temp, t.f.temp, t.x.sig, t.x.link, t.x.temp, t.f.temp, reg,
           t.label, t.label);
}
