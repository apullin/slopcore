// The encodings that the core must refuse: nothing is defined for them, or
// only by an extension that it does not have. Written down from the ISA
// manual and not from the decoder, whose mistakes it is there to find.
#include <cstdio>

#include "programs.h"

namespace {

// What there is, by opcode: all with these bits of funct7, these values of
// funct3 (one bit for each) and these of the rs2 field.
struct Defined {
  uint32_t opcode, mask, funct7, functions, rs2 = ~0u;
};
const Defined kDefined[] = {
    {0x37, 0, 0, 0xff}, {0x17, 0, 0, 0xff}, {0x6f, 0, 0, 0xff},      // lui, auipc, jal
    {0x03, 0, 0, 0x7f}, {0x23, 0, 0, 0x0f},                          // loads, stores
    {0x63, 0, 0, 0xf3}, {0x67, 0, 0, 0x01}, {0x0f, 0, 0, 0x03},      // branches, jalr, fences
    // Register and immediate, 64 and 32 bits.
    {0x13, 0, 0, 0xdd}, {0x13, 0x7e, 0x00, 0x22}, {0x13, 0x7e, 0x20, 0x20},   // slli, srli, srai
    {0x13, 0x7e, 0x14, 0x02}, {0x13, 0x7e, 0x24, 0x22}, {0x13, 0x7e, 0x34, 0x02},  // bseti, bclri, bexti, binvi
    {0x13, 0x7e, 0x30, 0x20}, {0x13, 0x7f, 0x30, 0x02, 0x37},                 // rori, clz to sext.h
    {0x13, 0x7f, 0x14, 0x20, 1 << 7}, {0x13, 0x7f, 0x34, 0x20, 1 << 7},       // orc.b, brev8
    {0x13, 0x7f, 0x35, 0x20, 1 << 24},                                        // rev8
    {0x13, 0x7f, 0x18, 0x02, 0x07ff0001}, {0x13, 0x7f, 0x08, 0x02, 0xff},     // aes64im, aes64ks1i, sha256, sha512
    {0x1b, 0, 0, 0x01}, {0x1b, 0x7f, 0x00, 0x22}, {0x1b, 0x7f, 0x20, 0x20},   // addiw, slliw, srliw, sraiw
    {0x1b, 0x7e, 0x04, 0x02}, {0x1b, 0x7f, 0x30, 0x20}, {0x1b, 0x7f, 0x30, 0x02, 7},  // slli.uw, roriw, clzw to cpopw
    // Two registers, 64 and 32 bits.
    {0x33, 0x7e, 0x00, 0xff}, {0x33, 0x7f, 0x20, 0xf1}, {0x33, 0x7f, 0x05, 0xfe},  // base and M, sub to andn, clmul to maxu
    {0x33, 0x7f, 0x10, 0x54}, {0x33, 0x7f, 0x30, 0x22}, {0x33, 0x7f, 0x14, 0x16},  // sh1add, rol, bset and xperm
    {0x33, 0x7f, 0x24, 0x22}, {0x33, 0x7f, 0x34, 0x02}, {0x33, 0x7f, 0x04, 0x90},  // bclr, binv, pack
    {0x33, 0x7f, 0x07, 0xa0}, {0x33, 0x79, 0x19, 0x01}, {0x33, 0x7f, 0x3f, 0x01},  // czero, aes64, aes64ks2
    {0x3b, 0x7f, 0x00, 0x23}, {0x3b, 0x7f, 0x20, 0x21}, {0x3b, 0x7f, 0x01, 0xf1},  // base, subw, M
    {0x3b, 0x7f, 0x30, 0x22}, {0x3b, 0x7f, 0x04, 0x11}, {0x3b, 0x7f, 0x10, 0x54},  // rolw, add.uw and packw, sh1add.uw
    // Atomic: all the others, amoswap, sc, lr.
    {0x2f, 0x0c, 0x00, 0x0c}, {0x2f, 0x7c, 0x04, 0x0c}, {0x2f, 0x7c, 0x0c, 0x0c}, {0x2f, 0x7c, 0x08, 0x0c, 1},
    // Floating point; rounding modes 5 and 6 are not there. FMA has one opcode here.
    {0x43, 0x02, 0x00, 0x9f}, {0x53, 0x72, 0x00, 0x9f}, {0x53, 0x7e, 0x2c, 0x9f, 1},  // fadd to fdiv, fsqrt
    {0x53, 0x7e, 0x10, 0x07}, {0x53, 0x7e, 0x14, 0x03}, {0x53, 0x7e, 0x50, 0x07},     // fsgnj, fmin, feq
    {0x53, 0x7f, 0x20, 0x9f, 2}, {0x53, 0x7f, 0x21, 0x9f, 1}, {0x53, 0x76, 0x60, 0x9f, 15},  // fcvt
    {0x53, 0x7e, 0x70, 0x03, 1}, {0x53, 0x7e, 0x78, 0x01, 1},                         // fmv.x and fclass, fmv.f
    // FP and vector memory, loads and stores: unit stride, then the others.
    {0x07, 0, 0, 0x0c}, {0x07, 0x0e, 0x00, 0xe1, 0x10901}, {0x07, 0x0a, 0x02, 0xe1}, {0x07, 0x0e, 0x04, 0xe1},
    // Vector: what is there depends on vtype, too. Then vsetvli, vsetivli, vsetvl.
    {0x57, 0, 0, 0x7f}, {0x57, 0x40, 0x00, 0x80}, {0x57, 0x60, 0x60, 0x80}, {0x57, 0x7f, 0x40, 0x80},
    // System: CSRs, ecall and ebreak, sret and wfi, mret, sfence.vma.
    {0x73, 0, 0, 0xee}, {0x73, 0x7f, 0x00, 0x01, 3}, {0x73, 0x7f, 0x08, 0x01, 0x24}, {0x73, 0x7f, 0x18, 0x01, 4},
    {0x73, 0x7f, 0x09, 0x01},
};

bool ReservedShort(uint32_t w) {
  const uint32_t rd = w >> 7 & 31, imm = (w >> 7 & 32) | (w >> 2 & 31);
  switch ((w & 3) << 3 | w >> 13) {
    case 000: return (w & 0x1fe0) == 0;                         // c.addi4spn of 0, and all zeros
    case 004: return w & 0x1000 || (w & 0x0c40) == 0x0c40;      // c.lbu to c.sh
    case 011: return rd == 0;                                   // c.addiw
    case 013: return imm == 0;                                  // c.lui, c.addi16sp
    case 014: return (w & 0x1c60) == 0x1c60 && (w & 0x18) == 0x18;  // behind c.not
    case 022: case 023: return rd == 0;                         // c.lwsp, c.ldsp
    case 024: return (w & 0x1ffc) == 0;                         // c.jr
    default: return false;
  }
}

// The four opcodes of FMA are one, as are FP loads and stores.
uint32_t Opcode(uint32_t w) {
  const uint32_t opcode = w & 127;
  return (opcode & 0x73) == 0x43 ? 0x43 : opcode == 0x27 ? 0x07 : opcode;
}

}  // namespace

bool Reserved(uint32_t w) {
  if ((w & 3) != 3) return ReservedShort(w);
  const uint32_t funct7 = w >> 25, function = 1u << (w >> 12 & 7), rs2 = 1u << (w >> 20 & 31);
  // These have no registers; SFENCE.VMA has no rd.
  if ((w & 0x707f) == 0x73 && ((w >> 7 & 31) != 0 || (funct7 != 9 && (w >> 15 & 31) != 0))) return true;
  for (const Defined& d : kDefined)
    if (d.opcode == Opcode(w) && (funct7 & d.mask) == d.funct7 && d.functions & function && d.rs2 & rs2) return false;
  return true;
}

std::string ReservedName(uint32_t w) {
  const bool full = (w & 3) == 3;
  char name[80];
  std::snprintf(name, sizeof name, "reserved encoding, opcode %02x, function %u", full ? Opcode(w) : w & 3,
                full ? w >> 12 & 7 : w >> 13);
  return name;
}

const std::vector<uint32_t>& ReservedKinds() {
  static const std::vector<uint32_t> kinds = [] {
    std::vector<uint32_t> found;
    auto add = [&](uint32_t kind, int shift, uint32_t count) {
      for (uint32_t rest = 0; rest < count; rest++)
        if (Reserved(kind | rest << shift)) return found.push_back(kind);
    };
    for (uint32_t function = 0; function < 8; function++) {
      for (uint32_t opcode = 0; opcode < 3; opcode++) add(function << 13 | opcode, 2, 1 << 11);
      for (uint32_t opcode = 3; opcode < 128; opcode += 4)
        if ((opcode & 31) != 31) add(function << 12 | opcode, 20, 1 << 12);  // 31: longer than 32 bits
    }
    return found;
  }();
  return kinds;
}
