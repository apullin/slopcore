// The instructions that the ALUs of the planned out-of-order core finish
// in one cycle, and their control signals (#187). The same set as today's
// slop_alu and slop_bext. The W ones work on the low half and extend its sign.
`default_nettype none
package slop_ooo_pkg;
  typedef enum logic [5:0] {
    OP_ADD, OP_SUB, OP_ADDW, OP_SUBW, OP_ADD_UW, OP_SH1ADD, OP_SH2ADD, OP_SH3ADD,
    OP_SH1ADD_UW, OP_SH2ADD_UW, OP_SH3ADD_UW, OP_SLT, OP_SLTU, OP_MIN, OP_MINU, OP_MAX,
    OP_MAXU, OP_AND, OP_OR, OP_XOR, OP_ANDN, OP_ORN, OP_XNOR, OP_COPY_B,
    OP_SLL, OP_SRL, OP_SRA, OP_ROL, OP_ROR, OP_SLL_UW, OP_BEXT, OP_SLLW,
    OP_SRLW, OP_SRAW, OP_ROLW, OP_RORW, OP_BSET, OP_BCLR, OP_BINV, OP_SEXT_B,
    OP_SEXT_H, OP_ORC_B, OP_REV8, OP_BREV8, OP_CZERO_EQZ, OP_CZERO_NEZ, OP_PACK, OP_PACKH,
    OP_PACKW
  } op_e;

  typedef struct packed {
    logic       word;                   // W: low half, sign extended
    logic       uw;                     // the upper half of a counts as zero
    logic       add;                    // the sum is the result
    logic       sub;                    // a - b, also to compare
    logic [1:0] scale;                  // a << scale
    logic       less, minmax;           // the comparison, or the operand it selects
    logic       unsigned_, max;
    logic       band, bor, bxor, copy_b, invert_b;
    logic       shift, left, rotate, arith, bext;
    logic       bset, bclr, binv;
    logic       sext_b, sext_h, orc_b, rev8, brev8, czero, czero_nez, pack, packh, packw;
  } ctrl_t;

  // Decoded one cycle ahead, during the register read.
  function automatic ctrl_t decode(input logic [5:0] op);
    ctrl_t c;
    c = '0;
    c.word = op inside {OP_ADDW, OP_SUBW, OP_SLLW, OP_SRLW, OP_SRAW, OP_ROLW, OP_RORW};
    c.uw = op inside {OP_ADD_UW, OP_SH1ADD_UW, OP_SH2ADD_UW, OP_SH3ADD_UW, OP_SLL_UW};
    c.add = op inside {OP_ADD, OP_SUB, OP_ADDW, OP_SUBW, OP_ADD_UW, OP_SH1ADD, OP_SH2ADD,
                       OP_SH3ADD, OP_SH1ADD_UW, OP_SH2ADD_UW, OP_SH3ADD_UW};
    c.sub = op inside {OP_SUB, OP_SUBW, OP_SLT, OP_SLTU, OP_MIN, OP_MINU, OP_MAX, OP_MAXU};
    c.scale[0] = op inside {OP_SH1ADD, OP_SH3ADD, OP_SH1ADD_UW, OP_SH3ADD_UW};
    c.scale[1] = op inside {OP_SH2ADD, OP_SH3ADD, OP_SH2ADD_UW, OP_SH3ADD_UW};
    c.less = op inside {OP_SLT, OP_SLTU};
    c.minmax = op inside {OP_MIN, OP_MINU, OP_MAX, OP_MAXU};
    c.unsigned_ = op inside {OP_SLTU, OP_MINU, OP_MAXU};
    c.max = op inside {OP_MAX, OP_MAXU};
    c.band = op inside {OP_AND, OP_ANDN};
    c.bor = op inside {OP_OR, OP_ORN};
    c.bxor = op inside {OP_XOR, OP_XNOR};
    c.copy_b = op == OP_COPY_B;
    c.invert_b = op inside {OP_ANDN, OP_ORN, OP_XNOR};
    c.shift = op inside {OP_SLL, OP_SRL, OP_SRA, OP_ROL, OP_ROR, OP_SLL_UW, OP_BEXT,
                         OP_SLLW, OP_SRLW, OP_SRAW, OP_ROLW, OP_RORW};
    c.left = op inside {OP_SLL, OP_SLL_UW, OP_SLLW, OP_ROL, OP_ROLW};
    c.rotate = op inside {OP_ROL, OP_ROR, OP_ROLW, OP_RORW};
    c.arith = op inside {OP_SRA, OP_SRAW};
    c.bext = op == OP_BEXT;
    c.bset = op == OP_BSET;
    c.bclr = op == OP_BCLR;
    c.binv = op == OP_BINV;
    c.sext_b = op == OP_SEXT_B;
    c.sext_h = op == OP_SEXT_H;
    c.orc_b = op == OP_ORC_B;
    c.rev8 = op == OP_REV8;
    c.brev8 = op == OP_BREV8;
    c.czero = op inside {OP_CZERO_EQZ, OP_CZERO_NEZ};
    c.czero_nez = op == OP_CZERO_NEZ;
    c.pack = op == OP_PACK;
    c.packh = op == OP_PACKH;
    c.packw = op == OP_PACKW;
    return c;
  endfunction
endpackage
`default_nettype wire
