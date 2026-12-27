// Tests that write CSRs and read them back (privileged.h).
// Derived from riscv-arch-test: copyright, licences and changes in generator.h.
#include <cctype>

#include "privileged.h"

using std::string;

namespace {

// The mask in the register {mask_reg} and as text.
void LoadMask(Script& s, uint64_t mask, bool split) {
  s["mask"] = Hex(mask, 4);
  s["low"] = Hex(uint32_t(mask), 4);
  s["decimal"] = Str(Int(mask));
  s(split && mask >> 32 ? R"(
#if __riscv_xlen == 64
LI(x{mask_reg}, {mask})    # Load 64-bit mask
#else
LI(x{mask_reg}, {low})   # Load 32-bit mask (upper bits of {mask} are ignored)
#endif
)" : "LI(x{mask_reg}, {decimal})    # Load mask ({mask})");
}

string AddressMask(int held_low) { return Str(-(Int(1) << held_low)); }

}  // namespace

const uint64_t kSstatusMask = 1 << 1 | 1 << 5 | 1 << 8 | 3 << 9 |  // SIE, SPIE, SPP, VS
                              3 << 13 | 3 << 15 | 1 << 18 | 1 << 19 | 1 << 23 |  // FS, XS, SUM, MXR, SPELP
                              uint64_t(1) << 31 | uint64_t(1) << 63;  // SD
const std::vector<Csr> kSupervisorCsrs = {
    {"sstatus", kSstatusMask}, {"stvec", 2}, {"scounteren"}, {"sscratch"},
    {"sepc"}, {"stval"}, {"sip", 0xffff}, {"sie", 0xffff}};

void AddStatusSweeps(Script& s) {
  s["mask"] = Hex(kSstatusMask, 4);
  s["low"] = Hex(uint32_t(kSstatusMask), 4);
  s(R"(
@def sweep_sd csr
SET_MSB(x{reg1}) # put a 1 in the msb of x{reg1} (XLEN-1)
csrr x{save}, {csr}        # read and save {csr}
  # set up x{reg3} with {csr} except SD, FS, XS, VS cleared
not x{reg2}, x{reg1}              # x{reg2} has all but msb set
and x{reg3}, x{save}, x{reg2} # clear SD bit
LI(x{reg2}, 0x1E600)              # x{reg2} has all FS, XS, VS bits set (bits [14:13], [16:15], [10:9], respectively)
not x{reg2}, x{reg2}              # x{reg2} has all but FS, XS, VS bits set
and x{reg3}, x{reg3}, x{reg2}     # clear FS, XS, VS bits
@for sd 0 1
@for fs 0..3
@for xs 0..3
@for vs 0..3
@let binname sd_{sd}_fs_{fs:b2}_xs_{xs:b2}_vs_{vs:b2}
@let fields fs<<13|xs<<15|vs<<9

@if csr sstatus
# Testcase: set sstatus to sd = {sd}, fs = {fs:b2}, xs = {xs:b2}, vs = {vs:b2}
LI(x{check}, 0x{fields:x8})  # fs = {fs:b2} xs = {xs:b2} vs = {vs:b2}
@else
# fs = {fs:b2} xs = {xs:b2} vs = {vs:b2}
LI(x{check}, 0x{fields:x8})
@end
@if sd 1
or x{check}, x{check}, x{reg1}      # set SD bit
@end
or x{check}, x{check}, x{reg3}   # value to write to {csr} with SD/FS/XS/VS bits set/clear
@case {binname}
@write {csr} check
@end
@end
@end
@end

csrw {csr}, x{save}    # restore CSR
@end
@def sweep_sret
@for spp 0 1
@for spie 0 1
@for sie 0 1
@let binname spp_{spp}_spie_{spie}_sie_{sie}{bin_end}
@let fields spp<<8|spie<<5|sie<<1

# Testcase: sret from s-mode with spp = {spp}, spie = {spie}, sie = {sie}{text_end}
LI(x{check}, 0x{fields:x8}) # spp = {spp} spie = {spie} sie = {sie}
or x{check}, x{check}, x{reg1}          # value to write to sstatus with SPP/SPIE/SIE bits set/clear
LA(x{reg3}, 1f)             # return address after sret
csrw sepc, x{reg3}          # set sepc to return address.
csrw sstatus, x{check}       # write sstatus with SPP/SPIE/SIE bits set/clear
@case {binname}_wval
sret                   # test sret instruction
addi x{check}, zero, -1              # should not be executed
1:                         # sret should return to here
@check check
RVTEST_TSBI_GOTO_SMODE{back}
#if __riscv_xlen == 64
LI(x{reg3}, {mask})    # sstatus mask
#else
LI(x{reg3}, {low})    # sstatus mask (low 32 bits)
#endif
@read sstatus check reg3
@end
@end
@end
@end
)");
}

void CsrAccess(const Script& outer, const Csr& csr, bool masked_writes) {
  Script s = outer;
  s["csr"] = csr.name;
  s["what"] = masked_writes ? "mask" : "all 1s";
  s["m"] = csr.mask ? " mask_reg" : "";
  s(R"(
@regs save temp check{m}

# CSR Access Tests for {csr}
csrr x{save}, {csr}    # Save CSR
)");
  if (csr.mask) LoadMask(s, *csr.mask, true);
  s(masked_writes ? "mv x{temp}, x{mask_reg}    # Apply mask to value being written"
                  : "LI(x{temp}, -1)             # write all 1s");
  s(R"(
@case {csr}_csrrw1
csrw {csr}, x{temp}    # Write {what} to CSR
@read {csr} check{m}

@case {csr}_csrrw0
csrw {csr}, zero   # Write all 0s to CSR
@read {csr} check{m}

@case {csr}_csrs_all
csrs {csr}, x{temp}    # Set {what}
@read {csr} check{m}

@case {csr}_csrrc_all
csrc {csr}, x{temp}    # Clear {what}
@read {csr} check{m}
csrw {csr}, x{save}       # Restore CSR
@free save temp check{m}
)");
}

namespace {

// Reads back after a write of reserved values to these fields. They may hold
// any other value; the rest of the CSR is compared.
void CheckReserved(Script s, uint64_t mask, const std::vector<Reserved>& fields) {
  Lines names;
  for (const Reserved& f : fields) {
    mask &= ~(((uint64_t(1) << f.width) - 1) << f.lsb);
    names.push_back(f.field);
  }
  s["fields"] = Join(names, ", ");
  s["mask"] = Hex(mask, 4);
  s(R"(
  # {fields:upper} written with a reserved value; legalization is implementation-defined,
  # so check the other bits exactly and only check {fields:upper} for a legal (non-reserved) value.
LI(x{others}, {mask})    # Load mask excluding {fields:upper}
@case {bin}
@read {csr} check others
)");
  for (const Reserved& f : fields) {
    s["field"] = f.field;
    s["lsb"] = Str(f.lsb);
    s["msb"] = Str(f.lsb + f.width - 1);
    s["ones"] = Str((1 << f.width) - 1);
    s["value"] = Str(Int(f.value));
    s(R"(
@case {bin}_{field}_legal
csrr x{check}, {csr}    # Re-read CSR to check {field:upper}
srli x{check}, x{check}, {lsb}
andi x{check}, x{check}, {ones}    # extract {field:upper} (bits {msb}:{lsb})
xori x{check}, x{check}, {value}
snez x{check}, x{check}    # 1 if {field:upper} is not the reserved value 0b{value:b}
@check check
)");
  }
}

void CheckWalk(Script& s, const Csr& csr, const std::vector<Reserved>& reserved, int bit, bool ones) {
  // What the walk has written into the field?
  std::vector<Reserved> always, gated;
  for (const Reserved& f : reserved) {
    const uint64_t field = (uint64_t(1) << f.width) - 1;
    const uint64_t written = (ones ? uint64_t(1) << bit : ~(uint64_t(1) << bit)) >> f.lsb & field;
    if (written == f.value) (f.gate ? gated : always).push_back(f);
  }
  const uint64_t mask = csr.mask.value_or(~uint64_t(0));
  s["bin"] = F("{}_{}_bit_{}", csr.name, ones ? "set" : "clr", bit);
  if (gated.empty() && !always.empty()) return CheckReserved(s, mask, always);
  if (gated.empty()) return s("\n@case {bin}\n@read {csr} check{m}\n");
  if (gated.size() > 1 || !always.empty()) Fail("two reserved values in " + s["bin"]);
  s["gate"] = gated[0].gate;
  s["field"] = gated[0].field;
  s(R"(
#ifdef {gate}
@case {bin}
@read {csr} check{m}
#else // no {gate}: the value written to {field:upper} is reserved
)");
  Script other = s;
  for (char& c : other["gate"]) c = char(tolower(c));
  other("@let bin {bin}_no{gate}");
  CheckReserved(other, mask, gated);
  s("#endif // {gate}");
}

}  // namespace

void CsrWalk(const Script& outer, const Csr& csr, const WalkOptions& options) {
  Script s = outer;
  s["csr"] = csr.name;
  s["m"] = csr.mask ? " mask_reg" : "";
  s["w"] = options.reserved.empty() ? "" : "others";
  s["first"] = Str(options.start_bit);
  s["one"] = Str(1 << options.start_bit);
  s["masked"] = Str(options.masked_writes);
  s(R"(
@regs save temp walk check{m}
@regs {w}

# CSR Walk Tests for {csr}
csrr x{save}, {csr}      # Save CSR
LI(x{walk}, {one})              # 1 in bit {first}
)");
  if (csr.mask) LoadMask(s, *csr.mask, false);
  if (options.zeros) s("LI(x{temp}, -1)             # x{temp} = all 1s");
  for (bool ones : {true, false}) {
    if (!ones && !options.zeros) break;
    s["ones"] = Str(ones);
    if (!ones) s("LI(x{walk}, {one})            # 1 in bit {first}");
    for (int bit = options.start_bit; bit < 64; bit++) {
      s["bit"] = Str(bit);
      if (bit == 32) s("\n\n#if __riscv_xlen == 64\n");
      s["all"] = s[options.masked_writes ? "mask_reg" : "temp"];
      s(R"(
@if ones 1
csrw {csr}, zero    # clear all bits
@else
csrw {csr}, x{all}   # set all (possibly masked) bits
@end
@if masked 1
and x{check}, x{walk}, x{mask_reg} # mask walking 1
@end
@let bits {walk}
@if masked 1
@let bits {check}
@end
@if ones 1
csrs {csr}, x{bits}     # set walking 1 in column {bit}
@else
csrc {csr}, x{bits}     # clear walking 0 in column {bit}
@end
)");
      CheckWalk(s, csr, options.reserved, bit, ones);
      s("slli x{walk}, x{walk}, 1      # walk the 1");
    }
    s("\n#endif\n\n");
  }
  s(R"(
csrw {csr}, x{save}            # restore CSR
@free save temp walk check{m} {w}
)");
}

void AddressCsrs(Test& t, const string& group, const string& split, const std::vector<string>& csrs) {
  Script s{t, {{"cg", group}, {"split", split}, {"names", Join(csrs, ",")}}};
  s(R"(
@chunk {split}
@header cp_{{names}}_vaddr_walk{1,0}, cp_{{names}}_vaddr_{pc,scratch}: Write every valid virtual address as a walking 1 (0s in the msbs) and a walking 0 (1s in the msbs)
@ to registers that hold addresses. Canonical addresses have bits XLEN-1:VALEN-1 equal, so bits
@ low..VALEN-2 are walked; requires Sv32 or Sv39 and extends the walk to Sv48/Sv57 when supported.
@ Also write two physical addresses — the current pc and the scratch area — which are valid even when
@ address translation is off, so those tests are not gated on Sv* support
)");
  for (const string& csr : csrs) {
    // The two low bits of stvec are the mode and stay 0.
    const int held_low = Ends(csr, "tvec") ? 2 : 0;
    s["csr"] = csr;
    s["all"] = AddressMask(held_low);
    s["low"] = Str((1 << held_low) - 1);
    s(R"(
@chunk
@regs save walk check

# {csr} must hold physical addresses even when address translation is off
csrr x{save}, {csr}      # Save CSR

# Testcase: {csr} = current pc
auipc x{walk}, 0
@case pc | cp_{csr}_vaddr_pc
csrw {csr}, x{walk}    # directly follows the auipc so the value is this csrw's pc - 4
@read {csr} check

# Testcase: {csr} = address within scratch
LA(x{walk}, scratch)
addi x{walk}, x{walk}, 0xA8    # low byte 0xA8 lets coverage recognize this value
@case scratch | cp_{csr}_vaddr_scratch
csrw {csr}, x{walk}
@read {csr} check
csrw {csr}, x{save}            # restore CSR
@free save walk check
@regs save ones walk check

# Valid virtual address walk tests for {csr}
#if defined(SV39_SUPPORTED) || defined(SV32_SUPPORTED)
csrr x{save}, {csr}      # Save CSR
LI(x{ones}, {all})    # all 1s with bits 0b{low:b} held low
)");
    for (int one : {1, 0}) {
      s["one"] = Str(one);
      s(R"(

# Walking {one:0s|1s} through {csr} with {one:1s|0s} in the msbs
)");
      for (int bit = held_low; bit < 56; bit++) {
        s["bit"] = Str(bit);
        s(R"(
@if bit 32
#ifdef SV39_SUPPORTED
@end
@if bit 38
#ifdef SV48_SUPPORTED
@end
@if bit 47
#ifdef SV57_SUPPORTED
@end
@if one 1

# Testcase: {csr} = bit {bit} set, 0s elsewhere
LI(x{walk}, {bit:bit})
@case walking1_{bit} | cp_{csr}_vaddr_walk1
csrw {csr}, x{walk}
@read {csr} check
@else

# Testcase: {csr} = bit {bit} clear, 1s elsewhere
LI(x{walk}, {bit:bit})
xor x{check}, x{ones}, x{walk}    # clear bit {bit}
@case walking0_{bit} | cp_{csr}_vaddr_walk0
@write {csr} check
@end
)");
      }
      s(R"(
#endif // SV57_SUPPORTED
#endif // SV48_SUPPORTED
#endif // SV39_SUPPORTED
)");
    }
    s(R"(
csrw {csr}, x{save}            # restore CSR
#endif // defined(SV39_SUPPORTED) || defined(SV32_SUPPORTED)
@free save ones walk check
)");
  }
}

void TrapValueCsr(Test& t, const string& group, const string& csr) {
  Script s{t, {{"cg", group}, {"csr", csr}}};
  s(R"(
@let ilen_guard UDB_REPORT_ENCODING_IN_{csr:upper}_ON_ILLEGAL_INSTRUCTION
@regs save walk check

# {csr} must hold 0
csrr x{save}, {csr}      # Save CSR

# Testcase: {csr} = 0
LI(x{walk}, 0)
@case zero | cp_{csr}_zero
csrw {csr}, x{walk}
@read {csr} check

# {csr} must hold every ILEN-bit value when the illegal instruction encoding is reported in it
#ifdef {ilen_guard}
@for i 0..31

# Testcase: {csr} = bit {i} set, 0s elsewhere
LI(x{walk}, {i:bit})
@case walking1_{i} | cp_{csr}_ilen_walk1
csrw {csr}, x{walk}
@read {csr} check
@end

# Testcase: {csr} = all 32 encoding bits set
LI(x{walk}, 0xFFFFFFFF)
@case ones | cp_{csr}_ilen_ones
csrw {csr}, x{walk}
@read {csr} check
#endif // {ilen_guard}
csrw {csr}, x{save}            # restore CSR
@free save walk check
)");
}

void ForbiddenCsrs(Test& t, const string& group, const string& split, const CsrRanges& ranges,
                   const string& description) {
  Script s{t, {{"cg", group}, {"split", split}, {"description", description}}};
  s(R"(
@chunk {split}
@header cp_csr_insufficient_priv: {description}
)");
  for (const auto& [first, last] : ranges)
    for (int csr = first; csr <= last; csr++) {
      s["csr"] = Str(csr);
      s(R"(
@chunk {split}
@regs temp
@case {csr:x3}
LI(x{temp}, 42)           # known value; the trapping csrr must leave it unchanged
csrr x{temp}, 0x{csr:x3}    # attempt to read CSR {csr:x3}; should get illegal instruction
@check temp

@free temp
)");
    }
}

void ReadOnlyCsrs(Test& t, const string& group, const string& split, const CsrRanges& ranges) {
  Script s{t, {{"cg", group}, {"split", split}}};
  s(R"(
@chunk {split}
@header cp_csr_ro: Attempt to write read-only CSRs.  Should throw illegal instruction
)");
  for (const auto& [first, last] : ranges)
    for (int csr = first; csr <= last; csr++) {
      s["csr"] = Str(csr);
      s(R"(
@chunk {split}
@regs temp read
@case {csr:x3}
LI(x{temp}, -1)          # x{temp} = all 1s
LI(x{read}, 42)           # known value; the trapping csrrw must leave it unchanged
csrrw x{read}, 0x{csr:x3}, x{temp}    # attempt to write read-only CSR {csr:x3}; should get illegal instruction
@check read

@free temp read
)");
    }
}
