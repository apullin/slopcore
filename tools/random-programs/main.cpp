// Runs random programs on builds of the core and on Spike.
//
//   random-programs [seeds=1-20] [jobs=2] [out=DIR] [spike=PATH] SIMULATOR...
//
// Two programs for each seed. The first runs on every simulator (builds of
// core_tb), and on Spike if there is one. The second also uses the test
// device and is interrupted by a timer at random times. All must retire the
// same instructions with the same results. What the timer adds is left out.
//
// The hard cases that happened are counted (measure.cpp), and the run fails
// if one never did. The files of a program that fails stay in DIR.
#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

#include "programs.h"

namespace {

using std::string;
using std::to_string;

struct Options {
  uint64_t first = 1, last = 20;
  int jobs = 2;
  string out = "build/random-programs", spike;
  std::vector<string> simulators;
};

// The ISA string must not promise less than the programs use.
const char kMarch[] = "rv64gc_zba_zbb_zbc_zbs_zbkb_zcb";
const char kSpike[] = " --isa=rv64gc_zba_zbb_zbc_zbs_zbkb_zcb_zicntr --priv=msu --triggers=0"
                      " --pmpregions=16 --pmpgranularity=4 --instructions=20000000 -l --log-commits";
const char kBus[] = " --mem-lat 1:6 --mem-gap 2 --mem-ready 70";

bool Call(const string& command) { return std::system(command.c_str()) == 0; }

string LastLine(const string& path) {
  std::ifstream in(path);
  string line, last;
  while (std::getline(in, line))
    if (!line.empty()) last = line;
  return last;
}

// Runs one program everywhere; returns what went wrong.
string Program(const Options& o, uint64_t seed, bool device, Counts* counts) {
  const string base = o.out + "/" + to_string(seed) + (device ? "-device" : "");
  std::ofstream(base + ".S") << Generate(seed, device);
  const char* gcc = std::getenv("RISCV_GCC");
  if (!Call(string(gcc ? gcc : "riscv64-unknown-elf-gcc") + " -march=" + kMarch +
            " -mabi=lp64 -static -mcmodel=medany -nostdlib -nostartfiles -Wl,-n,-Ttext=0x80000000 " + base +
            ".S -o " + base + ".elf"))
    return "  does not assemble\n";

  string wrong;
  Run first;
  auto check = [&](const string& name, const Run& run, bool ended) {
    if (!ended) wrong += "  " + name + ": did not reach the end\n";
    const string difference = Compare(first, run, name == "Spike");
    if (!difference.empty()) wrong += "  " + name + ": " + difference + "\n";
  };
  for (const string& simulator : o.simulators) {
    const string name = simulator.substr(simulator.rfind('/') + 1), file = base + "." + name;
    const bool passed =
        Call(simulator + " " + base + ".elf 3000000 --drain 64 +slop_trace=" + file + ".trace" + kBus +
             " --mem-seed " + to_string(seed) + (device ? " --irq-timer-every 300" : "") + " > " + file +
             ".log 2>&1");
    if (!passed) wrong += "  " + LastLine(file + ".log") + "\n";
    bool ended;
    const Run run = ReadCore(file + ".trace", device, &ended);
    if (&simulator == &o.simulators[0]) {
      first = run;
      *counts = Measure(base + ".elf", file + ".trace", base + ".packed");
      if (counts->empty()) wrong += "  the core model cannot read the trace\n";
    }
    check(name, run, ended);
  }
  if (!o.spike.empty() && !device) {
    if (!Call(o.spike + kSpike + " --log=" + base + ".spike " + base + ".elf")) wrong += "  Spike failed\n";
    bool ended;
    const Run run = ReadSpike(base + ".spike", &ended);
    check("Spike", run, ended);
    (*counts)["instructions compared with Spike"] = run.size();
  }
  if (wrong.empty())
    for (const auto& f : std::filesystem::directory_iterator(o.out))
      if (f.path().string().compare(0, base.size() + 1, base + ".") == 0) std::filesystem::remove(f.path());
  return wrong;
}

}  // namespace

int main(int argc, char** argv) {
  Options o;
  for (int i = 1; i < argc; i++) {
    const string a = argv[i], value = a.substr(a.find('=') + 1);
    if (a.rfind("seeds=", 0) == 0) {
      o.first = o.last = std::strtoull(value.c_str(), nullptr, 10);
      if (value.find('-') != string::npos)
        o.last = std::strtoull(value.c_str() + value.find('-') + 1, nullptr, 10);
    } else if (a.rfind("jobs=", 0) == 0) {
      o.jobs = std::max(1, std::atoi(value.c_str()));
    } else if (a.rfind("out=", 0) == 0) {
      o.out = value;
    } else if (a.rfind("spike=", 0) == 0) {
      o.spike = value;
    } else {
      o.simulators.push_back(a);
    }
  }
  if (o.simulators.empty() || o.last < o.first) {
    std::fprintf(stderr, "random-programs [seeds=1-20] [jobs=2] [out=DIR] [spike=PATH] SIMULATOR...\n");
    return 2;
  }
  std::filesystem::create_directories(o.out);

  std::atomic<uint64_t> next{2 * o.first};
  std::mutex mutex;
  Counts total;
  int failed = 0;
  auto work = [&] {
    for (uint64_t i; (i = next++) < 2 * (o.last + 1);) {
      Counts counts;
      const string wrong = Program(o, i / 2, i % 2, &counts);
      const std::lock_guard<std::mutex> lock(mutex);
      for (const auto& [what, count] : counts)
        total[what] = what == kLongest ? std::max(total[what], count) : total[what] + count;
      if (wrong.empty()) continue;
      failed++;
      std::printf("FAIL seed %" PRIu64 "%s\n%s", i / 2, i % 2 ? ", with the device" : "", wrong.c_str());
      std::fflush(stdout);
    }
  };
  std::vector<std::thread> pool;
  for (int i = 0; i < o.jobs; i++) pool.emplace_back(work);
  for (std::thread& t : pool) t.join();

  bool all = !total.empty();
  for (const auto& [what, count] : total) {
    std::printf("%10" PRIu64 "  %s%s\n", count, what.c_str(), count ? "" : ": NEVER HAPPENED");
    all &= count > 0;
  }
  std::printf("random programs: %" PRIu64 " on %zu builds%s, %d failed\n", 2 * (o.last - o.first + 1),
              o.simulators.size(), o.spike.empty() ? "" : " and Spike", failed);
  return failed || !all;
}
