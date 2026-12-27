// slop_ooo_branch, which looks at the guess for a branch or JALR in the planned
// out-of-order core: a branch is taken as the instruction set says, wrong_o
// says whether the guess differs from what really happens, and pc_o is the
// address to go on at. The point is JALR, whose guess is compared without
// adding. Assumptions:
//   - less_i is right (proven in fv_ooo_alu.sv)
//   - the guess for a JALR is an even address
// The registers are there because the search for planted bugs wants a state.
`default_nettype none
module fv_ooo_branch (
    input wire        clk_i,
    input wire        is_jalr_i,
    input wire [2:0]  funct3_i,
    input wire        guess_i,
    input wire [63:0] a_i,
    input wire [63:0] b_i,
    input wire [11:0] offset_i,
    input wire [63:0] target_i
);
  logic        is_jalr, guess, less, taken, wrong, really;
  logic [2:0]  funct3;
  logic [11:0] offset;
  logic [63:0] a, b, target, pc, goes;
  always_ff @(posedge clk_i)
    {is_jalr, funct3, guess, a, b, offset, target} <=
        {is_jalr_i, funct3_i, guess_i, a_i, b_i, offset_i, target_i};

  assign less = funct3[1] ? (a < b) : ($signed(a) < $signed(b));
  slop_ooo_branch dut (
      .is_jalr_i(is_jalr), .order_i(funct3[2]), .invert_i(funct3[0]), .guess_i(guess),
      .a_i(a), .b_i(b), .less_i(less), .offset_i(offset), .target_i(target),
      .taken_o(taken), .wrong_o(wrong), .pc_o(pc));
  assign goes = (a + {{52{offset[11]}}, offset}) & ~64'd1;
  always_comb
    case (funct3)
      3'b000:  really = (a == b);
      3'b001:  really = (a != b);
      3'b100:  really = ($signed(a) < $signed(b));
      3'b101:  really = ($signed(a) >= $signed(b));
      3'b110:  really = (a < b);
      default: really = (a >= b);
    endcase
  always_comb begin
    if (is_jalr) begin
      m_even:       assume (!target[0]);
      a_jalr_taken: assert (taken);
      a_jalr_wrong: assert (wrong == (goes != target));
      a_jalr_pc:    assert (pc == goes);
      c_jalr_right: cover (!wrong && (offset != '0) && a[0]);
      c_jalr_wrong: cover (wrong);
    end else if (funct3[2:1] != 2'b01) begin
      a_taken: assert (taken == really);
      a_wrong: assert (wrong == (really != guess));
      a_pc:    assert (pc == target);
      c_right: cover (!wrong && taken);
      c_wrong: cover (wrong && !taken);
    end
  end
endmodule
`default_nettype wire
