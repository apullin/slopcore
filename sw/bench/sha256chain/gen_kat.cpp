// Prints the expected results of the sha256chain benchmarks as a C header.
// Their Makefiles run it, so the answers always match the iteration count the
// image is built for:
//
//   gen_kat chain <hashes>   > sha256chain_kat_<hashes>.h
//   gen_kat bulk  <kib>      > sha256chain_bulk_kat_<kib>.h
//
// The inputs are defined exactly as in sha256_kat.c:
//   seed(j)[k] = (k + 17 j) mod 256          (lane j; single chains use j = 0)
//   message[i] = (x_i >> 16) & 0xff, x_i = x_{i-1} * 1103515245 + 12345
//                mod 2^32, x_0 = 12345        (bulk buffer)
// and the chain is h_{i+1} = H(h_i), h_0 = seed, over the whole digest.
//
// H is written here from FIPS 180-4 and shares nothing with the benchmarks'
// own SHA-256, not even the table of constants. No library is needed, because
// the benchmarks are also built on the F2 host.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

constexpr int kLanes = 16;
using Bytes = std::vector<uint8_t>;

// ---- SHA-256 -------------------------------------------------------------
// The first 32 bits after the point of the square root (n = 2) or the cube
// root (n = 3) of p: the last 32 bits of the largest x with x^n <= p * 2^(32n).
uint32_t root_fraction(int p, int n) {
  const auto limit = static_cast<unsigned __int128>(p) << 32 * n;
  uint64_t x = 0;
  for (uint64_t bit = 1ull << 40; bit; bit >>= 1) {
    unsigned __int128 power = x | bit;
    for (int i = 1; i < n; ++i) power *= x | bit;
    if (power <= limit) x |= bit;
  }
  return static_cast<uint32_t>(x);
}

struct Constants {  // sections 4.2.2 and 5.3.3
  std::array<uint32_t, 64> round;
  std::array<uint32_t, 8> start;
};
Constants constants() {
  Constants c{};
  for (int p = 2, count = 0; count < 64; ++p) {
    bool prime = true;
    for (int d = 2; d < p; ++d) prime = prime && p % d != 0;
    if (!prime) continue;
    if (count < 8) c.start[count] = root_fraction(p, 2);
    c.round[count++] = root_fraction(p, 3);
  }
  return c;
}

uint32_t rotr(uint32_t x, int n) { return x >> n | x << (32 - n); }

Bytes sha256(Bytes message) {
  static const Constants k = constants();
  const uint64_t bits = 8 * message.size();
  message.push_back(0x80);
  while (message.size() % 64 != 56) message.push_back(0);
  for (int i = 56; i >= 0; i -= 8) message.push_back(static_cast<uint8_t>(bits >> i));

  std::array<uint32_t, 8> hash = k.start;
  for (size_t block = 0; block < message.size(); block += 64) {
    uint32_t w[64] = {};
    for (int i = 0; i < 64; ++i) w[i / 4] = w[i / 4] << 8 | message[block + i];
    for (int t = 16; t < 64; ++t)
      w[t] = (rotr(w[t - 2], 17) ^ rotr(w[t - 2], 19) ^ w[t - 2] >> 10) + w[t - 7] +
             (rotr(w[t - 15], 7) ^ rotr(w[t - 15], 18) ^ w[t - 15] >> 3) + w[t - 16];
    auto working = hash;
    auto& [a, b, c, d, e, f, g, h] = working;
    for (int t = 0; t < 64; ++t) {
      const uint32_t t1 = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k.round[t] + w[t];
      const uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
      std::rotate(working.begin(), working.end() - 1, working.end());  // b = a, c = b ...
      a = t1 + t2;
      e += t1;
    }
    for (int i = 0; i < 8; ++i) hash[i] += working[i];
  }
  Bytes digest;
  for (const uint32_t word : hash)
    for (int i = 24; i >= 0; i -= 8) digest.push_back(static_cast<uint8_t>(word >> i));
  return digest;
}

// ---- the benchmarks' inputs ----------------------------------------------
Bytes seed(int lane) {
  Bytes s;
  for (int k = 0; k < 32; ++k) s.push_back(static_cast<uint8_t>(k + 17 * lane));
  return s;
}

Bytes chain(Bytes h, int n) {
  while (n-- > 0) h = sha256(h);
  return h;
}

Bytes message(int n) {
  uint32_t x = 12345;
  Bytes m;
  while (n-- > 0) {
    x = x * 1103515245 + 12345;
    m.push_back(static_cast<uint8_t>(x >> 16));
  }
  return m;
}

// ---- the header ----------------------------------------------------------
std::string list(const Bytes& data) {
  std::string s;
  char byte[8];
  for (const uint8_t b : data) {
    std::snprintf(byte, sizeof byte, "0x%02x", b);
    s += (s.empty() ? "" : ", ") + std::string(byte);
  }
  return "{" + s + "}";
}

void print(const char* name, const Bytes& data) {
  std::cout << "static const uint8_t " << name << "[32] = " << list(data) << ";\n";
}
void print(const char* name, const std::vector<Bytes>& lanes) {
  std::cout << "static const uint8_t " << name << "[" << kLanes << "][32] = {";
  for (int j = 0; j < kLanes; ++j) std::cout << (j ? ",\n    " : "\n    ") << list(lanes[j]);
  std::cout << "};\n";
}

}  // namespace

int main(int argc, char** argv) {
  const std::string mode = argc == 3 ? argv[1] : "";
  const int n = argc == 3 ? std::atoi(argv[2]) : 0;
  if ((mode != "chain" && mode != "bulk") || n < 1) {
    std::cerr << "usage: gen_kat chain <hashes> | bulk <kib>\n";
    return 1;
  }
  std::cout << "/* Generated by sw/bench/sha256chain/gen_kat.cpp; do not edit. */\n#include <stdint.h>\n";
  std::vector<Bytes> lanes;
  if (mode == "chain") {
    for (int j = 0; j < kLanes; ++j) lanes.push_back(chain(seed(j), n / kLanes + (j < n % kLanes)));
    std::cout << "#define KAT_CHAIN_HASHES " << n << "\n/* h_n, h_0 = seed(0) */\n";
    print("kat_chain_sha256", chain(seed(0), n));
    std::cout << "/* RVV: lane j runs n/16 (+1 for j < n%16) steps from seed(j) */\n";
    print("kat_chain_lanes", lanes);
  } else {
    const Bytes all = message(n * 1024);
    const size_t part = all.size() / kLanes;
    for (int j = 0; j < kLanes; ++j) lanes.emplace_back(all.begin() + j * part, all.begin() + (j + 1) * part);
    for (Bytes& lane : lanes) lane = sha256(lane);
    std::cout << "#define KAT_BULK_KIB " << n << "\n/* digest of the whole buffer */\n";
    print("kat_bulk_sha256", sha256(all));
    std::cout << "/* RVV: SHA-256 of each of the 16 equal segments */\n";
    print("kat_bulk_lanes", lanes);
  }
  return std::cout.flush() ? 0 : 1;
}
