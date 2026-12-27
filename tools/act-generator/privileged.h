// What the privileged suites share, and Vf32/Vf64 with them.
// Derived from riscv-arch-test: copyright, licences and changes in generator.h.
#ifndef SLOP_ACT_PRIVILEGED_H_
#define SLOP_ACT_PRIVILEGED_H_

#include "generator.h"

// ---- tsbi.cpp ----

// Code that runs an instruction (csrr, csrw, csrs, csrc, lw, ld, sw or sd) in
// the mode that may: the trap handler executes the instruction word in a0. A
// "# comment" after the instruction is kept.
std::string TsbiCall(const std::string& instr);
// The same for a CSR instruction, or only the instruction if `mode` (M, S or
// U) may access the CSR.
std::string TsbiCallOrDirect(const std::string& instr, const std::string& mode);

// ---- script.cpp ----

// A privileged test is the text of its code. In it "{name}" stands for a
// value: a number of a register that @regs has taken, a value of a loop, or
// one set in C++ with s["name"]. {i:b2} is binary with 2 digits, {i:x3}
// hexadecimal with 3, {i:bit} is 1 << i in hexadecimal, {i:next} is i + 1, {i:a|b} is a if i is 0
// and b if it is 1, {s:upper} is in capitals, {s:lower} in small letters. {cg}
// is the covergroup, {cp} the coverpoint.
// A line that starts with @ is a command:
//   @chunk [SPLIT]     starts a chunk, with SPLIT also a file of this name
//   @section NAME: TEXT
//   @ MORE TEXT        comment before the tests of the coverpoint NAME
//   @header NAME: TEXT the same as the header of the chunk
//   @let a TEXT        sets {a}; @let a b<<4|c<<2 to the sum of numbers
//   @regs a b          takes x registers at random; @fregs f registers, @cregs
//                      and @cfregs those from 8 to 15
//   @pair a            an even register {a} and the next one {a_odd}
//   @free a b          returns them; @ffree
//   @case BIN | NAME   starts a test case, "| NAME" for another coverpoint
//   @check a           compares xa with the signature; @checkf fa, @flags fflags
//   @read CSR a [m]    reads the CSR into xa [keeps the bits xm = {mask}], compares
//   @write CSR a       writes xa into the CSR, reads it back, compares
//   @tsbi INSTR        TsbiCall; @direct INSTR: TsbiCallOrDirect in mode {mode}
//   @access CSR        CsrAccess; @walk CSR: CsrWalk
//   @load a VALUE NAME LoadInt; @loadf a BITS VALUE NAME: LoadFloat
//   @for a 1 2 5..7    repeats the lines up to @end with these values
//   @ VALUE            one more value, which may have spaces
//   @if a 1 2          the lines up to @else or @end if a has one of the values
//   @def NAME a b      makes the lines up to @end a command, @NAME 1 2. The
//                      last value may have spaces.
//   @# TEXT            a comment in the script
struct Script {
  struct Part {
    Lines parameters, lines;
  };
  Test& t;
  std::map<std::string, std::string> values = {};
  std::map<std::string, Part> parts = {};  // from @def

  std::string& operator[](const std::string& name) { return values[name]; }
  int Register(const std::string& name) const;
  std::string Text(const std::string& line) const;  // with the values
  void operator()(const std::string& text);
  void Run(const Lines& lines, size_t at, size_t end);
};

// ---- csr.cpp ----

struct Csr {
  std::string name;
  std::optional<uint64_t> mask = {};  // bits to compare, all without it
};
// A value that a field must not read back, because it is reserved: always, or
// unless `gate` is defined.
struct Reserved {
  const char* field;
  int lsb, width;
  uint64_t value;
  const char* gate = nullptr;
};
struct WalkOptions {
  int start_bit = 0;
  bool zeros = true;           // also walk a 0
  std::vector<Reserved> reserved = {};
  bool masked_writes = false;  // write only the bits of the mask
};
// Writes ones and zeros, sets and clears all bits.
void CsrAccess(const Script& s, const Csr& csr, bool masked_writes = false);
// Sets and clears every bit.
void CsrWalk(const Script& s, const Csr& csr, const WalkOptions& options = {});
// Addresses in stvec, sepc, ...: one chunk for each CSR.
void AddressCsrs(Test& t, const std::string& group, const std::string& split, const std::vector<std::string>& csrs);
void TrapValueCsr(Test& t, const std::string& group, const std::string& csr);  // stval, mtval
// CSRs that must trap, by number: {first, last}.
using CsrRanges = std::vector<std::pair<int, int>>;
void ForbiddenCsrs(Test& t, const std::string& group, const std::string& split, const CsrRanges& ranges,
                   const std::string& description);
void ReadOnlyCsrs(Test& t, const std::string& group, const std::string& split, const CsrRanges& ranges);
// Makes two commands for S and Sm:
//   @sweep_sd CSR   writes all values of SD, FS, XS and VS into sstatus or mstatus
//   @sweep_sret     sret in S-mode with all values of SPP, SPIE and SIE. {bin_end},
//                   {text_end} and {back} are the ends of the bin and of comments.
void AddStatusSweeps(Script& s);
extern const uint64_t kSstatusMask;
extern const std::vector<Csr> kSupervisorCsrs;

// ---- the suites that are not in privileged.cpp ----

void ExceptionsS(Test& t);  // exceptions.cpp
void ExceptionsSm(Test& t);
void ExceptionsU(Test& t);
void Sstvala(Test& t);

void ExceptionsF(Test& t);  // exceptions_ext.cpp
void ExceptionsZaamo(Test& t);
void ExceptionsZalrsc(Test& t);
void ExceptionsZc(Test& t);

// Interrupts in M, S or U mode; the tests boot in S or M mode.
void InterruptsS(Test& t, const std::string& mode);  // interrupts.cpp
void InterruptsSm(Test& t, const std::string& mode);

void ZicntrS(Test& t);  // counters.cpp
void ZicntrSm(Test& t);
void ZicntrU(Test& t);

void Sm(Test& t);  // sm.cpp

void SmF(Test& t);  // state.cpp
void SmV(Test& t);
void SmVF(Test& t);
void ZicsrF(Test& t);

#endif  // SLOP_ACT_PRIVILEGED_H_
