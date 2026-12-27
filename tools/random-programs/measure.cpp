// A random program proves little if the hard cases do not happen in it. This
// replays its trace on the core model's two-lane out-of-order core
// (docs/CORE_MODEL.md) and counts them.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>

#include "../core-model/model.h"
#include "programs.h"

namespace {

using std::string;

// The program's bytes by address.
struct Code {
  uint64_t base = 0;
  string bytes;

  explicit Code(const string& elf) {  // one segment that starts with the code
    std::ifstream in(elf, std::ios::binary);
    const string file((std::istreambuf_iterator<char>(in)), {});
    auto word = [&](size_t at, size_t size) {
      uint64_t v = 0;
      if (at + size <= file.size()) std::memcpy(&v, &file[at], size);
      return v;
    };
    const uint64_t headers = word(32, 8), size = word(54, 2), count = word(56, 2);
    for (uint64_t h = headers; h < headers + count * size; h += size) {
      if (word(h, 4) != 1) continue;  // PT_LOAD
      const uint64_t at = word(h + 16, 8);
      if (base == 0) base = at;
      bytes.resize(std::max<size_t>(bytes.size(), at - base + word(h + 32, 8)));
      bytes.replace(at - base, word(h + 32, 8), file, word(h + 8, 8), word(h + 32, 8));
    }
  }
  bool has(uint64_t pc) const { return pc >= base && pc + 4 <= base + bytes.size(); }
  Inst at(uint64_t pc) const {
    uint32_t insn;
    std::memcpy(&insn, &bytes[pc - base], 4);
    return Decode(pc, (insn & 3) == 3 ? insn : insn & 0xffff);
  }
};

// Whether another branch is among the next `count` instructions at pc.
bool BranchAhead(const Code& code, uint64_t pc, uint64_t count) {
  for (; count > 0 && code.has(pc); count--) {
    const Inst x = code.at(pc);
    if (x.cls == kBranch) return true;
    if (x.cls == kJal || x.cls == kJalr || x.cls == kSystem) return false;
    pc += x.len;
  }
  return false;
}

}  // namespace

const char kLongest[] = "longest chain of instructions in flight that each need the one before";
// All of them, so that one that never happened shows as 0.
const char* const kSituations[] = {
    kLongest,
    "instructions",
    "instructions done before an older one",
    "instructions that a store changed",
    "loads behind a store whose address is not known yet",
    "loads of a store still on its way",
    "loads of more than such a store wrote",
    "branches",
    "wrong guesses",
    "wrong guesses with a branch on the wrong path",
    "exceptions",
    "exceptions, window half full",
    "interrupts",
    "interrupts, window half full",
    "CSR instructions, window half full",
    "FENCE.I, window half full"};

Counts Measure(const string& elf, const string& trace, const string& packed) {
  FILE* in = std::fopen(trace.c_str(), "r");
  FILE* out = std::fopen(packed.c_str(), "wb");
  const bool readable = in && out && Pack(in, out, "", 0, 0) > 0;
  if (in) std::fclose(in);
  if (out) std::fclose(out);
  if (!readable) return {};
  const Trace t = LoadTrace(packed);
  const Code code(elf);
  OooConfig core;  // two lanes, 32 in flight
  core.mem.lat = 40;
  const Result r = RunOoo(t, core);

  // Which traps are interrupts: the trace says only that there was one.
  std::vector<bool> interrupts;
  bool ended;
  for (const Step& step : ReadCore(trace, false, &ended))
    if (step.trap) interrupts.push_back(step.cause >> 63);

  Counts n;
  for (const char* what : kSituations) n[what] = 0;
  std::vector<int> chain(t.insts.size());
  std::map<uint64_t, uint32_t> seen;
  size_t writer[64] = {}, traps = 0;
  for (size_t i = 0; i < t.insts.size(); i++) {
    const Inst& x = t.insts[i];
    const uint64_t now = r.rename[i];
    // Instruction i enters: is j still on its way then?
    auto on_its_way = [&](size_t j) { return r.retire[j] > now; };
    size_t oldest = i;
    while (oldest > 0 && on_its_way(oldest - 1)) oldest--;

    n.at("instructions")++;
    chain[i] = 1;
    for (int source : {x.rs1, x.rs2, x.rs3})
      if (source && writer[source] >= oldest && writer[source] < i)
        chain[i] = std::max(chain[i], chain[writer[source]] + 1);
    if (x.rd) writer[x.rd] = i;
    n.at(kLongest) = std::max<uint64_t>(n.at(kLongest), uint64_t(chain[i]));

    uint64_t& passed = n.at("instructions done before an older one");
    uint64_t& unknown = n.at("loads behind a store whose address is not known yet");
    bool passes = false, behind = false;
    for (size_t j = oldest; j < i; j++) {
      passes |= r.done[j] > r.done[i];
      behind |= x.cls == kLoad && t.insts[j].cls == kStore && r.done[j] > now;
    }
    passed += passes;
    unknown += behind;
    if (x.cls == kLoad && x.store && i - x.store >= oldest) {
      n.at("loads of a store still on its way")++;
      n.at("loads of more than such a store wrote") += !x.covered;
    }

    if (x.cls == kBranch) {
      n.at("branches")++;
      n.at("wrong guesses") += r.guessed_wrong[i];
      if (r.guessed_wrong[i]) {
        const uint64_t wrong_path = x.taken ? x.pc + x.len : x.pc + uint64_t(BranchOffset(x.insn));
        n.at("wrong guesses with a branch on the wrong path") +=
            BranchAhead(code, wrong_path, 2 * (r.done[i] - now));
      }
    }
    const uint32_t before = seen.emplace(x.pc, x.insn).first->second;
    n.at("instructions that a store changed") += before != x.insn;
    seen[x.pc] = x.insn;

    // These wait until the window is empty. Was it at least half full when
    // the instruction before them entered?
    if (i == 0) continue;
    size_t filled = i - 1;
    while (filled > 0 && r.retire[filled - 1] > r.rename[i - 1]) filled--;
    const bool full = i - 1 - filled >= size_t(core.window / 2);
    if (x.trap && traps < interrupts.size()) {
      const string what = interrupts[traps++] ? "interrupts" : "exceptions";
      n.at(what)++;
      n.at(what + ", window half full") += full;
    }
    const bool fence_i = x.cls == kSystem && (x.insn & 0x707f) == 0x100f;
    if (fence_i) n.at("FENCE.I, window half full") += full;
    if (x.cls == kCsr) n.at("CSR instructions, window half full") += full;
  }
  return n;
}
