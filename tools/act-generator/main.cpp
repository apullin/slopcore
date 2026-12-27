// act-generator SOURCE OUT SUITE,... JOBS
//
// Writes tests of riscv-arch-test. SOURCE is its repository, of which only the
// test plans are read, OUT the folder for the tests: OUT/rv64i/Vx8/... and
// OUT/priv/Sm/... JOBS: threads. See generator.h.
// Derived from riscv-arch-test: copyright, licences and changes in generator.h.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <thread>

#include "generator.h"

using std::string;

namespace {

// ---- vector suites ----

struct VectorPlan {
  const char* name;
  const std::vector<Coverpoint>& coverpoints;
  const std::vector<Format>& formats;
};
const VectorPlan kPlans[] = {{"Vx", kVxCoverpoints, kVxFormats},
                             {"Vls", kVlsCoverpoints, kVlsFormats},
                             {"Vf", kVfCoverpoints, kVfFormats}};

// The extensions of the specification that have the instruction.
Lines ExtensionsOf(const VectorPlan& plan, const string& instr, int sew) {
  const bool is_float = plan.name == string("Vf");
  auto starts = [&instr](std::initializer_list<const char*> names) {
    for (const char* name : names)
      if (Starts(instr, name)) return true;
    return false;
  };
  const string usual = is_float ? (sew == 64 ? "Zve64d" : "Zve32f") : sew == 64 ? "Zve64x" : "Zve32x";
  string other;  // instead of the usual one
  if (sew == 64 && starts({"vmulh", "vsmul", "vfmv.f.s", "vfmv.s.f", "vfslide1up.vf", "vfslide1down.vf"}))
    other = "V";
  if (sew == 32 && is_float && starts({"vfw", "vfncvt"})) other = "Zve64f";
  if (sew == 32 && !is_float && starts({"vw", "vn"})) other = "Zve64x";
  if (sew < 64 && !is_float && instr.find("64") != string::npos) other = "Zve64x";
  Lines extensions;
  if (other.empty()) extensions.push_back(usual);
  if (is_float) extensions.push_back("F");
  if (is_float && sew == 64) extensions.push_back("D");
  if (!other.empty()) extensions.push_back(other);
  return extensions;
}

// Calls the function with the longest prefix that fits.
void WriteCoverpoint(Test& t, const std::vector<Coverpoint>& own) {
  const Coverpoint* best = nullptr;
  for (const auto* table : {&kCommonCoverpoints, &own})
    for (const Coverpoint& c : *table)
      if (Starts(t.coverpoint, c.prefix) && (!best || strlen(c.prefix) > strlen(best->prefix))) best = &c;
  if (!best) Unknown(t);
  Seed(t.instr + t.coverpoint);
  const size_t before = t.chunks.size();
  best->write(t);
  if (t.chunks.size() > before) t.chunks[before].header = Banner(t.coverpoint);
}

// Returns the number of files, like the next function.
int WriteInstruction(const string& out, const string& suite, const VectorPlan& plan, int sew,
                     const Instruction& instr) {
  Test t;
  t.suite = suite;
  t.instr = instr.name;
  t.sew = sew;
  for (const Format& f : plan.formats)
    if (instr.type == f.type) t.format = &f;
  if (!t.format) Fail(F("{} {}: unknown type {}", suite, instr.name, instr.type));
  t.info = ReadName(instr.name, instr.type);
  for (const string& coverpoint : instr.coverpoints) {
    // The others cover these two already.
    if (coverpoint == "cp_asm_count" || coverpoint == "std_vec") continue;
    t.coverpoint = coverpoint;
    WriteCoverpoint(t, plan.coverpoints);
  }

  FileOptions options;
  options.folder = "rv64i/" + suite;
  options.name = suite + "-" + instr.name;
  options.extensions = ExtensionsOf(plan, instr.name, sew);
  const int vd_sew = t.format->wide & kVd ? 2 * sew : t.info.eew == 64 ? 64 : sew;
  options.defines = {"#define RVTEST_VECTOR", F("#define RVTEST_SEW {}", sew), F("#define VDSEW {}", vd_sew)};
  std::vector<const Chunk*> all;
  for (const Chunk& chunk : t.chunks) all.push_back(&chunk);
  int files = 0;
  for (const auto& chunks : SplitChunks(all, 1000)) {
    if (chunks.empty()) Fail(instr.name + ": no tests");
    // The end of a test expects the signature pointer in x2.
    Chunk& last = t.chunks[size_t(chunks.back() - t.chunks.data())];
    if (last.last_sig != 2)
      last.code.push_back(F("\n  mv x2, x{} # restore signature pointer to default register for teardown", last.last_sig));
    WriteTest(out, 64, options, files++, chunks);
  }
  return files;
}

// ---- privileged suites ----

int WritePrivilegedSuite(const string& out, const string& suite) {
  int files = 0;
  std::map<string, int> next;  // number of the next file, by split name
  for (const PrivilegedSuite& s : kPrivilegedSuites) {
    if (suite != s.suite) continue;
    Test t;
    t.suite = suite;
    t.xlen = 0;
    // x0 holds no values, x1 is for calls, x7 is used by the trap handler,
    // x10 to x12 by the calls to change the mode, RV32E has no x16 to x31.
    t.x.ClaimPlain(0xffff0000u | 1u << 0 | 1u << 1 | 1u << 7 | 7u << 10);
    Seed(F("{}-{}-0", suite, s.generator));
    s.write(t);
    if (t.open) End(t);

    // A split name starts a new file and holds until the next one.
    std::vector<std::pair<string, std::vector<const Chunk*>>> groups;
    std::set<string> names;
    for (const Chunk& chunk : t.chunks) {
      if (groups.empty() || (!chunk.split.empty() && chunk.split != groups.back().first)) {
        if (!names.insert(chunk.split).second) Fail(suite + ": two groups of tests called " + chunk.split);
        groups.push_back({chunk.split, {}});
      }
      groups.back().second.push_back(&chunk);
    }
    for (const auto& [name, group] : groups) {
      FileOptions options;
      options.folder = suite;
      options.name = name.empty() ? suite : suite + "_" + name;
      options.extensions = s.extensions;
      options.march = s.march;
      options.defines = s.defines;
      options.defines.push_back("#define TRAP_SIGUPD_COUNT 1500");
      for (const auto& chunks : SplitChunks(group, 512)) {
        WriteTest(out + "/priv", 0, options, next[name]++, chunks);
        files++;
      }
    }
  }
  return files;
}

// ---- all of them ----

// One instruction of a vector suite, or a whole privileged suite.
struct Job {
  string suite;
  const VectorPlan* plan = nullptr;
  int sew = 0;
  Instruction instr = {};
};

// Makes the folder of the suite, or empties it.
void AddJobs(std::vector<Job>& jobs, const string& source, const string& out, const string& suite) {
  for (const PrivilegedSuite& s : kPrivilegedSuites)
    if (suite == s.suite) {
      RemoveOldTests(out + "/priv/" + suite);
      jobs.push_back({suite});
      return;
    }
  for (const VectorPlan& plan : kPlans)
    for (int sew : {8, 16, 32, 64}) {
      if (suite != plan.name + Str(sew)) continue;
      RemoveOldTests(out + "/rv64i/" + suite);
      for (const Instruction& instr : ReadPlan(F("{}/testplans/{}.csv", source, plan.name)))
        if (instr.sews & unsigned(sew)) jobs.push_back({suite, &plan, sew, instr});
      return;
    }
  Fail("unknown suite " + suite);
}

}  // namespace

int main(int argc, char** argv) {
  const int threads = argc == 5 ? atoi(argv[4]) : 0;
  if (threads < 1) Fail("usage: act-generator SOURCE OUT SUITE,... JOBS");
  const auto start = std::chrono::steady_clock::now();
  const string out = argv[2];
  const Lines suites = Split(argv[3], ',');
  std::vector<Job> jobs;
  for (const string& suite : std::set<string>(suites.begin(), suites.end())) AddJobs(jobs, argv[1], out, suite);

  std::atomic<size_t> next{0};
  std::atomic<int> files{0};
  std::vector<std::thread> pool;
  for (int i = 0; i < threads; i++)
    pool.emplace_back([&] {
      for (size_t n; (n = next++) < jobs.size();) {
        const Job& job = jobs[n];
        files += job.plan ? WriteInstruction(out, job.suite, *job.plan, job.sew, job.instr)
                          : WritePrivilegedSuite(out, job.suite);
      }
    });
  for (std::thread& t : pool) t.join();
  const std::chrono::duration<double> took = std::chrono::steady_clock::now() - start;
  printf("%d tests in %.1f s\n", files.load(), took.count());
  return 0;
}
