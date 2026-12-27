// The carry-less multiplies (Zbc: CLMUL, CLMULH, CLMULR) of
// slop_crypto_pipe, in four steps (#209).
//
// Only the half of the product that is asked for is computed. For
// CLMULH and CLMULR the operands come in reversed bit order, which
// turns their half into the low one. The low half of a 64-bit product
// is four low halves of 32-bit products (xl, xh: halves of x_i):
//
//   term 0   xl * yl                     bits 31:0
//   term 1   reversed (xl << 1) * yl     bits 63:32, in reversed order
//   term 2   xl * yh                     bits 63:32
//   term 3   xh * yl                     bits 63:32
//
// One multiplier (p) does one of them per cycle and adds it to the
// low half of result_o. The word that is complete first moves up:
// CLMUL takes the terms 1, 2, 3, 0, the others 0, 1, 2, 3 with their
// result reversed back.
//
//   start_i   the operands are in x_i and y_i from the next cycle on
//   busy_o    from a register: high for the four cycles after start_i,
//             in which x_i, y_i and rev_i must hold; then result_o is
//             ready and holds until the next start
//   kill_i    nobody wants the result (a trap)
`default_nettype none
module slop_clmul (
    input  wire         clk_i,
    input  wire         rst_ni,
    input  wire         start_i,
    input  wire         start_rev_i,  // rev_i of the next cycle
    input  wire         kill_i,
    input  wire         rev_i,        // CLMULH, CLMULR
    input  wire  [63:0] x_i,
    input  wire  [63:0] y_i,
    output logic        busy_o,
    output logic [63:0] result_o
);

  logic [1:0]  term_q;
  logic [31:0] x, y, yr, p, pr;
  always_comb begin
    x = x_i[31:0];
    y = y_i[31:0];
    if (term_q == 2'd1)
      for (int i = 0; i < 32; i++) begin
        x[i] = (i > 0) && x_i[32-i];
        y[i] = y_i[31-i];
      end
    if (term_q == 2'd2) y = y_i[63:32];
    if (term_q == 2'd3) x = x_i[63:32];
    for (int i = 0; i < 32; i++) yr[i] = y[31-i];
    for (int i = 0; i < 32; i++) p[i] = ^(x & (yr >> (31 - i)));
    for (int i = 0; i < 32; i++) pr[i] = p[31-i];
  end

  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) busy_o <= 1'b0;
    else if (kill_i) busy_o <= 1'b0;
    else if (start_i) busy_o <= 1'b1;
    else if (term_q == {2{rev_i}}) busy_o <= 1'b0;
  end

  // No reset: a result is only used after its instruction went through.
  always_ff @(posedge clk_i) begin
    if (start_i) term_q <= {1'b0, !start_rev_i};
    else if (busy_o) term_q <= term_q + 2'd1;
    if (busy_o) begin
      result_o[31:0] <= (((term_q == 2'd1) != rev_i) ? pr : p) ^
                        (term_q[1] ? result_o[31:0] : 32'd0);
      if (!term_q[1]) result_o[63:32] <= result_o[31:0];
    end
  end

endmodule
`default_nettype wire
