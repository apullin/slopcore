// The random numbers of Python's module `random`: the Mersenne Twister
// MT19937 (Matsumoto and Nishimura, 1998) and Python's way to seed it and to
// make ranges from it. random_test.cpp has known values.
#include "generator.h"

namespace {

constexpr int kWords = 624;
// One generator per thread: a test is written by one thread from its seed on.
thread_local uint32_t state[kWords];
thread_local int position = kWords;

void Fill(uint32_t seed) {
  state[0] = seed;
  for (int i = 1; i < kWords; i++)
    state[i] = 1812433253u * (state[i - 1] ^ state[i - 1] >> 30) + i;
  position = kWords;
}

uint32_t Next() {
  if (position == kWords) {
    for (int i = 0; i < kWords; i++) {
      uint32_t y = (state[i] & 0x80000000u) | (state[(i + 1) % kWords] & 0x7fffffffu);
      state[i] = state[(i + 397) % kWords] ^ y >> 1 ^ (y & 1 ? 0x9908b0dfu : 0);
    }
    position = 0;
  }
  uint32_t y = state[position++];
  y ^= y >> 11;
  y ^= y << 7 & 0x9d2c5680u;
  y ^= y << 15 & 0xefc60000u;
  return y ^ y >> 18;
}

// Random.getrandbits: the lowest word comes first.
Int Bits(int count) {
  Int value = 0;
  for (int at = 0; at < count; at += 32) {
    int left = count - at;
    value |= Int(left < 32 ? Next() >> (32 - left) : Next()) << at;
  }
  return value;
}

// Random._randbelow
Int BelowWide(Int n) {
  if (n <= 0) Fail("empty range of random numbers");
  int bits = 0;
  while (n >> bits) bits++;
  Int value;
  do value = Bits(bits);
  while (value >= n);
  return value;
}

}  // namespace

// init_by_array with a key of one word, which is what random.seed(int) does.
void Seed(uint32_t value) {
  Fill(19650218);
  int i = 1;
  auto wrap = [&i] {
    if (++i == kWords) {
      state[0] = state[kWords - 1];
      i = 1;
    }
  };
  for (int k = 0; k < kWords; k++) {
    state[i] = (state[i] ^ (state[i - 1] ^ state[i - 1] >> 30) * 1664525u) + value;
    wrap();
  }
  for (int k = 0; k < kWords - 1; k++) {
    state[i] = (state[i] ^ (state[i - 1] ^ state[i - 1] >> 30) * 1566083941u) - i;
    wrap();
  }
  state[0] = 0x80000000u;
}

void Seed(const std::string& name) {
  uint32_t hash = 0;
  for (unsigned char c : name) hash = hash * 31 + c;
  Seed(hash);
}

size_t Below(size_t n) { return size_t(BelowWide(Int(n))); }

Int RandomRange(Int first, Int last, bool nonzero) {
  if (nonzero && first == 0) first = 1;
  else if (nonzero && last == 0) last = -1;
  Int value;
  do value = first + BelowWide(last - first + 1);
  while (nonzero && value == 0);
  return value;
}

Int RandomInt(int bits, bool is_signed) {
  Int half = Int(1) << (bits - 1);
  return is_signed ? RandomRange(-half, half - 1) : RandomRange(0, 2 * half - 1);
}
