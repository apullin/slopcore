// Text and numbers (generator.h).
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "generator.h"

using std::string;

void Fail(const string& message) {
  fprintf(stderr, "act-generator: %s\n", message.c_str());
  std::_Exit(1);  // not exit: other threads are still at work
}

Num operator*(Num a, Num b) {
  Num r(a.value * b.value);
  r.is_float = a.is_float || b.is_float;
  return r;
}
Num operator/(Num a, Num b) { return a.value / b.value; }
Num Max(Num a, Num b) { return a < b ? b : a; }
int Whole(Num lmul) { return lmul < 1 ? 1 : int(lmul.value); }

string Str(Int v) {
  bool negative = v < 0;
  unsigned __int128 rest = negative ? -(unsigned __int128)v : v;
  string s;
  do s.insert(s.begin(), char('0' + int(rest % 10)));
  while (rest /= 10);
  return negative ? "-" + s : s;
}

string Str(Num v) {
  char s[32];
  bool whole = v.value == int64_t(v.value);
  snprintf(s, sizeof s, !v.is_float ? "%.0f" : whole ? "%.1f" : "%.17g", v.value);
  return s;
}

string Fill(const char* text, std::initializer_list<string> values) {
  string out;
  auto value = values.begin();
  const char* at = text;
  while (const char* next = strstr(at, "{}")) {
    if (value == values.end()) Fail(string("too few values for: ") + text);
    out.append(at, next).append(*value++);
    at = next + 2;
  }
  if (value != values.end()) Fail(string("too many values for: ") + text);
  return out.append(at);
}

string Pad(int v, int width) {
  string s = std::to_string(v);
  return string(size_t(width) > s.size() ? width - s.size() : 0, '0') + s;
}

string Hex(Int v, int bits) {
  if (v < 0) v += Int(1) << bits;
  if (v >> 64) Fail("does not fit in 64 bits: " + Str(v));
  char s[24];
  snprintf(s, sizeof s, "0x%0*llx", bits / 4, (unsigned long long)v);
  return s;
}

bool Starts(const string& s, const string& with) { return s.compare(0, with.size(), with) == 0; }
bool Ends(const string& s, const string& with) {
  return s.size() >= with.size() && s.compare(s.size() - with.size(), with.size(), with) == 0;
}

Lines Split(const string& s, char at) {
  Lines parts;
  size_t from = 0, to;
  while ((to = s.find(at, from)) != string::npos) {
    parts.push_back(s.substr(from, to - from));
    from = to + 1;
  }
  parts.push_back(s.substr(from));
  return parts;
}

string Join(const Lines& lines, const string& between) {
  string s;
  for (size_t i = 0; i < lines.size(); i++) s += (i ? between : "") + lines[i];
  return s;
}

void Add(Lines& to, const Lines& more) { to.insert(to.end(), more.begin(), more.end()); }
