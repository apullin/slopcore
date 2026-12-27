// Writes the official RISC-V tests that are not files in riscv-arch-test:
// its vector suites and part of its privileged ones exist only as a Python
// generator (generators/testgen). This is the part of that generator which
// our suites need. The output is the same, byte for byte (compare.sh).
//
// Derived from riscv-arch-test,
// https://github.com/riscv-non-isa/riscv-arch-test, commit 6af53584, and
// changed: rewritten in C++, RV64 only.
//   Copyright (C) 2025 Harvey Mudd College & Oklahoma State University,
//   UET Lahore, Habib University
//   Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
//   SPDX-License-Identifier: Apache-2.0 AND BSD-3-Clause
// BSD-3-Clause is for some of the cp_custom_... coverpoints in vx.cpp, vls.cpp
// and vf.cpp (generators/testgen/scripts/custom), Apache-2.0 for all the rest.
// The texts are in COPYING.APACHE and COPYING.BSD.
//
// The order of the random numbers is part of the output, also of those for
// registers. Two draws in the arguments of one function call have no fixed
// order in C++; in a list in braces they have.
//
// Where the original does something odd, so does this: only the same output
// shows that no test is missing. What it does not know stops it (Fail).
//
// Every suite has its own file with its own tables: vx.cpp, vls.cpp, vf.cpp,
// privileged.cpp. The other files are common to them.
#ifndef SLOP_ACT_GENERATOR_H_
#define SLOP_ACT_GENERATOR_H_

#include <cstdint>
#include <initializer_list>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using Int = __int128;  // holds signed and unsigned 64-bit values
using Lines = std::vector<std::string>;

// ---- text.cpp ----

// A number that may have been a float in the original (LMUL and EMUL): 2 and
// 2.0 are the same number, but print differently.
struct Num {
  double value;
  bool is_float;
  Num(int v) : value(v), is_float(false) {}
  Num(double v) : value(v), is_float(true) {}
  bool operator==(Num o) const { return value == o.value; }
  bool operator<(Num o) const { return value < o.value; }
};
Num operator*(Num a, Num b);
Num operator/(Num a, Num b);  // always a float
Num Max(Num a, Num b);        // a if they are equal
int Whole(Num lmul);          // registers of a group: 1 if LMUL is a fraction

[[noreturn]] void Fail(const std::string& message);

std::string Str(Int v);
std::string Str(Num v);
inline std::string Str(int v) { return std::to_string(v); }
inline std::string Str(const char* s) { return s; }
inline std::string Str(const std::string& s) { return s; }
std::string Fill(const char* text, std::initializer_list<std::string> values);
// F("v{}, v{}", 1, 2) is "v1, v2".
template <class... T>
std::string F(const char* text, const T&... values) {
  return Fill(text, {Str(values)...});
}
std::string Pad(int v, int width);  // 7, 3: "007"
// 0x and at least `bits` / 4 digits; a negative number as `bits` wide.
// Up to 64 bits.
std::string Hex(Int v, int bits);

bool Starts(const std::string& s, const std::string& with);
bool Ends(const std::string& s, const std::string& with);
Lines Split(const std::string& s, char at);
std::string Join(const Lines& lines, const std::string& between);
void Add(Lines& to, const Lines& more);

// ---- random.cpp: the numbers of Python's `random` ----

void Seed(const std::string& name);  // the suite's own hash of the name
void Seed(uint32_t value);
size_t Below(size_t n);                                       // 0 to n-1
Int RandomRange(Int first, Int last, bool nonzero = false);   // both included
Int RandomInt(int bits, bool is_signed = true);
template <class T>
T Choice(const std::vector<T>& from) {
  if (from.empty()) Fail("nothing to choose from");
  return from[Below(from.size())];
}
template <class T>
void Shuffle(std::vector<T>& v) {
  for (size_t i = v.size(); i-- > 1;) std::swap(v[i], v[Below(i + 1)]);
}

// ---- registers.cpp ----

using RegSet = uint32_t;  // bit N: register N
constexpr RegSet kAnyReg = ~0u, kNotX0 = ~1u, kNotV0 = ~1u;

// Take... picks free registers at random, Claim takes the given ones, which
// must be free, Return gives them back.
struct Registers {
  RegSet free = ~0u;
  int Take(RegSet from = kAnyReg);
  std::vector<int> TakeSome(int count, RegSet from = kAnyReg);
  void ClaimPlain(RegSet regs);
  void Return(RegSet regs) { free |= regs; }
  void Return(const std::vector<int>& regs);
};

// The signature, data, temporary and link pointers live in four of the
// registers. If a test needs one of these, they move, and Claim returns the
// code for that.
struct IntRegisters : Registers {
  int sig = 2, data = 3, temp = 4, link = 5;
  IntRegisters() { ClaimPlain(Special()); }
  RegSet Special() const { return 1u << sig | 1u << data | 1u << temp | 1u << link; }
  Lines Claim(RegSet regs);
};
struct FloatRegisters : Registers {
  int temp = 4;
  FloatRegisters() { ClaimPlain(1u << temp); }
  void Claim(int reg);
};

// ---- vector registers: the operands may overlap ----

// Operands of an instruction. They are bits, so an unsigned holds a set.
enum Operand : unsigned {
  kVd = 1, kVs1 = 2, kVs2 = 4, kVs3 = 8,
  kRd = 16, kRs1 = 32, kRs2 = 64, kFd = 128, kFs1 = 256,
  kImm = 512, kMask = 1024,
  // In an Overlap: register v0, and only a part of a group of registers.
  kV0 = 2048, kTop = 4096, kBottom = 8192, kNotFirst = 16384,
  kVectors = kVd | kVs1 | kVs2 | kVs3,
};
constexpr int kOperands = 9;
constexpr Operand kVectorList[] = {kVd, kVs1, kVs2, kVs3};
Operand OperandOf(const std::string& name);  // "vs2"
const char* NameOf(Operand op);

// Pairs of operands that must not share a register, e.g. {kVd | kBottom, kVs2}.
using Overlaps = std::vector<std::pair<unsigned, unsigned>>;
// For masked tests.
inline const Overlaps kNotTheMask = {{kVs1, kV0}, {kVs2, kV0}, {kVd, kV0}, {kVs3, kV0}};

struct VectorRegisters : Registers {
  struct Group { int first = 0, count = 0; };  // count 0: none
  std::map<int, int> taken;                    // temporary groups: first, count
  Group operand[4];
  int TakeGroup(int lmul, RegSet from = kAnyReg);
  // First registers of the free groups of lmul * segments registers.
  std::vector<int> FreeGroups(int lmul, int segments) const;
  void Allocate(Operand op, int reg, int count, bool may_overlap = false);
  void Release(Operand op);    // what no other operand still holds
  void ReturnGroup(int reg);   // from TakeGroup, or a single register
};

// ---- plan.cpp: testplans/NAME.csv ----

struct Instruction {
  std::string name, type;
  unsigned sews = 0;  // the sum of 8, 16, 32 and 64 as far as supported
  Lines coverpoints;
};
std::vector<Instruction> ReadPlan(const std::string& path);

// ---- test.cpp: test cases and what they check ----

struct Values {  // of a vector register
  std::vector<Int> elements;
  int eew = 0;
};

// Test cases that stay together in one file.
struct Chunk {
  Lines code;
  std::string header;              // comment before the first of a coverpoint
  std::vector<Int> data;           // loaded through the data pointer
  Lines raw_data, strings;
  std::vector<const std::pair<const std::string, Values>*> values;
  int signature = 0;               // room for it, in entries
  int cases = 0;
  std::string split;               // privileged: starts a new file of this name
  int first_sig = 2, first_data = 3, last_sig = 2;  // pointer registers
};

struct Format;
struct Test;

// What the name of a vector instruction says.
struct InstructionInfo {
  int segments = 1;
  int eew = 0, index_eew = 0;  // of a load or store, 0: not there
  double extends = 0;          // vzext.vf4: 0.25
  int whole = 0;               // whole registers: vl4re8.v
};

// Everything that is known while the tests of one instruction or of one
// privileged suite are made.
struct Test {
  std::string suite;
  int xlen = 64;  // 0: privileged tests, which are built for both
  std::string instr, coverpoint;
  const Format* format = nullptr;
  int sew = 0;
  InstructionInfo info;

  IntRegisters x;
  FloatRegisters f;
  VectorRegisters v;

  std::map<std::string, Values> values;  // by label
  std::string label;                     // of the test case
  int cases = 0;
  bool open = false;                     // `chunk` is being filled
  Chunk chunk;
  std::vector<Chunk> chunks;             // finished ones
};

Chunk& Begin(Test& t, const std::string& split = "");  // ends the open one
Chunk& End(Test& t);
// Starts a test case; returns its label as a line of code.
std::string AddCase(Test& t, const std::string& bin, const std::string& coverpoint,
                    const std::string& covergroup = "");
std::string Banner(const std::string& title, const std::string& description = "");
std::string LoadInt(Test& t, const std::string& name, int reg, Int value);
std::string LoadFloat(Test& t, const std::string& name, int reg, Int value, int bits);
// Compare a result with the signature.
std::string CheckInt(Test& t, int reg);
std::string CheckFlags(Test& t);
std::string CheckFloat(Test& t, int reg);

// ---- output.cpp ----

struct FileOptions {
  std::string folder, name;    // folder/name-00.S, and folder/ in its first line
  Lines defines;
  // Extensions; "Sm|U" stands for one of the two. march: empty if the same.
  Lines extensions, march;
};
std::vector<std::vector<const Chunk*>> SplitChunks(const std::vector<const Chunk*>& chunks,
                                                   int cases_per_file);
void WriteTest(const std::string& out, int xlen, const FileOptions& options, int number,
               const std::vector<const Chunk*>& chunks);
// Makes the folder, or empties it of the tests of an earlier run.
void RemoveOldTests(const std::string& folder);

// ---- edges.cpp ----

extern const Lines kVectorEdges;     // "zero", "one", ...
extern const Lines kLoadStoreEdges;  // for the index of a load or store
const Lines& FloatEdges();           // "pos0", "neg0", ...
Int FloatEdge(const std::string& name, int sew);
const std::vector<Int>& IntEdges();  // for x registers
const std::vector<int>& ImmEdges(bool is_signed);
// Registers the edge value as values of `op` and returns their label. suffix:
// width of the elements, e.g. "emul2", "emulf4", "eew1", "f", "f_emul2".
std::string EdgeLabel(Test& t, Operand op, const std::string& edge, const std::string& suffix);

// ---- vector.cpp ----

constexpr int kVlenMax = 1024;
enum : int { kVlmax = -1, kRandomVl = -2, kNoVl = -3 };  // instead of a VL
std::string VlName(int vl);

// Masks that the test computes; any other name is a label with values.
extern const char kMaskZeros[], kMaskOnes[], kMaskAllButOne[], kMaskHalfAndOne[];

// The operands and settings of one test case. What is not set (register -1,
// no value, empty label) is chosen at random.
struct Params {
  int reg[kOperands] = {-1, -1, -1, -1, -1, -1, -1, -1, -1};
  int& operator[](Operand op) { return reg[__builtin_ctz(op)]; }
  int operator[](Operand op) const { return reg[__builtin_ctz(op)]; }
  std::string source[4];  // labels of the values in the vector registers
  std::string& values(Operand op) { return source[__builtin_ctz(op)]; }
  std::optional<Int> rs1, rs2, fs1;  // values
  std::string base;                  // label in rs1 of a load or store
  std::optional<int> imm;
  std::string mask;                  // empty: not masked
  std::string vxrm;                  // "rnu", ...
  std::optional<int> frm;
  Num lmul = 1;
  int vl = kNoVl;
  bool ta = false, ma = false;
  bool length = false;     // checks whole registers, otherwise the first element
  // RandomParams sets these:
  int temp = -1;           // temporary register
  bool agnostic = false;   // vd overlaps a source with another EEW
};

struct Code {
  Lines setup, test, check;
};

// How the instructions of a type (column Type of the test plan) are written.
struct Format {
  const char* type;
  Code (*write)(Test&, Params&);
  unsigned needs;       // operands; kMask: v0 is one of them
  Overlaps apart = {};  // which of them must not overlap
  unsigned wide = 0, masks = 0, scalars = 0;  // operands of 2*SEW, masks, one element
  unsigned flags = 0;
  // Values for the operands if any random ones will not do.
  std::vector<Int> (*elements)(int count, int eew, Operand op) = nullptr;
};
enum FormatFlag : unsigned {
  kUnsigned = 1,       // the immediate
  kSaturates = 2,      // sets vxsat
  kKeepsAll = 4,       // moves elements: vs2 is loaded up to VLMAX
  kSourceFirst = 8,    // vd, vs1, vs2 instead of vd, vs2, vs1
  kCompress = 16,
  kMoveWhole = 32,     // vmv4r.v
  kFloat = 64,         // sets frm, checks fflags
  kLoad = 128, kStore = 256, kIndexed = 512, kStrided = 1024,
};
bool Has(const Test& t, unsigned flag);

InstructionInfo ReadName(const std::string& instr, const std::string& type);
Num BaseLmul(const Test& t);                    // the LMUL of most tests
double SizeOf(const Test& t, Operand op);       // EEW of its elements / SEW
// Registers that must not overlap for this instruction, and if they do.
Overlaps KeepApart(const Test& t);
bool Overlapping(const Test& t, const Params& p, const Overlaps& apart, Num lmul);
// Fills in at random what `preset` leaves open, and takes the registers for
// it. Those in `preset` the caller takes, or not, as the original does.
Params RandomParams(Test& t, Num lmul, const Params& preset = {}, const Overlaps& apart = {});
// Values for a label; the same label must not get others.
void SetValues(Test& t, const std::string& label, int eew, const std::vector<Int>& elements);
void SetRandomValues(Test& t, const std::string& label, int eew, int count);

// Pieces of a test.
void UseValues(Test& t, const std::string& label);  // puts them into the file
struct Load {
  Operand op;
  int vl, sew;
  Num lmul;
  int segments = 1;
  bool only_tail = false;  // fill with a constant instead of the values
};
// vl_reg: register with the random VL, or -1. Return it after the last use.
Lines LoadVectors(Test& t, const Params& p, const std::vector<Load>& loads, int* vl_reg);
std::string SetVtype(const Params& p, int sew, int vl_reg, bool vlmax = false);
Lines SetMask(Test& t, const Params& p, bool vd_is_v0 = false);
std::string LmulFlag(Num lmul);  // "2", "f4"
struct CheckOptions {
  bool mask_result = false, compress = false, scalar = false;
  int mask_reg = 0, segments = 1;
};
// The check that fits p.length. lmul is only used if it is set.
Lines CheckVector(Test& t, const Params& p, Num lmul, int sew, const CheckOptions& options = {});
Lines CheckMaskAtVlmax(Test& t, const Params& p);
// Puts #if around the code if not every core can run it.
void OnlyIfSupported(Code& c, Num lmul, int eew = 0, int index_eew = 0);
void SetRounding(Test& t, const Params& p, Code& c);  // frm and fflags, last step

// A test case: "# Testcase WHAT", then the code of the format.
Chunk& WriteCase(Test& t, Params& p, const std::string& what, const std::string& bin);
void ReturnRegisters(Test& t, const Params& p);
// RandomParams, WriteCase and ReturnRegisters
Chunk& RandomCase(Test& t, Num lmul, const Params& preset, const Overlaps& apart,
                  const std::string& what, const std::string& bin);

// ---- formats.cpp: for the tables of formats of more than one suite ----

constexpr unsigned kVV = kVd | kVs2 | kVs1, kVX = kVd | kVs2 | kRs1, kVF = kVd | kVs2 | kFs1,
                   kVI = kVd | kVs2 | kImm;
constexpr unsigned kNotFirst1 = kVs1 | kNotFirst, kNotFirst2 = kVs2 | kNotFirst;
Code Arithmetic(Test& t, Params& p);
Code MaskResult(Test& t, Params& p);
Code Reduction(Test& t, Params& p);
Code ToScalar(Test& t, Params& p);

// ---- the suites ----

// Makes the tests of all coverpoints that start with `prefix`, unless a
// longer prefix fits. t.coverpoint is the whole name; a name with an end that
// the function does not know must stop the program.
struct Coverpoint {
  const char* prefix;
  void (*write)(Test&);
};
extern const std::vector<Coverpoint> kCommonCoverpoints;  // coverpoints.cpp
extern const std::vector<Coverpoint> kVxCoverpoints;      // vx.cpp
extern const std::vector<Coverpoint> kVlsCoverpoints;     // vls.cpp
extern const std::vector<Coverpoint> kVfCoverpoints;      // vf.cpp
extern const std::vector<Format> kVxFormats, kVlsFormats, kVfFormats;

// The end of a coverpoint's name, "" if there is none: "nv0".
std::string Suffix(const Test& t, const std::string& name);
// The number in a word like "lmul4" or "emul2max", or -1 if it is not one.
int NumberIn(const std::string& word, const std::string& before, const std::string& after = "");
[[noreturn]] void Unknown(const Test& t);  // this coverpoint

struct PrivilegedSuite {
  const char* suite;
  const char* generator;  // name of the Python function: the seed depends on it
  void (*write)(Test&);
  Lines extensions, march = {}, defines = {};
};
extern const std::vector<PrivilegedSuite> kPrivilegedSuites;  // privileged.cpp

#endif  // SLOP_ACT_GENERATOR_H_
