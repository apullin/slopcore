// RV64I ALU with a total specification in both widths: with
// word_op_i set, every operation is performed on the low 32 bits
// and the result sign-extended (the W-variant rule), including
// compares. The decoder only requests word mode for the encodings
// that have W variants, but keeping the module total makes it
// unit-testable in isolation. Rotates, SLLI.UW and BEXT share the
// shifter, so they are here too and not in slop_bext (#211).
`default_nettype none
module slop_alu import slop_pkg::*; (
    input  var slop_pkg::alu_op_e op_i,
    input  wire                    word_op_i,
    input  wire [63:0]             a_i,
    input  wire [63:0]             b_i,
    output logic [63:0]            result_o
);
  logic [63:0] result64;
  logic [31:0] result32;

  // The one shifter: rotate right by n, then overwrite the bits that a
  // shift does not keep. Left by b is right by n = -b. A 32-bit
  // operation rotates two copies of its word and uses the lower one.
  logic        is_shift, left, rot, nonzero, fill;
  logic [5:0]  n, m;
  logic [63:0] shifted, keep;
  assign left = (op_i == ALU_SLL) || (op_i == ALU_SLL_UW) || (op_i == ALU_ROL);
  assign rot = (op_i == ALU_ROL) || (op_i == ALU_ROR);
  assign is_shift = left || rot || (op_i == ALU_SRL) || (op_i == ALU_SRA) ||
                    (op_i == ALU_BEXT);
  assign fill = (op_i == ALU_SRA) && (word_op_i ? a_i[31] : a_i[63]);
  always_comb begin
    nonzero = 1'b0;  // the bits of the amount below k
    for (int k = 0; k < 6; k++) begin
      n[k] = b_i[k] ^ (left && nonzero);
      nonzero = nonzero || (b_i[k] && !(word_op_i && (k == 5)));
    end
    shifted = {word_op_i ? a_i[31:0] : (a_i[63:32] & {32{op_i != ALU_SLL_UW}}), a_i[31:0]};
    for (int k = 5; k >= 0; k--)
      if (n[k]) shifted = (shifted >> (1 << k)) | (shifted << (64 - (1 << k)));
    // The top m bits have come round from the bottom: a right shift
    // drops them, a left shift by b != 0 keeps only them.
    m = (op_i == ALU_BEXT) ? 6'd63 : rot ? 6'd0 : {n[5] || word_op_i, n[4:0]};
    for (int i = 0; i < 64; i++)
      keep[i] = (m <= 6'(63 - i)) ^ (left && !rot && nonzero);
    shifted = (shifted & keep) | ({64{fill}} & ~keep);
  end

  always_comb begin
    unique case (op_i)
      ALU_ADD:    result64 = a_i + b_i;
      ALU_SUB:    result64 = a_i - b_i;
      ALU_SLT:    result64 = ($signed(a_i) < $signed(b_i)) ? 64'd1 : 64'd0;
      ALU_SLTU:   result64 = (a_i < b_i) ? 64'd1 : 64'd0;
      ALU_XOR:    result64 = a_i ^ b_i;
      ALU_OR:     result64 = a_i | b_i;
      ALU_AND:    result64 = a_i & b_i;
      ALU_COPY_B: result64 = b_i;
      default:    result64 = 64'd0;
    endcase
  end

  always_comb begin
    unique case (op_i)
      ALU_ADD:    result32 = a_i[31:0] + b_i[31:0];
      ALU_SUB:    result32 = a_i[31:0] - b_i[31:0];
      ALU_SLT:    result32 = ($signed(a_i[31:0]) < $signed(b_i[31:0])) ? 32'd1 : 32'd0;
      ALU_SLTU:   result32 = (a_i[31:0] < b_i[31:0]) ? 32'd1 : 32'd0;
      ALU_XOR:    result32 = a_i[31:0] ^ b_i[31:0];
      ALU_OR:     result32 = a_i[31:0] | b_i[31:0];
      ALU_AND:    result32 = a_i[31:0] & b_i[31:0];
      ALU_COPY_B: result32 = b_i[31:0];
      default:    result32 = 32'd0;
    endcase
  end

  assign result_o =
      word_op_i ? {{32{is_shift ? shifted[31] : result32[31]}},
                   is_shift ? shifted[31:0] : result32}
                : is_shift ? shifted : result64;
endmodule
`default_nettype wire
