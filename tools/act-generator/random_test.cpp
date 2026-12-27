// Compares random.cpp, Shuffle and TakeSome with numbers that Python 3.13
// printed for the same seeds and calls.
#include <cstdio>

#include "generator.h"

namespace {

int wrong = 0;

void Expect(const char* what, const std::vector<Int>& got, const std::vector<Int>& want) {
  if (got == want) return;
  wrong++;
  printf("%s: wrong\n", what);
  for (Int v : got) printf("  %s\n", Str(v).c_str());
}

std::vector<Int> Numbers(int count, Int first, Int last) {
  std::vector<Int> numbers;
  for (int i = 0; i < count; i++) numbers.push_back(RandomRange(first, last));
  return numbers;
}

// random.sample(range(size), count)
void Sample(int count, int size, const std::vector<Int>& want) {
  Registers registers;
  std::vector<int> got = registers.TakeSome(count, RegSet((uint64_t(1) << size) - 1));
  Expect("sample", {got.begin(), got.end()}, want);
}

}  // namespace

int main() {
  Seed(0);
  Expect("seed 0", Numbers(1, 0, 0xffffffff), {3626764237});
  Seed(6);
  Numbers(694, 0, 15);  // past the end of the state, 624 words
  Expect("randint, 4 bits", Numbers(6, 0, 15), {13, 11, 13, 9, 4, 8});
  Seed(1);
  Expect("randint, 8 bits", Numbers(6, -128, 127), {-60, -96, 2, -68, 125, 102});
  Seed(2);
  Expect("randint, 64 bits", Numbers(2, -(Int(1) << 63), (Int(1) << 63) - 1),
         {-Int(8180183305176764472), Int(6527092348415079311)});
  Expect("randint, 32 bits", Numbers(1, 0, 0xffffffff), {2925930101});
  Expect("randint, 64 bits, unsigned", Numbers(1, 0, ~uint64_t(0)), {Int(16624349623937101006u)});
  Seed(3);
  std::vector<Int> choices;
  for (int i = 0; i < 8; i++) choices.push_back(Choice<int>({10, 11, 12, 13, 14, 15, 16}));
  Expect("choice", choices, {11, 14, 14, 11, 12, 14, 13, 15});
  Seed(4);
  Sample(2, 32, {15, 19});
  Sample(4, 32, {6, 25, 30, 9});
  Sample(3, 12, {1, 11, 0});
  Sample(7, 32, {25, 17, 29, 9, 31, 24, 1});
  Seed(5);
  std::vector<Int> cards = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
  Shuffle(cards);
  Expect("shuffle", cards, {2, 3, 1, 0, 8, 7, 6, 5, 4, 9});
  Seed("vadd.vvcp_vd");  // the suite's hash gives 697183869
  std::vector<Int> by_name = Numbers(3, 0, 1000);
  Seed(697183869);
  Expect("seed from a name", by_name, Numbers(3, 0, 1000));
  if (!wrong) printf("random numbers: the same as Python's\n");
  return wrong != 0;
}
