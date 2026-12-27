// Size and depth of a circuit of rtl/ooo for the F2's FPGA family.
//
//   ooo_levels TOP [NAME=VALUE ...] [--path] FILE.sv ...
//
// Synthesizes with sv2v and Yosys and follows the netlist from register to
// register. Levels: a LUT and the read of a LUT RAM count one each, a carry
// chain one whatever its length, the multiplexers behind the LUTs of a
// slice (MUXF7 to F9) nothing. Block RAMs begin and end a path, like
// registers. No placement and no wires: this compares designs, only Vivado
// (fpga/scripts/ooo_clock.tcl) says what clock they reach. --path prints the
// longest path, and the levels into other registers. Run it through
// `make -C sim ooo-levels`.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

namespace {

using std::string;
using std::vector;

struct Pin {
  string name;
  int net;                 // -1: a constant
};
struct Cell {
  string type;
  vector<Pin> pins;
};
struct Edge {              // through a cell, from one net to another
  int to, cost, cell;
};
struct Net {
  string name;             // the shortest one, Yosys' own only if there is no other
  vector<Edge> out;
  int waiting = 0;         // edges into it that have not been followed
  int level = 0, loads = 0;
  int from = -1, by = -1;  // net and cell of the longest path
};
struct Netlist {
  vector<Cell> cells;
  vector<Net> nets;
};

[[noreturn]] void fail(const string& msg) {
  std::fprintf(stderr, "ooo_levels: %s\n", msg.c_str());
  std::exit(1);
}
bool starts(const string& s, const char* with) { return s.rfind(with, 0) == 0; }
bool ends(const string& s, const string& with) {
  return s.size() >= with.size() && s.compare(s.size() - with.size(), with.size(), with) == 0;
}
string without_index(const string& s) {
  return !s.empty() && s.back() == ']' ? s.substr(0, s.rfind('[')) : s;
}

// Runs sv2v and Yosys, returns the netlist as BLIF.
string synthesize(const string& top, const vector<string>& params, const string& files) {
  string dir = std::filesystem::temp_directory_path() / "ooo_levels.XXXXXX";
  if (!mkdtemp(dir.data())) fail("no temporary folder");
  const string v = dir + "/in.v", blif = dir + "/out.blif", log = dir + "/log";
  string script = "read_verilog " + v + "; ";
  for (const string& p : params) {
    const size_t eq = p.find('=');
    script += "chparam -set " + p.substr(0, eq) + " " + p.substr(eq + 1) + " " + top + "; ";
  }
  // A dear wire (in ps) makes ABC save levels first and LUTs second. Its
  // script flow3 maps the logic as it is written and rebuilt in three ways
  // and keeps the best. Two of them fail on the carry chains of some
  // circuits; then without them.
  script += "scratchpad -set synth_xilinx.abc9.W 3000; ";
  const string flows[] = {"scratchpad -copy abc9.script.flow3 abc9.script; ",
                          "scratchpad -set abc9.script \"+&scorr; &sweep; &if {W} {D}; &save; "
                          "&st; &syn2; &if {W} {D} {R} -v; &save; &load; &mfs\"; "};
  bool ok = false;
  for (const string& flow : flows) {
    const string run = "sv2v -DSYNTHESIS" + files + " > " + v + " && yosys -q -p '" + script +
                       flow + "synth_xilinx -family xcup -flatten -noiopad -noclkbuf -top " +
                       top + "; write_blif " + blif + "' > " + log + " 2>&1";
    ok = std::system(run.c_str()) == 0;
    if (ok) break;
    if (&flow == flows) std::fprintf(stderr, "ooo_levels: flow3 failed, using the shorter script\n");
  }
  std::ifstream f(ok ? blif : log);
  std::ostringstream text;
  text << f.rdbuf();
  std::filesystem::remove_all(dir);
  if (!ok) fail("synthesis failed\n" + text.str());
  return text.str();
}

// Nets that BLIF connects with a buffer (".names a b", "1 1") are one net.
struct Names {
  std::map<string, int> number;
  vector<int> parent;
  vector<string> text;
  int find(int n) {
    while (parent[size_t(n)] != n) n = parent[size_t(n)] = parent[size_t(parent[size_t(n)])];
    return n;
  }
  int get(const string& s) {
    const auto [it, fresh] = number.emplace(s, int(parent.size()));
    if (fresh) {
      parent.push_back(it->second);
      text.push_back(s);
    }
    return find(it->second);
  }
};

bool better(const string& a, const string& b) {
  const bool own_a = a.find('$') != string::npos, own_b = b.find('$') != string::npos;
  if (own_a != own_b) return own_b;
  return a.size() != b.size() ? a.size() < b.size() : a < b;
}

Netlist read_blif(const string& blif) {
  Netlist n;
  Names names;
  const int constants[] = {names.get("$false"), names.get("$true"), names.get("$undef")};
  std::istringstream in(blif);
  for (string line; std::getline(in, line);) {
    std::istringstream words(line);
    string word;
    words >> word;
    if (word == ".names") {
      string a, b;
      if (words >> a >> b) names.parent[size_t(names.get(a))] = names.get(b);
    } else if (word == ".subckt" || word == ".gate") {
      Cell c;
      words >> c.type;
      while (words >> word) {
        const size_t eq = word.find('=');
        c.pins.push_back({word.substr(0, eq), names.get(word.substr(eq + 1))});
      }
      n.cells.push_back(c);
    }
  }
  n.nets.resize(names.parent.size());
  for (size_t i = 0; i < names.text.size(); i++) {
    string& name = n.nets[size_t(names.find(int(i)))].name;
    if (name.empty() || better(names.text[i], name)) name = names.text[i];
  }
  for (Cell& c : n.cells)
    for (Pin& p : c.pins) {
      p.net = names.find(p.net);
      for (int k : constants) if (p.net == names.find(k)) p.net = -1;
    }
  return n;
}

bool is_register(const Cell& c) { return starts(c.type, "FD"); }
bool is_block_ram(const Cell& c) { return starts(c.type, "RAMB"); }
bool is_ram(const Cell& c) { return starts(c.type, "RAM"); }
bool is_output(const Pin& p) {
  // O, Q, the carry's CO and O[n], and the data of a RAM: DOA, SPO, DPO.
  return p.name[0] == 'O' || p.name[0] == 'Q' || starts(p.name, "CO") || starts(p.name, "DO") ||
         p.name == "SPO" || p.name == "DPO";
}

// ADDRA and DOA are one port of a RAM, DPRA3 and DPO, A3 and SPO or O.
string ram_port(const string& pin) {
  const string name = without_index(pin);
  if (starts(name, "ADDR") || starts(name, "DO")) return name.substr(name.size() - 1);
  return starts(name, "DP") ? "second" : "first";
}

// Levels from an input to an output of a cell, -1 if there is no way.
int cost(const Cell& c, const Pin& in, const Pin& out) {
  if (is_register(c) || is_block_ram(c)) return -1;   // clocked, a block RAM also to read
  if (is_ram(c)) {         // read address to the data of its port; writes are clocked
    const bool address = starts(in.name, "ADDR") || starts(in.name, "DPRA") || in.name[0] == 'A';
    return address && ram_port(in.name) == ram_port(out.name) ? 1 : -1;
  }
  if (starts(c.type, "CARRY")) return in.name[0] == 'C' ? 0 : 1;
  return starts(c.type, "MUXF") || c.type == "INV" ? 0 : 1;
}

// The longest way to every net.
void follow(Netlist* n) {
  for (size_t i = 0; i < n->cells.size(); i++) {
    const Cell& c = n->cells[i];
    for (const Pin& in : c.pins) {
      if (is_output(in) || in.net < 0) continue;
      n->nets[size_t(in.net)].loads++;
      for (const Pin& out : c.pins) {
        const int k = is_output(out) && out.net >= 0 ? cost(c, in, out) : -1;
        if (k < 0) continue;
        n->nets[size_t(in.net)].out.push_back({out.net, k, int(i)});
        n->nets[size_t(out.net)].waiting++;
      }
    }
  }
  vector<int> ready;
  for (size_t i = 0; i < n->nets.size(); i++) if (!n->nets[i].waiting) ready.push_back(int(i));
  size_t done = 0;
  while (!ready.empty()) {
    const int a = ready.back();
    ready.pop_back();
    done++;
    for (const Edge& e : n->nets[size_t(a)].out) {
      Net& b = n->nets[size_t(e.to)];
      const int level = n->nets[size_t(a)].level + e.cost;
      if (b.from < 0 || level > b.level) {
        b.level = level;
        b.from = a;
        b.by = e.cell;
      }
      if (--b.waiting == 0) ready.push_back(e.to);
    }
  }
  if (done != n->nets.size()) fail("combinational loop");
}

int ram_luts(const string& type) {
  static const std::map<string, int> luts = {
      {"RAM32M16", 8}, {"RAM64M8", 8}, {"RAM32M", 4}, {"RAM64M", 4}, {"RAM32X1D", 2},
      {"RAM64X1D", 2}, {"RAM128X1D", 4}, {"RAM32X1S", 1}, {"RAM64X1S", 1}};
  const auto it = luts.find(type);
  if (it == luts.end()) fail("unknown RAM " + type);
  return it->second;
}

void print_path(const Netlist& n, int net) {
  vector<string> steps;
  char line[1024];
  for (; n.nets[size_t(net)].from >= 0; net = n.nets[size_t(net)].from) {
    const Net& x = n.nets[size_t(net)];
    std::snprintf(line, sizeof line, "  %2d %-9s %s, %d loads", x.level,
                  n.cells[size_t(x.by)].type.c_str(), x.name.c_str(), x.loads);
    steps.push_back(line);
  }
  std::printf("     register  %s, %d loads\n", n.nets[size_t(net)].name.c_str(),
              n.nets[size_t(net)].loads);
  for (size_t i = steps.size(); i-- > 0;) std::printf("%s\n", steps[i].c_str());
}

}  // namespace

int main(int argc, char** argv) {
  string top, title, files;
  vector<string> params;
  bool path = false;
  for (int i = 1; i < argc; i++) {
    const string a = argv[i];
    if (a == "--path") path = true;
    else if (ends(a, ".sv")) files += " " + a;
    else if (a.find('=') != string::npos) params.push_back(a);
    else if (top.empty()) top = a;
    else fail("two top modules: " + top + " and " + a);
  }
  if (top.empty() || files.empty()) fail("usage: ooo_levels TOP [NAME=VALUE ...] [--path] FILE.sv ...");

  Netlist n = read_blif(synthesize(top, params, files));
  follow(&n);

  // A path ends in a register or a RAM write. into: by the name of the register.
  int luts = 0, ram = 0, blocks = 0, registers = 0;
  vector<int> last;
  std::map<string, int> into;
  for (const Cell& c : n.cells) {
    luts += starts(c.type, "LUT");
    registers += is_register(c);
    if (is_block_ram(c)) blocks += starts(c.type, "RAMB36") ? 2 : 1;
    else if (is_ram(c)) ram += ram_luts(c.type);
    if (!is_register(c) && !is_ram(c)) continue;
    string group = c.type;
    for (const Pin& p : c.pins)
      if (is_register(c) && p.name == "Q") group = without_index(n.nets[size_t(p.net)].name);
    for (const Pin& p : c.pins)
      if (!is_output(p) && p.net >= 0) {
        last.push_back(p.net);
        int& level = into[group];
        level = std::max(level, n.nets[size_t(p.net)].level);
      }
  }
  std::sort(last.begin(), last.end());
  last.erase(std::unique(last.begin(), last.end()), last.end());
  if (last.empty()) fail("no registers in " + top);
  const auto by_level = [&](int a, int b) { return n.nets[size_t(a)].level < n.nets[size_t(b)].level; };
  const int worst = *std::max_element(last.begin(), last.end(), by_level);
  const int levels = n.nets[size_t(worst)].level;
  const long count = std::count_if(last.begin(), last.end(),
                                   [&](int a) { return n.nets[size_t(a)].level == levels; });
  title = top;
  for (const string& p : params) title += " " + p;
  std::printf("%s: levels %d (%ld ends), LUTs %d + %d as RAM, registers %d", title.c_str(),
              levels, count, luts, ram, registers);
  if (blocks) std::printf(", block RAMs of 18 Kbit %d", blocks);
  std::printf("\n");
  if (path) {
    print_path(n, worst);
    vector<std::pair<int, string>> order;
    for (const auto& [name, level] : into) order.push_back({-level, name});
    std::sort(order.begin(), order.end());
    if (order.size() > 12) order.resize(12);
    std::printf("  into:");
    for (const auto& [level, name] : order) std::printf(" %s %d", name.c_str(), -level);
    std::printf("\n");
  }
  return 0;
}
