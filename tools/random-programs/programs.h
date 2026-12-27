// Random programs for the core (docs/VERIFICATION.md, "Random programs that
// fill the window").
#ifndef SLOP_RANDOM_PROGRAMS_H_
#define SLOP_RANDOM_PROGRAMS_H_

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

// An assembly program, the same for the same seed. device: it uses the test
// device of core_tb and may be interrupted by a timer at any time.
std::string Generate(uint64_t seed, bool device);

// What one instruction did, or a trap that was taken.
struct Step {
  bool trap = false;
  int priv = -1;  // -1: unknown (Spike does not print it for a trap)
  uint64_t pc = 0;
  uint32_t insn = 0;
  std::map<int, uint64_t> x, f, csr;             // registers written
  std::vector<std::array<uint64_t, 3>> stores;   // address, bytes, data
  uint64_t cause = 0, tval = 0;
};
using Run = std::vector<Step>;

// Both read up to the endless loop at the end of a program and say in
// `ended` whether it was reached. timer: leave out what the timer adds.
Run ReadCore(const std::string& path, bool timer, bool* ended);   // +slop_trace
Run ReadSpike(const std::string& path, bool* ended);  // -l --log-commits
// The first difference in words, empty if there is none. Spike logs CSRs that
// change on the side too, so with it only those that both log must agree.
std::string Compare(const Run& want, const Run& got, bool spike);

// How often the situations came up that are hard for an out-of-order core.
// Empty if the core model cannot read the trace.
using Counts = std::map<std::string, uint64_t>;
extern const char kLongest[];  // this one is a maximum, not a sum
Counts Measure(const std::string& elf, const std::string& trace, const std::string& packed);

#endif  // SLOP_RANDOM_PROGRAMS_H_
