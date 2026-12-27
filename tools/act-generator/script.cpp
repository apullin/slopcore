// Runs the text of a privileged test (Script in privileged.h).
// Derived from riscv-arch-test: copyright, licences and changes in generator.h.
#include <algorithm>
#include <cctype>

#include "privileged.h"

using std::string;

namespace {

string Digits(uint64_t value, unsigned base, size_t width) {
  string s;
  do s.insert(s.begin(), "0123456789abcdef"[value % base]);
  while (value /= base);
  return s.size() < width ? string(width - s.size(), '0') + s : s;
}

string Formatted(const string& value, const string& format) {
  if (format.empty()) return value;
  if (format == "upper" || format == "lower") {
    string s = value;
    for (char& c : s) c = char(format == "upper" ? toupper(c) : tolower(c));
    return s;
  }
  const uint64_t number = std::stoull(value, nullptr, 0);
  if (format.find('|') != string::npos) return Split(format, '|').at(number);
  if (format == "next") return Str(Int(number) + 1);
  if (format == "bit") return "0x" + Digits(uint64_t(1) << number, 16, 1);
  const size_t width = format.size() > 1 ? std::stoul(format.substr(1)) : 1;
  if (format[0] == 'b') return Digits(number, 2, width);
  if (format[0] == 'x') return Digits(number, 16, width);
  Fail("unknown format " + format);
}

// "a b 0..3" is a, b, 0, 1, 2, 3.
Lines Words(const string& s) {
  Lines words;
  for (const string& word : Split(s, ' ')) {
    const size_t dots = word.find("..");
    if (word.empty()) continue;
    if (dots == string::npos || word.find_first_not_of("0123456789.") != string::npos) {
      words.push_back(word);
      continue;
    }
    const int last = std::stoi(word.substr(dots + 2));
    for (int i = std::stoi(word.substr(0, dots)); i <= last; i++) words.push_back(Str(i));
  }
  return words;
}

// "a<<4|b<<1" with the values of a and b.
uint64_t Sum(const string& terms, const std::map<string, string>& values) {
  uint64_t sum = 0;
  for (const string& term : Split(terms, '|')) {
    const Lines parts = Split(term, '<');
    sum |= std::stoull(values.at(parts.at(0))) << std::stoi(parts.at(2));
  }
  return sum;
}

}  // namespace

string Script::Text(const string& line) const {
  string out;
  size_t at = 0, open;
  while ((open = line.find('{', at)) != string::npos) {
    size_t end = open + 1;
    while (end < line.size() && (isalnum((unsigned char)line[end]) || line[end] == '_')) end++;
    const string name = line.substr(open + 1, end - open - 1);
    size_t close = line.find('}', end);
    // Braces around anything else are only text.
    if (name.empty() || close == string::npos || (line[end] != '}' && line[end] != ':')) {
      out += line.substr(at, open + 1 - at);
      at = open + 1;
      continue;
    }
    auto value = values.find(name);
    if (value == values.end()) Fail("no value for {" + name + "} in: " + line);
    out += line.substr(at, open - at) +
           Formatted(value->second, line[end] == ':' ? line.substr(end + 1, close - end - 1) : "");
    at = close + 1;
  }
  return out + line.substr(at);
}

int Script::Register(const string& name) const {
  auto value = values.find(name);
  const string& number = value == values.end() ? name : value->second;
  if (number.empty() || number.size() > 2 || !isdigit((unsigned char)number[0])) Fail("no register " + name);
  return std::stoi(number);
}

void Script::operator()(const string& text) {
  Lines lines = Split(text, '\n');
  if (lines.size() > 1) {  // R"( and )" are on lines of their own
    if (!lines.front().empty() || !lines.back().empty()) Fail("a script starts and ends with a new line");
    lines.pop_back();
    lines.erase(lines.begin());
  }
  Run(lines, 0, lines.size());
}

void Script::Run(const Lines& lines, size_t at, size_t end) {
  while (at < end) {
    if (Starts(lines[at], "@#")) {
      at++;
      continue;
    }
    const string line = Text(lines[at++]);
    if (line.empty() || line[0] != '@') {
      t.chunk.code.push_back(line);
      continue;
    }
    const string command = line.substr(1, line.find(' ') - 1);
    const string rest = command.size() + 2 < line.size() ? line.substr(command.size() + 2) : "";
    const Lines words = Words(rest);
    auto word = [&](size_t i) { return i < words.size() ? words[i] : ""; };
    Lines more;
    for (; at < end && Starts(lines[at], "@ "); at++) more.push_back(Text(lines[at].substr(2)));

    if (command == "for" || command == "if" || command == "def") {
      size_t middle = 0, close = at;
      for (int depth = 1;; close++) {
        if (close == end) Fail("no @end for " + line);
        if (Starts(lines[close], "@for ") || Starts(lines[close], "@if ") || Starts(lines[close], "@def ")) depth++;
        if (lines[close] == "@else" && depth == 1) middle = close;
        if (lines[close] == "@end" && --depth == 0) break;
      }
      Lines choice(words.begin() + 1, words.end());
      Add(choice, more);
      if (command == "def") {
        parts[words[0]] = {choice, Lines(lines.begin() + long(at), lines.begin() + long(close))};
      } else if (command == "for") {
        for (const string& value : choice) {
          values[words[0]] = value;
          Run(lines, at, close);
        }
      } else if (std::find(choice.begin(), choice.end(), values.at(words[0])) != choice.end()) {
        Run(lines, at, middle ? middle : close);
      } else if (middle) {
        Run(lines, middle + 1, close);
      }
      at = close + 1;
    } else if (command == "let") {
      const string value = rest.size() > word(0).size() ? rest.substr(word(0).size() + 1) : "";
      values[word(0)] = value.find("<<") == string::npos ? value : Str(Int(Sum(value, values)));
    } else if (Ends(command, "regs")) {  // regs, cregs, fregs, cfregs
      if (words.empty()) continue;
      Registers& from = command.find('f') == string::npos ? static_cast<Registers&>(t.x) : t.f;
      const std::vector<int> regs = from.TakeSome(int(words.size()), command[0] == 'c' ? 0xff00 : kAnyReg);
      for (size_t i = 0; i < words.size(); i++) values[words[i]] = Str(regs[i]);
    } else if (command == "pair") {
      const int even = t.x.Take(t.x.free & t.x.free >> 1 & 0x55555555);
      t.x.ClaimPlain(2u << even);
      values[rest] = Str(even);
      values[rest + "_odd"] = Str(even + 1);
    } else if (command == "free" || command == "ffree") {
      std::vector<int> regs;
      for (const string& name : words) regs.push_back(Register(name));
      command == "free" ? t.x.Return(regs) : t.f.Return(regs);
    } else if (command == "chunk") {
      Begin(t, rest);
    } else if (command == "section" || command == "header") {
      const size_t colon = rest.find(": ");
      const string title = values["cp"] = rest.substr(0, colon);
      if (colon != string::npos) more.insert(more.begin(), rest.substr(colon + 2));
      const string banner = Banner(title, Join(more, "\n"));
      command == "header" ? void(t.chunk.header = banner) : t.chunk.code.push_back(banner);
    } else if (command == "case") {
      const size_t bar = rest.find(" | ");
      t.chunk.code.push_back(AddCase(t, rest.substr(0, bar), bar == string::npos ? values.at("cp") : rest.substr(bar + 3),
                                     values.at("cg")));
    } else if (command == "load") {
      t.chunk.code.push_back(LoadInt(t, rest.substr(word(0).size() + word(1).size() + 2), Register(word(0)),
                                     Int(std::stoull(word(1), nullptr, 0))));
    } else if (command == "loadf") {
      t.chunk.code.push_back(LoadFloat(t, word(3), Register(word(0)), Int(std::stoull(word(2), nullptr, 0)),
                                       std::stoi(word(1))));
    } else if (command == "check") {
      t.chunk.code.push_back(CheckInt(t, Register(rest)));
    } else if (command == "checkf") {
      t.chunk.code.push_back(CheckFloat(t, Register(rest)));
    } else if (command == "flags") {
      t.chunk.code.push_back(CheckFlags(t));
    } else if (command == "read" && words.size() == 3) {
      const int reg = Register(word(1)), mask = Register(word(2));
      Add(t.chunk.code, {
          F("  # Read {} into x{}, keep only bits specified by mask, and check against expected.", word(0), reg),
          F("csrr x{}, {}    # Read CSR", reg, word(0)),
          F("and x{}, x{}, x{}    # keep only masked bits {}", reg, reg, mask, values.at("mask")),
          CheckInt(t, reg),
      });
    } else if (command == "read" || command == "write") {
      const int reg = Register(word(1));
      const bool read = command == "read";
      t.chunk.signature++;
      Add(t.chunk.code, {
          read ? F("  # Read {} into x{} and check against expected.", word(0), reg)
               : F("  # Write x{} to {}, read back and check against expected.", reg, word(0)),
          F("RVTEST_SIGUPD_CSR_{}({}, x{}, {}, {}_str)", read ? "READ" : "WRITE", word(0), reg, t.label, t.label),
      });
    } else if (command == "tsbi") {
      t.chunk.code.push_back(TsbiCall(rest));
    } else if (command == "direct") {
      t.chunk.code.push_back(TsbiCallOrDirect(rest, values.at("mode")));
    } else if (command == "access") {
      CsrAccess(*this, {rest});
    } else if (command == "walk") {
      CsrWalk(*this, {rest});
    } else if (parts.count(command)) {
      const Part& part = parts[command];
      string left = rest;
      for (const string& name : part.parameters) {  // the last one is the whole rest
        if (left.empty()) Fail("too few values: " + line);
        const size_t space = &name == &part.parameters.back() ? string::npos : left.find(' ');
        values[name] = left.substr(0, space);
        left = space == string::npos ? "" : left.substr(space + 1);
      }
      Run(part.lines, 0, part.lines.size());
    } else {
      Fail("unknown command: " + line);
    }
  }
}
