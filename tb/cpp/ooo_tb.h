// Shared by the testbenches of rtl/ooo (#187): fields of packed ports,
// random numbers, the count of checks.
#ifndef OOO_TB_H_
#define OOO_TB_H_

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <type_traits>

#include "verilated.h"
#include "verilated_cov.h"

static std::mt19937_64 rng(0x0D0E0F187ULL);
static long checks = 0, fails = 0;
static uint64_t cycle = 0;

static uint64_t Rnd(uint64_t n) { return rng() % n; }
static bool Percent(unsigned p) { return rng() % 100 < p; }

// Bits lsb and up of a port: Verilator has an integer for up to 64 bits
// and an array of 32-bit words for more.
template <class Port>
static bool Bit(const Port& port, int i) {
  if constexpr (std::is_integral_v<Port>) return port >> i & 1;
  else return port[i / 32] >> (i % 32) & 1;
}
template <class Port>
static uint64_t Get(const Port& port, int lsb, int width) {
  uint64_t v = 0;
  for (int i = 0; i < width; i++) v |= uint64_t(Bit(port, lsb + i)) << i;
  return v;
}
template <class Port>
static void Put(Port& port, int lsb, int width, uint64_t v) {
  for (int i = 0; i < width; i++) {
    const int at = lsb + i;
    if constexpr (std::is_integral_v<Port>) {
      port = Port((port & ~(uint64_t(1) << at)) | (v >> i & 1) << at);
    } else {
      port[at / 32] = (port[at / 32] & ~(1u << (at % 32))) | uint32_t(v >> i & 1) << (at % 32);
    }
  }
}

static void Check(const char* what, int lane, uint64_t got, uint64_t want) {
  checks++;
  if (got != want && fails++ < 15)
    std::printf("FAIL cycle %llu %s[%d]: got %llx, want %llx\n", (unsigned long long)cycle, what,
                lane, (unsigned long long)got, (unsigned long long)want);
}

// How often the random input led to something. Never means the test is
// worth less than it says, so that fails.
static void Happened(const char* what, long times) {
  std::printf("  %ld %s\n", times, what);
  Check(what, 0, times > 0, 1);
}

template <class Dut>
static void Clock(Dut* dut) {
  dut->clk_i = 1;
  dut->eval();
  dut->contextp()->timeInc(1);
  dut->clk_i = 0;
  dut->eval();
  dut->contextp()->timeInc(1);
  cycle++;
}

template <class Dut>
static int Finish(Dut* dut, const char* name) {
  dut->final();
  if (const char* path = std::getenv("COV_FILE")) dut->contextp()->coveragep()->write(path);
  std::printf("OOO TB %s %s (%ld checks, %ld wrong)\n", fails ? "FAIL" : "PASS", name, checks, fails);
  return fails != 0;
}

#endif  // OOO_TB_H_
