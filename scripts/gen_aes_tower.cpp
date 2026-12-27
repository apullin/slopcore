// Derives the composite-field AES S-box constants in rtl/core/slop_bext_pkg.sv.
//
// Tower used by the RTL:
//   GF(16)   = GF(2)[w]/(w^4 + w + 1), polynomial basis
//   GF(16^2) = GF(16)[z]/(z^2 + z + LAM), element h*z + l packed {h, l}
//
// For every LAM making z^2+z+LAM irreducible and every isomorphism onto the
// AES field GF(2)[x]/(x^8+x^4+x^3+x+1) (a fixed primitive tower generator g is
// mapped to each AES element r with the same minimal polynomial, i.e. each of
// the 8 conjugate roots), build the four 8x8 GF(2) matrices the RTL needs:
//   M_IN_FWD  : AES -> tower
//   M_IN_INV  : inverse affine (linear part), then AES -> tower
//   M_OUT_FWD : tower -> AES, then forward affine (linear part)
//   M_OUT_INV : tower -> AES
// and pick the candidate with minimum total matrix weight (ties: lowest LAM,
// then lowest root). The minimum is unique (LAM=0xA, root 0x1E, weight 110;
// next best 112). Every candidate is checked exhaustively against the S-box
// computed directly from the GF(2^8) inverse + affine definition.
//
//   gen_aes_tower                               print the SV constants of the best candidate
//   gen_aes_tower --check <slop_bext_pkg.sv>    also verify that this file has them (or exit 1)
#include <algorithm>
#include <array>
#include <bitset>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <regex>
#include <string>
#include <vector>

namespace {

using std::string;
using Table = std::array<uint8_t, 256>;
using Matrix = std::array<uint8_t, 8>;  // row o, bit i: coefficient of input bit i in output bit o

[[noreturn]] void fail(const string& what) {
  std::cerr << "gen_aes_tower: " << what << '\n';
  std::exit(1);
}

// ---- the two fields ------------------------------------------------------
uint8_t aes_mul(int a, int b) {
  int r = 0;
  for (; b; b >>= 1) {
    if (b & 1) r ^= a;
    a = a << 1 ^ (a & 0x80 ? 0x11B : 0);
  }
  return static_cast<uint8_t>(r);
}

int g16_mul(int a, int b) {
  int r = 0;
  for (int i = 0; i < 4; ++i)
    if (b >> i & 1) r ^= a << i;
  for (int i = 6; i >= 4; --i)
    if (r >> i & 1) r ^= 0b10011 << (i - 4);
  return r;
}
int g16_inv(int a) {
  for (int b = 1; b < 16; ++b)
    if (g16_mul(a, b) == 1) return b;
  return 0;
}

uint8_t tower_mul(int a, int b, int lam) {
  const int ah = a >> 4, al = a & 15, bh = b >> 4, bl = b & 15, hh = g16_mul(ah, bh);
  return static_cast<uint8_t>((hh ^ g16_mul(ah, bl) ^ g16_mul(al, bh)) << 4 | (g16_mul(hh, lam) ^ g16_mul(al, bl)));
}
uint8_t tower_inv(int t, int lam) {
  const int h = t >> 4, l = t & 15;
  const int d = g16_inv(g16_mul(g16_mul(h, h), lam) ^ g16_mul(h, l) ^ g16_mul(l, l));
  return static_cast<uint8_t>(g16_mul(h, d) << 4 | g16_mul(h ^ l, d));
}
int tower_order(int g, int lam) {
  int k = 1;
  for (int x = g; x != 1; x = tower_mul(x, g, lam)) ++k;
  return k;
}

// ---- the S-box from its definition ---------------------------------------
int rotl8(int v, int n) { return (v << n | v >> (8 - n)) & 0xFF; }
uint8_t affine(int x) {  // linear part of the AES forward affine map
  return static_cast<uint8_t>(x ^ rotl8(x, 1) ^ rotl8(x, 2) ^ rotl8(x, 3) ^ rotl8(x, 4));
}
uint8_t inverse_affine(int y) {  // its inverse
  return static_cast<uint8_t>(rotl8(y, 1) ^ rotl8(y, 3) ^ rotl8(y, 6));
}

Table sbox() {
  Table s;
  for (int x = 0; x < 256; ++x) {
    int inverse = 0;
    for (int y = 1; y < 256; ++y)
      if (aes_mul(x, y) == 1) inverse = y;
    s[x] = affine(inverse) ^ 0x63;
    if (inverse_affine(affine(x)) != x) fail("the affine maps are not inverse to each other");
  }
  return s;
}

// ---- matrices ------------------------------------------------------------
// The matrix of a linear map, given by its values at 1, 2, 4 ... 128.
template <class Map>
Matrix matrix_of(Map map) {
  Matrix m{};
  for (int i = 0; i < 8; ++i)
    for (int o = 0; o < 8; ++o) m[o] |= static_cast<uint8_t>((map(1 << i) >> o & 1) << i);
  return m;
}
int ones(int v) { return static_cast<int>(std::bitset<8>(v).count()); }
int times(const Matrix& m, int x) {
  int y = 0;
  for (int o = 0; o < 8; ++o) y |= (ones(m[o] & x) & 1) << o;
  return y;
}
int weight(const Matrix& m) {
  int w = 0;
  for (const uint8_t row : m) w += ones(row);
  return w;
}

// ---- the candidates ------------------------------------------------------
const char* const kNames[] = {"AES_M_IN_FWD", "AES_M_IN_INV", "AES_M_OUT_FWD", "AES_M_OUT_INV"};
struct Candidate {
  int lam, generator, root, constant;  // constant: AES_C_IN_INV
  std::array<Matrix, 4> matrices;      // in the order of kNames
};
int weight(const Candidate& c) {
  int w = 0;
  for (const Matrix& m : c.matrices) w += weight(m);
  return w;
}

// In the order LAM, root.
std::vector<Candidate> candidates() {
  std::vector<Candidate> found;
  for (int lam = 1; lam < 16; ++lam) {
    bool irreducible = true;
    for (int t = 0; t < 16; ++t) irreducible = irreducible && (g16_mul(t, t) ^ t ^ lam);
    if (!irreducible) continue;
    int generator = 2;
    while (tower_order(generator, lam) != 255) ++generator;
    for (int root = 2; root < 256; ++root) {
      Table to_aes{}, to_tower{};  // generator^k <-> root^k
      for (int k = 0, t = 1, a = 1; k < 255; ++k) {
        to_aes[t] = static_cast<uint8_t>(a);
        to_tower[a] = static_cast<uint8_t>(t);
        t = tower_mul(t, generator, lam);
        a = aes_mul(a, root);
      }
      bool additive = true;  // if not, root has a different minimal polynomial
      for (int a = 0; a < 256; ++a)
        for (int i = 0; i < 8; ++i) additive = additive && to_aes[a ^ 1 << i] == (to_aes[a] ^ to_aes[1 << i]);
      if (!additive) continue;
      found.push_back({lam, generator, root, to_tower[0x05],
                       {matrix_of([&](int x) { return to_tower[x]; }),
                        matrix_of([&](int y) { return to_tower[inverse_affine(y)]; }),
                        matrix_of([&](int v) { return affine(to_aes[v]); }),
                        matrix_of([&](int v) { return to_aes[v]; })}});
    }
  }
  return found;
}

void verify(const Candidate& c, const Table& sbox) {
  const auto& [in_fwd, in_inv, out_fwd, out_inv] = c.matrices;
  for (int x = 0; x < 256; ++x) {
    const int forward = times(out_fwd, tower_inv(times(in_fwd, x), c.lam)) ^ 0x63;
    const int inverse = times(out_inv, tower_inv(times(in_inv, sbox[x]) ^ c.constant, c.lam));
    if (forward != sbox[x] || inverse != x) fail("a candidate computes another S-box");
  }
}

// ---- output --------------------------------------------------------------
template <class... T>
string format(const char* text, T... values) {
  char line[200];
  std::snprintf(line, sizeof line, text, values...);
  return line;
}

std::vector<string> rows(const Matrix& m) {  // {row7, ..., row0}
  std::vector<string> r;
  for (int o = 7; o >= 0; --o) r.push_back("8'b" + std::bitset<8>(m[o]).to_string());
  return r;
}

void print(const std::vector<Candidate>& all) {
  const Candidate& best = all[0];
  std::cout << format("// %zu candidates; best total weight %d (next %d): LAM=0x%X, ", all.size(), weight(best),
                      weight(all[1]), best.lam)
            << format("tower generator 0x%02X -> AES 0x%02X\n", best.generator, best.root)
            << format("localparam logic [3:0] AES_TOWER_LAM = 4'h%X;\n", best.lam);
  for (int i = 0; i < 4; ++i) {
    std::cout << "localparam logic [63:0] " << kNames[i] << " = {  // weight " << weight(best.matrices[i]);
    const auto r = rows(best.matrices[i]);
    for (int k = 0; k < 8; ++k) std::cout << (k % 4 ? ", " : k ? ",\n    " : "\n    ") << r[k];
    std::cout << "};\n";
  }
  std::cout << format("localparam logic [7:0]  AES_C_IN_INV = 8'h%02X;\n", best.constant)
            << "// GF(16) inverse table: [";
  for (int a = 0; a < 16; ++a) std::cout << format("%s'%X'", a ? ", " : "", g16_inv(a));
  std::cout << "]\n";
}

// Whether the SystemVerilog text has the same constants.
bool matches(const Candidate& best, const string& text) {
  const auto find = [&](const string& pattern) {
    std::smatch match;
    return std::regex_search(text, match, std::regex(pattern)) ? match.str(1) : "";
  };
  const auto all = [](const string& part, const string& pattern) {
    const std::regex regex(pattern);
    std::vector<string> found;
    for (std::sregex_iterator i(part.begin(), part.end(), regex), end; i != end; ++i) found.push_back(i->str());
    return found;
  };
  bool ok = find("AES_TOWER_LAM\\s*=\\s*4'h([0-9A-F]+)") == format("%X", best.lam) &&
            find("AES_C_IN_INV\\s*=\\s*8'h([0-9A-F]+)") == format("%02X", best.constant);
  for (int i = 0; i < 4; ++i)
    ok = ok && all(find(string(kNames[i]) + "\\s*=\\s*\\{([^}]*)\\}"), "8'b[01]{8}") == rows(best.matrices[i]);
  std::vector<string> inverses;
  for (int a = 0; a < 15; ++a) inverses.push_back(format("4'h%X: return 4'h%X", a, g16_inv(a)));
  inverses.push_back(format("default: return 4'h%X", g16_inv(15)));
  return ok && all(text, "(4'h[0-9A-F]|default): return 4'h[0-9A-F]") == inverses;
}

}  // namespace

int main(int argc, char** argv) {
  const bool check = argc == 3 && string(argv[1]) == "--check";
  if (argc != 1 && !check) fail("usage: gen_aes_tower [--check <slop_bext_pkg.sv>]");
  const Table table = sbox();
  std::vector<Candidate> all = candidates();
  for (const Candidate& c : all) verify(c, table);
  std::stable_sort(all.begin(), all.end(),
                   [](const Candidate& a, const Candidate& b) { return weight(a) < weight(b); });
  print(all);
  if (!check) return 0;
  std::ifstream file(argv[2]);
  const bool ok = matches(all[0], string(std::istreambuf_iterator<char>(file), {}));
  std::cout << (ok ? "CHECK PASS: committed RTL constants match\n" : "CHECK FAIL: RTL constants differ\n");
  return ok ? 0 : 1;
}
