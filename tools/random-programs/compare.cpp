// Reads what the core and Spike log for each instruction, and compares it.
// The formats and rules are those of sim/riscv-dv/rdv_trace.py, without
// vector registers (docs/VERIFICATION.md).
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

#include "programs.h"

namespace {

using std::string;

constexpr uint32_t kEnd = 0xa001;  // c.j to itself: the program is over
constexpr uint32_t kMret = 0x30200073;
constexpr uint64_t kTimer = UINT64_C(1) << 63 | 7;
constexpr int kFflags = 1, kFrm = 2, kFcsr = 3, kMip = 0x344;

uint64_t Hex(const string& s) { return std::strtoull(s.c_str(), nullptr, 16); }

// Spike's names of the exceptions these programs make.
int SpikeCause(const string& name) {
  static const std::map<string, int> kCauses = {
      {"trap_illegal_instruction", 2},      {"trap_breakpoint", 3},
      {"trap_load_address_misaligned", 4},  {"trap_load_access_fault", 5},
      {"trap_store_address_misaligned", 6}, {"trap_store_access_fault", 7},
      {"trap_user_ecall", 8},               {"trap_machine_ecall", 11}};
  const auto it = kCauses.find(name);
  return it == kCauses.end() ? -1 : it->second;
}

string Show(const char* what, const std::map<int, uint64_t>& values) {
  string out;
  char b[48];
  for (const auto& [n, value] : values) {
    std::snprintf(b, sizeof b, what[0] == 'c' ? " %s%03x=%" PRIx64 : " %s%d=%" PRIx64, what, n, value);
    out += b;
  }
  return out;
}

string Show(const Step& r) {
  char b[96];
  if (r.trap) {
    std::snprintf(b, sizeof b, "trap cause %" PRIx64 " at %" PRIx64 " tval %" PRIx64, r.cause, r.pc, r.tval);
    return b;
  }
  std::snprintf(b, sizeof b, "priv %d pc %" PRIx64 " insn %08x", r.priv, r.pc, r.insn);
  string out = b + Show("x", r.x) + Show("f", r.f) + Show("csr", r.csr);
  for (const auto& s : r.stores) {
    std::snprintf(b, sizeof b, " m%" PRIx64 ":%d=%" PRIx64, s[0], int(s[1]), s[2]);
    out += b;
  }
  return out;
}

bool Same(const Step& a, const Step& b, bool spike) {
  if (a.trap != b.trap || a.pc != b.pc) return false;
  if (a.trap) return a.cause == b.cause && a.tval == b.tval;
  if (a.priv != b.priv || a.insn != b.insn || a.x != b.x || a.f != b.f || a.stores != b.stores)
    return false;
  if (!spike) return a.csr == b.csr;
  // Both log fflags whenever it changes.
  if (a.csr.count(kFflags) != b.csr.count(kFflags)) return false;
  for (const auto& [n, value] : a.csr) {
    const auto it = b.csr.find(n);
    if (it != b.csr.end() && it->second != value) return false;
  }
  return true;
}

}  // namespace

Run ReadCore(const string& path, bool timer, bool* ended) {
  std::ifstream in(path);
  Run run;
  *ended = false;
  bool in_timer = false;
  for (string line; std::getline(in, line);) {
    std::istringstream words(line);
    string kind, cycle, priv, pc, word;
    words >> kind >> cycle >> priv >> pc >> word;
    Step r;
    r.priv = std::atoi(priv.c_str());
    r.pc = Hex(pc);
    if (kind == "E") {
      r.trap = true;
      r.cause = Hex(word);
      words >> word;
      r.tval = Hex(word);
      if (timer && r.cause == kTimer) in_timer = true;
      if (!in_timer) run.push_back(r);
      continue;
    }
    r.insn = uint32_t(Hex(word));
    if (in_timer) {
      in_timer = r.insn != kMret;
      continue;
    }
    if (r.insn == kEnd) {
      *ended = true;
      break;
    }
    while (words >> word) {
      const size_t equal = word.find('=');
      const uint64_t value = Hex(word.substr(equal + 1));
      if (word[0] == 'x' || word[0] == 'f') {
        (word[0] == 'x' ? r.x : r.f)[std::atoi(word.c_str() + 1)] = value;
      } else if (word[0] == 'm') {
        const uint64_t bytes = std::strtoull(word.c_str() + word.find(':') + 1, nullptr, 10);
        r.stores.push_back({Hex(word.substr(1)), bytes, bytes < 8 ? value & ((UINT64_C(1) << 8 * bytes) - 1) : value});
      } else if (word[0] == 'c') {
        const int n = int(Hex(word.substr(1, 3)));
        if (n == kFcsr) {  // Spike logs its two parts
          r.csr[kFflags] = value & 31;
          r.csr[kFrm] = value >> 5 & 7;
        } else if (!timer || n != kMip) {  // mip shows the timer's line
          r.csr[n] = value;
        }
      }
    }
    run.push_back(r);
  }
  return run;
}

Run ReadSpike(const string& path, bool* ended) {
  std::ifstream in(path);
  Run run;
  *ended = false;
  bool started = false;
  for (string line; std::getline(in, line);) {
    // core   0: 3 0x0000000080000000 (0x00000297) x5  0x0000000080000000
    // core   0: exception trap_illegal_instruction, epc 0x0000000080000abc
    // core   0:           tval 0x0000000000000000
    const size_t colon = line.find(':');
    if (colon == string::npos) continue;
    std::istringstream words(line.substr(colon + 1));
    string first, word;
    words >> first;
    if (first == "exception") {
      Step r;
      r.trap = true;
      words >> word;
      if (word == "interrupt" || word == "trap") {
        string number;
        words >> number;
        r.cause = std::strtoull(number.c_str() + 1, nullptr, 10) | uint64_t(word == "interrupt") << 63;
      } else {
        r.cause = uint64_t(SpikeCause(word.substr(0, word.find(','))));
      }
      words >> word >> word;
      r.pc = Hex(word);
      if (started) run.push_back(r);
      continue;
    }
    if (first == "tval" && !run.empty() && run.back().trap) {
      words >> word;
      run.back().tval = Hex(word);
    }
    if (first.size() != 1) continue;  // the disassembly
    Step r;
    r.priv = first[0] - '0';
    words >> word;
    r.pc = Hex(word);
    started |= r.pc == 0x80000000;  // before: Spike's boot code
    words >> word;
    r.insn = uint32_t(Hex(word.substr(1)));
    if (!started) continue;
    if (r.insn == kEnd) {
      *ended = true;
      break;
    }
    while (words >> word) {
      string value;
      if (word == "mem") {
        words >> word;
        const std::streampos here = words.tellg();
        if (words >> value && value.compare(0, 2, "0x") == 0) r.stores.push_back({Hex(word), value.size() / 2 - 1, Hex(value)});
        else words.clear(), words.seekg(here);
        continue;
      }
      if (!(words >> value)) break;
      const int n = std::atoi(word.c_str() + 1);
      if (word[0] == 'x' && n != 0) r.x[n] = Hex(value);
      if (word[0] == 'f') r.f[n] = Hex(value);
      if (word[0] == 'c') r.csr[n] = Hex(value);
      if (word[0] == 'c' && n == kMip) r.csr[n] &= ~UINT64_C(0x80);  // Spike's own timer
    }
    run.push_back(r);
  }
  return run;
}

string Compare(const Run& want, const Run& got, bool spike) {
  for (size_t i = 0; i < want.size() && i < got.size(); i++) {
    if (Same(want[i], got[i], spike)) continue;
    string out = "instruction " + std::to_string(i) + "\n";
    for (size_t k = i < 4 ? 0 : i - 4; k < i; k++) out += "      both " + Show(want[k]) + "\n";
    return out + "    wanted " + Show(want[i]) + "\n       got " + Show(got[i]);
  }
  if (want.size() == got.size()) return "";
  return std::to_string(got.size()) + " instructions instead of " + std::to_string(want.size());
}
