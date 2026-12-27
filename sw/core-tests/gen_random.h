// The numbers that Python's random module gives for the same seed. The
// programs that use them (gen_page_rand.cpp, sw/sdk/tests/crypto_lib/cases.cpp)
// were in Python once, and their tests have not changed.
#ifndef SLOP_CORE_TESTS_GEN_RANDOM_H_
#define SLOP_CORE_TESTS_GEN_RANDOM_H_

#include <cstdint>
#include <random>

struct PythonSeed {
  using result_type = uint32_t;
  uint32_t seed;
  template <class Iter>
  void generate(Iter mt, Iter end) const {
    const auto n = static_cast<uint32_t>(end - mt);
    mt[0] = 19650218;
    const auto mixed = [&](uint32_t i) { return static_cast<uint32_t>(mt[i - 1] ^ mt[i - 1] >> 30); };
    for (uint32_t i = 1; i < n; ++i) mt[i] = 1812433253 * mixed(i) + i;
    uint32_t i = 1;
    const auto next = [&] {
      if (++i < n) return;
      mt[0] = mt[n - 1];
      i = 1;
    };
    for (uint32_t k = 0; k < n; ++k, next()) mt[i] = (mt[i] ^ 1664525 * mixed(i)) + seed;
    for (uint32_t k = 1; k < n; ++k, next()) mt[i] = (mt[i] ^ 1566083941 * mixed(i)) - i;
    mt[0] = 0x80000000;
  }
};
inline std::mt19937 rng;

// Python's random(), 0 <= x < 1.
inline double real() {
  const auto high = rng() >> 5, low = rng() >> 6;
  return (static_cast<double>(high) * 67108864 + static_cast<double>(low)) / 9007199254740992;
}

// Python's randrange(n), 0 <= x < n.
inline int below(int n) {
  int bits = 0;
  while (n >> bits) ++bits;
  for (;;) {
    const int v = static_cast<int>(rng() >> (32 - bits));
    if (v < n) return v;
  }
}

#endif  // SLOP_CORE_TESTS_GEN_RANDOM_H_
