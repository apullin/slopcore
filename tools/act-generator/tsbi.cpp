// Calls to the trap handler that execute one instruction in a mode with more
// rights (privileged.h).
// Derived from riscv-arch-test: copyright, licences and changes in generator.h.
#include "privileged.h"

using std::string;

namespace {

int RegisterNumber(const string& name) {
  static const Lines kNames = {"zero", "ra", "sp", "gp", "tp",  "t0",  "t1", "t2", "s0", "s1", "a0",
                               "a1",   "a2", "a3", "a4", "a5",  "a6",  "a7", "s2", "s3", "s4", "s5",
                               "s6",   "s7", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6"};
  for (int r = 0; r < 32; r++)
    if (name == kNames[r] || name == F("x{}", r)) return r;
  Fail("not an x register: " + name);
}

uint32_t CsrNumber(const string& name) {
  static const std::map<string, uint32_t> kCsrs = {
      {"sstatus", 0x100},    {"sie", 0x104},       {"stvec", 0x105},         {"scounteren", 0x106},
      {"senvcfg", 0x10a},    {"sscratch", 0x140},  {"sepc", 0x141},          {"scause", 0x142},
      {"sip", 0x144},        {"stimecmp", 0x14d},  {"satp", 0x180},          {"mstatus", 0x300},
      {"misa", 0x301},       {"medeleg", 0x302},   {"mideleg", 0x303},       {"mie", 0x304},
      {"mtvec", 0x305},      {"mcounteren", 0x306}, {"menvcfg", 0x30a},      {"mstateen0", 0x30c},
      {"menvcfgh", 0x31a},
      {"mcountinhibit", 0x320}, {"mscratch", 0x340}, {"mepc", 0x341},        {"mcause", 0x342},
      {"mip", 0x344}};
  auto csr = kCsrs.find(name);
  if (csr != kCsrs.end()) return csr->second;
  if (!Starts(name, "0x")) Fail("unknown CSR " + name);
  return uint32_t(std::stoul(name, nullptr, 16));
}

// "csrw satp, x5" is csrw, satp, x5.
Lines Parts(const string& instr) {
  Lines parts;
  string part;
  for (char c : instr.substr(0, instr.find('#')) + " ") {
    if (c != ' ' && c != ',') part += c;
    else if (!part.empty()) parts.push_back(std::move(part)), part.clear();
  }
  return parts;
}

}  // namespace

string TsbiCallOrDirect(const string& instr, const string& mode) {
  const Lines parts = Parts(instr);
  const uint32_t csr = CsrNumber(parts.at(0) == "csrr" ? parts.at(2) : parts.at(1));
  const uint32_t level = mode == "M" ? 3 : mode == "S" ? 2 : 0;
  return level >= (csr >> 8 & 3) ? instr : TsbiCall(instr);
}

string TsbiCall(const string& instr) {
  const Lines parts = Parts(instr);
  const string& name = parts.at(0);
  int rd = 0, rs1 = 0;
  uint32_t code;
  // The handler takes rs1 from a1 and returns rd in a0.
  if (parts.size() == 3 && name == "csrr") {
    rd = RegisterNumber(parts[1]);
    code = 0x2073 | CsrNumber(parts[2]) << 20 | (rd ? 10 << 7 : 0);
  } else if (parts.size() == 3 && (name == "csrw" || name == "csrs" || name == "csrc")) {
    rs1 = RegisterNumber(parts[2]);
    code = 0x73 | (name == "csrw" ? 1 : name == "csrs" ? 2 : 3) << 12 | CsrNumber(parts[1]) << 20 | 11 << 15;
  } else {
    Fail("no T-SBI call for: " + instr);
  }

  Lines lines = {"  # T-SBI call to execute instruction: " + instr};
  if (rs1 != 11) lines.push_back(F("  # Copy rs1 (x{}) to a1 for T-SBI call\n  mv a1, x{}\n", rs1, rs1));
  lines.push_back("  # Copy rs2 (x0) to a2 for T-SBI call\n  mv a2, x0\n");
  lines.push_back(F("  LI(a0, {}) # {}", Hex(code, 32), instr));
  lines.push_back("  ecall # T-SBI call to execute instruction at suitable privilege level");
  if (rd && rd != 10) lines.push_back(F("  # Copy a0 to rd (x{}) for T-SBI call\n  mv x{}, a0\n", rd, rd));
  return Join(lines, "\n");
}
