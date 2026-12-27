// Case-level comparison of an ACT4 signature dump against Sail.
//
//   act_sig_cases TEST.S SAIL.sig CORE.dump TEST_NAME [--csv]
//
// TEST.S is the ACT source the ELF was built from; SAIL.sig is the
// reference signature (one 64-bit hex word per line) that
// build_act4_core.sh produced by running the same .sig.elf on Sail;
// CORE.dump is core_tb's CORE_TB_SIGDUMP output ("SIG <hex>" lines)
// for that .sig.elf on the in-house core.
//
// Signature layout (riscv-arch-test tests/env/rvtest_setup.h,
// signature mode): word 0 canary, words 1..SIGUPD_COUNT one per
// RVTEST_SIGUPD in source order (unused tail stays 0xdeadbeef), then
// the final-offset canaries/slots, the trap region and the end canary.
// Each RVTEST_SIGUPD names the test case label it belongs to, so every
// word maps to a case. With --csv, prints one row per case:
// test,case,coverpoint,slots,sail,core,result (values '|'-joined).
// Always prints a summary line to stderr; exit status 1 on any
// mismatch or length difference. scripts/act_zalrsc_sc_probe.sh runs it.
#include <algorithm>
#include <cctype>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

namespace {

using std::string;
using std::vector;

[[noreturn]] void fail(const string& msg) {
  std::fprintf(stderr, "act_sig_cases: %s\n", msg.c_str());
  std::exit(2);
}

string trim(const string& s) {
  const size_t from = s.find_first_not_of(" \t\r"), to = s.find_last_not_of(" \t\r");
  return from == string::npos ? "" : s.substr(from, to - from + 1);
}

vector<string> read_lines(const string& path) {
  std::ifstream f(path);
  if (!f) fail("cannot read " + path);
  vector<string> lines;
  for (string line; std::getline(f, line);) lines.push_back(trim(line));
  return lines;
}

bool starts_with(const string& s, const string& head) { return s.compare(0, head.size(), head) == 0; }

// Signature words that belong together.
struct Group {
  string label, coverpoint;
  size_t first, count;
};

struct Source {
  vector<Group> cases;  // after the canary, word 0
  size_t slots = 0;     // RVTEST_SIGUPD
  string sigupd_count;
};

// "RVTEST_SIGUPD(a, b, c, d, LABEL, ...": the label.
string label_of(const string& line) {
  size_t at = 0;
  for (int i = 0; i < 4; i++) {
    at = line.find(',', at);
    if (at == string::npos) fail("no label in " + line);
    at++;
  }
  return trim(line.substr(at, line.find_first_of(",)", at) - at));
}

Source read_source(const string& path) {
  Source s;
  string coverpoint;
  bool after_rule = false;  // the line before was ///////...
  for (const string& line : read_lines(path)) {
    const bool rule = starts_with(line, "/////");
    if (after_rule && !rule && starts_with(line, "// ") && line.size() > 3 &&
        std::all_of(line.begin() + 3, line.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; }))
      coverpoint = line.substr(3);
    after_rule = rule;
    if (starts_with(line, "#define SIGUPD_COUNT ")) s.sigupd_count = line.substr(21, line.find(' ', 21) - 21);
    if (!starts_with(line, "RVTEST_SIGUPD(")) continue;
    const string label = label_of(line);
    s.slots++;
    if (!s.cases.empty() && s.cases.back().label == label) s.cases.back().count++;
    else s.cases.push_back({label, coverpoint, s.slots, 1});
  }
  if (s.sigupd_count.empty()) s.sigupd_count = std::to_string(s.slots);
  return s;
}

// The hex words on the lines that start with `head`.
vector<uint64_t> read_words(const string& path, const string& head) {
  vector<uint64_t> words;
  for (const string& line : read_lines(path)) {
    if (!starts_with(line, head) || line.size() == head.size()) continue;
    char* end;
    words.push_back(std::strtoull(line.c_str() + head.size(), &end, 16));
    if (*end) fail("not a signature word in " + path + ": " + line);
  }
  return words;
}

string word(const vector<uint64_t>& words, size_t i) {
  if (i >= words.size()) return "missing";
  char b[20];
  std::snprintf(b, sizeof b, "%016" PRIx64, words[i]);
  return b;
}

}  // namespace

int main(int argc, char** argv) {
  const bool csv = argc == 6 && string(argv[5]) == "--csv";
  if (argc != 5 && !csv) fail("usage: act_sig_cases TEST.S SAIL.sig CORE.dump TEST_NAME [--csv]");
  const Source source = read_source(argv[1]);
  const vector<uint64_t> sail = read_words(argv[2], ""), core = read_words(argv[3], "SIG ");
  const char* name = argv[4];
  const size_t words = std::max(sail.size(), core.size());

  vector<Group> groups = {{"canary", "framework", 0, 1}};
  groups.insert(groups.end(), source.cases.begin(), source.cases.end());
  // Unused RVTEST_SIGUPD slots, final-offset slots, trap region, canaries.
  const size_t rest = source.slots + 1;
  groups.push_back({"unused_slots_offsets_trap_region_end_canary", "framework", rest, words > rest ? words - rest : 0});

  if (csv) std::puts("test,case,coverpoint,slots,sail,core,result");
  size_t bad_words = 0, bad_cases = 0;
  for (const Group& g : groups) {
    string sail_words, core_words;
    size_t bad = 0;
    for (size_t i = g.first; i < g.first + g.count; i++) {
      const string s = word(sail, i), c = word(core, i);
      bad += s != c;
      sail_words += (i == g.first ? "" : "|") + s;
      core_words += (i == g.first ? "" : "|") + c;
    }
    bad_words += bad;
    bad_cases += bad != 0;
    if (!csv) continue;
    if (&g == &groups.back()) sail_words = core_words = bad ? "see dump" : std::to_string(g.count) + " words";
    const string slots = std::to_string(g.first) + (g.count == 1 ? "" : "-" + std::to_string(g.first + g.count - 1));
    std::printf("%s,%s,%s,%s,%s,%s,%s\n", name, g.label.c_str(), g.coverpoint.c_str(), slots.c_str(),
                sail_words.c_str(), core_words.c_str(), bad ? "MISMATCH" : "MATCH");
  }
  std::fprintf(stderr,
               "%s: %zu SIGUPD slots (SIGUPD_COUNT %s) in %zu cases; signature words sail=%zu core=%zu; "
               "word mismatches %zu; case mismatches %zu\n",
               name, source.slots, source.sigupd_count.c_str(), source.cases.size(), sail.size(), core.size(),
               bad_words, bad_cases);
  if (std::fflush(stdout) || std::ferror(stdout)) fail("cannot write the output");
  return bad_words || sail.empty();
}
