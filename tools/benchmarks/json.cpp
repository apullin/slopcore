// Reads and writes JSON.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>

#include "benchmarks.h"

namespace {

using std::string;

struct Parser {
  const string& path;
  const string text;
  size_t at = 0;

  [[noreturn]] void fail() { Fail(path + ": not JSON at byte " + std::to_string(at)); }
  char next() {  // the next character that is not a space, 0 at the end
    while (at < text.size() && std::isspace(static_cast<unsigned char>(text[at]))) at++;
    return at < text.size() ? text[at] : '\0';
  }
  void take(char c) {
    if (next() != c) fail();
    at++;
  }

  // The four digits after \u, as UTF-8.
  string code() {
    const string digits = text.substr(at, 4);
    char* end;
    const unsigned c = unsigned(std::strtoul(digits.c_str(), &end, 16));
    if (digits.size() < 4 || *end || (c >= 0xd800 && c < 0xe000)) fail();  // no surrogate pairs
    at += 4;
    if (c < 0x80) return {char(c)};
    if (c < 0x800) return {char(0xc0 | c >> 6), char(0x80 | (c & 63))};
    return {char(0xe0 | c >> 12), char(0x80 | (c >> 6 & 63)), char(0x80 | (c & 63))};
  }
  string quoted() {
    take('"');
    string out;
    while (at < text.size() && text[at] != '"') {
      const char c = text[at++];
      if (c != '\\') {
        out += c;
        continue;
      }
      const string from = "\"\\/bfnrt", to = "\"\\/\b\f\n\r\t";
      const char e = at < text.size() ? text[at++] : '\0';
      if (e == 'u') out += code();
      else if (from.find(e) != string::npos) out += to[from.find(e)];
      else fail();
    }
    take('"');
    return out;
  }

  Json value() {
    Json v;
    const char open = next();
    if (open == '{' || open == '[') {
      v.kind = open == '{' ? Json::kObject : Json::kList;
      const char close = open == '{' ? '}' : ']';
      for (at++; next() != close;) {
        if (!v.items.empty()) take(',');
        string name;
        if (open == '{') {
          next();
          name = quoted();
          take(':');
        }
        v.items.emplace_back(name, value());
      }
      at++;
    } else if (open == '"') {
      v = quoted();
    } else {
      const size_t end = std::min(text.size(), text.find_first_of(" \t\r\n,]}", at));
      const string word = text.substr(at, end - at);
      char* rest;
      std::strtod(word.c_str(), &rest);
      if (word == "true" || word == "false") v = word == "true";
      else if (word.empty() || (*rest && word != "null")) fail();
      else if (word != "null") v.kind = Json::kNumber, v.text = word;
      at = end;
    }
    return v;
  }
};

string Quoted(const string& s) {
  string out = "\"";
  for (const char c : s) {
    char code[8];
    std::snprintf(code, sizeof code, "\\u%04x", c);
    if (c == '"' || c == '\\') out += string("\\") + c;
    else if (c >= 0 && c < ' ') out += code;
    else out += c;
  }
  return out + "\"";
}

}  // namespace

const Json* Json::find(const string& name) const {
  for (const auto& [n, value] : items)
    if (n == name) return value.kind == kNull ? nullptr : &value;
  return nullptr;
}

const Json& Json::operator[](const string& name) const {
  const Json* value = find(name);
  if (!value) Fail("no \"" + name + "\" in the JSON file");
  return *value;
}

string Json::get(const string& name) const {
  const Json* value = find(name);
  return value ? value->text : "";
}

Json Object(std::vector<std::pair<string, Json>> items) {
  Json v;
  v.kind = Json::kObject;
  v.items = std::move(items);
  return v;
}

Json List(const std::vector<Json>& values) {
  Json v;
  v.kind = Json::kList;
  for (const Json& value : values) v.items.emplace_back("", value);
  return v;
}

Json ReadJson(const string& path) {
  Parser p{path, ReadFile(path)};
  Json v = p.value();
  if (p.next()) p.fail();
  return v;
}

string ToText(const Json& v, int depth) {
  if (v.kind == Json::kNull) return "null";
  if (v.kind == Json::kString) return Quoted(v.text);
  if (v.kind != Json::kList && v.kind != Json::kObject) return v.text;
  const bool object = v.kind == Json::kObject;
  string out;
  for (const auto& [name, value] : v.items)
    out += (out.empty() ? "\n" : ",\n") + string(size_t(depth) + 1, ' ') + (object ? Quoted(name) + ": " : "") +
           ToText(value, depth + 1);
  if (!out.empty()) out += "\n" + string(size_t(depth), ' ');
  return (object ? "{" : "[") + out + (object ? "}" : "]");
}
