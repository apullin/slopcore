// Draws random numbers and writes assembly: what both generators share.
//
// A seed gives the same program everywhere. For that, draw no two numbers in
// the arguments of one call: C++ does not say which comes first. In a list in
// braces it does.
#ifndef SLOP_RANDOM_WRITER_H_
#define SLOP_RANDOM_WRITER_H_

#include <initializer_list>
#include <random>
#include <string>
#include <utility>
#include <vector>

using Words = std::vector<std::string>;

struct Writer {
  std::mt19937_64 random;
  std::string out;
  int labels = 0;

  int from(int lo, int hi) { return lo + int(random() % uint64_t(hi - lo)); }  // without hi
  std::string number(int lo, int hi) { return std::to_string(from(lo, hi)); }
  bool chance(int percent) { return from(0, 100) < percent; }
  std::string one(const Words& words) { return words[size_t(from(0, int(words.size())))]; }
  int label() { return ++labels; }
  // Not std::shuffle, whose order depends on the library.
  template <typename T>
  void shuffle(std::vector<T>* v) {
    for (int i = int(v->size()); i > 1; i--) std::swap((*v)[size_t(i - 1)], (*v)[size_t(from(0, i))]);
  }

  // One instruction: its name, then the operands.
  void put(std::initializer_list<std::string> words) {
    int n = 0;
    for (const std::string& w : words) out += (n == 0 ? "\t" : n == 1 ? " " : ", ") + w, n++;
    out += "\n";
  }
  void place(int label) { out += "L" + std::to_string(label) + ":\n"; }
};

#endif  // SLOP_RANDOM_WRITER_H_
