// Reads the simulator's lists of executed instructions (+slop_trace, format in
// docs/VERIFICATION.md) of crypto_lib_test, one for each set of secrets. Whatever
// the secrets, every operation must execute the same instructions in the same
// cycles, load and store at the same addresses, and multiply and divide the same
// numbers. So no branch, no table lookup and no slow division depends on a
// secret. Vector instructions are not allowed: trap handlers could not use the
// library.
//
//   trace trace0.txt trace1.txt ...
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace {

using std::string;

const char kMscratch[] = "c340";  // the test writes the number of the operation here, then 0

struct Operands {
  uint64_t a = 0, b = 0;
};

struct Step {  // one instruction
  uint64_t cycle;  // since the operation began
  string pc;
  Operands operands;  // public_operands()
  string stores;      // the addresses and sizes
};
using Runs = std::map<uint64_t, std::vector<Step>>;  // the instructions of each operation

[[noreturn]] void fail(const string& what) {
  std::cerr << what << '\n';
  std::exit(1);
}

// The registers that decide where an instruction loads from, or how long it
// might take.
Operands public_operands(uint32_t insn, const uint64_t* x) {
  const uint32_t opcode = insn & 0x7f, rs1 = insn >> 15 & 31, rs2 = insn >> 20 & 31;
  if ((insn & 3) != 3) {  // compressed: loads from [register] and from [sp], and c.mul
    const uint32_t kind = insn >> 13, a = 8 + (insn >> 7 & 7), b = 8 + (insn >> 2 & 7);
    if ((insn & 3) == 0 && kind >= 1 && kind <= 4) return {x[a], 0};
    if ((insn & 3) == 2 && kind >= 1 && kind <= 3) return {x[2], 0};
    if ((insn & 0xfc63) == 0x9c41) return {x[a], x[b]};
    return {};
  }
  if (opcode == 0x03 || opcode == 0x07) return {x[rs1], 0};
  if ((opcode == 0x33 || opcode == 0x3b) && insn >> 25 == 1) return {x[rs1], x[rs2]};
  return {};
}

Runs read(const string& path) {
  Runs runs;
  std::vector<Step>* run = nullptr;  // of the operation that is running
  uint64_t start = 0, x[32] = {};
  std::ifstream file(path);
  if (!file) fail(path + ": cannot be read");
  for (string line; std::getline(file, line);) {
    std::istringstream words(line);
    char kind = 0;
    uint64_t cycle = 0;
    uint32_t insn = 0;
    string privilege, pc;
    words >> kind >> cycle >> privilege >> pc >> std::hex >> insn;
    if (kind == 'E') fail(path + ": trap: " + line);
    if (kind != 'I' || !words || file.eof()) fail(path + ": not a whole line: " + line);
    Step step{cycle - start, pc, public_operands(insn, x), ""};
    std::optional<uint64_t> begins;
    for (string effect; words >> effect;) {
      const size_t equals = effect.find('=');
      if (equals == string::npos) fail(path + ": not a whole line: " + line);
      const string name = effect.substr(0, equals), value = effect.substr(equals + 1);
      if (name[0] == 'x') x[std::stoi(name.substr(1)) & 31] = std::stoull(value, nullptr, 16);
      if (name[0] == 'm') step.stores += " " + name;
      if (name[0] == 'v' && run) fail(path + ": vector instruction at " + pc);
      if (name == kMscratch) begins = std::stoull(value, nullptr, 16);
    }
    if (run) run->push_back(step);
    if (begins) {
      run = *begins ? &(runs[*begins] = {}) : nullptr;
      start = cycle;
    }
  }
  if (run) fail(path + ": ends within an operation");
  return runs;
}

bool same(const Step& s, const Step& t) {
  return s.cycle == t.cycle && s.pc == t.pc && s.operands.a == t.operands.a &&
         s.operands.b == t.operands.b && s.stores == t.stores;
}

string show(const std::vector<Step>& steps, size_t i) {
  if (i >= steps.size()) return "nothing";
  const Step& s = steps[i];
  std::ostringstream text;
  text << "cycle " << s.cycle << ", pc " << s.pc << ", operands " << std::hex << s.operands.a << " "
       << s.operands.b << ", stores" << (s.stores.empty() ? " nothing" : s.stores);
  return text.str();
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) fail("usage: trace <trace of one set of secrets> <trace of another>...");
  const Runs first = read(argv[1]);
  size_t instructions = 0;
  for (const auto& [operation, steps] : first) {
    if (steps.empty()) fail(string(argv[1]) + ": an operation without instructions");
    instructions += steps.size();
  }
  if (first.size() < 2) fail(string(argv[1]) + ": too few operations");
  for (int i = 2; i < argc; ++i) {
    const Runs runs = read(argv[i]);
    for (const auto& [operation, want] : first) {
      if (runs.size() != first.size() || !runs.count(operation))
        fail(string(argv[i]) + ": other operations than in " + argv[1]);
      const std::vector<Step>& steps = runs.at(operation);
      size_t k = 0;
      while (k < steps.size() && k < want.size() && same(steps[k], want[k])) ++k;
      if (k < steps.size() || k < want.size())
        fail("operation " + std::to_string(operation) + " (ops[] in crypto_lib_test.c), instruction " +
             std::to_string(k) + ":\n  " + show(steps, k) + " in " + argv[i] + "\n  " + show(want, k) +
             " in " + argv[1]);
    }
  }
  std::cout << "crypto_trace PASS (" << first.size() << " operations, " << instructions
            << " instructions, the same with " << argc - 1 << " sets of secrets)\n";
}
