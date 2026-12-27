// Slopcore 256-bit prime-field unit: add / sub / mul modulo `mod`.
// Used with mod = secp256k1 p or Curve25519 p (or a custom modulus).
// Multiplication is binary double-and-add, always 256 iterations
// (fixed count; operands must be < mod). Phase-0 correctness-first
// design -- a wider radix datapath is a Phase-2 optimisation.
`default_nettype none
module ec_field (
    input  wire         clk,
    input  wire         rst_n,
    input  wire         start,
    input  wire [1:0]   op,        // 0=add, 1=sub, 2=mul
    input  wire [255:0] a,
    input  wire [255:0] b,
    input  wire [255:0] mod,
    output logic [255:0] result,
    output logic        busy,
    output logic        done
);
  logic [255:0] res, aa, bb, mm;
  logic signed [258:0] aa_m1, aa_m2;
  logic [256:0] sum_q, diff_q;
  logic         prep_q, addsub_q, sub_op_q;
  logic [8:0]   cnt;

  // Parallel candidate sums: (2*res), (2*res - m), (2*res + a),
  // (2*res + a - m), and (2*res + a - 2m), with (a - m) and (a - 2m)
  // precomputed once at start so each cycle's critical path is a
  // single 259-bit adder instead of four chained 257-bit adders.
  /* verilator lint_off UNUSEDSIGNAL */
  logic signed [258:0] r2, d1, a0, a1, a2;
  /* verilator lint_on UNUSEDSIGNAL */
  logic [255:0] doubled, added, step_out;
  logic         cur_bit;
  assign r2       = $signed({2'b0, res, 1'b0});
  assign d1       = r2 - $signed({3'b0, mm});
  assign a0       = r2 + $signed({3'b0, aa});
  assign a1       = r2 + aa_m1;
  assign a2       = r2 + aa_m2;
  assign doubled  = !d1[258] ? d1[255:0] : r2[255:0];
  assign added    = !a2[258] ? a2[255:0] : (!a1[258] ? a1[255:0] : a0[255:0]);
  assign cur_bit  = bb[255 - cnt[7:0]];
  assign step_out = cur_bit ? added : doubled;

  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      busy <= 1'b0; done <= 1'b0; result <= '0; res <= '0;
      aa <= '0; bb <= '0; mm <= '0; aa_m1 <= '0; aa_m2 <= '0;
      sum_q <= '0; diff_q <= '0;
      prep_q <= 1'b0; addsub_q <= 1'b0; sub_op_q <= 1'b0; cnt <= '0;
    end else if (start && !busy) begin
      aa <= a; bb <= b; mm <= mod; done <= 1'b0;
      if (op == 2'd2) begin
        busy <= 1'b1; prep_q <= 1'b1; res <= '0; cnt <= '0;
      end else begin
`ifdef SLOP_FPGA_TIMING
        busy     <= 1'b1;
        addsub_q <= 1'b1;
        sub_op_q <= (op != 2'd0);
        sum_q    <= {1'b0, a} + {1'b0, b};
        diff_q   <= {1'b0, a} - {1'b0, b};
`else
        if (op == 2'd0) begin
          // add: compute directly against the input modulus
          result <= (({1'b0, a} + {1'b0, b}) >= {1'b0, mod}) ?
                    (a + b - mod) : (a + b);
        end else begin
          result <= (a >= b) ? (a - b) : (a + mod - b);
        end
        done <= 1'b1;
`endif
      end
    end else if (busy && addsub_q) begin
      addsub_q <= 1'b0;
      busy     <= 1'b0;
      done     <= 1'b1;
      if (!sub_op_q) begin
        result <= (sum_q >= {1'b0, mm}) ? 256'(sum_q - {1'b0, mm}) : sum_q[255:0];
      end else begin
        result <= !diff_q[256] ? diff_q[255:0] : 256'(diff_q + {1'b0, mm});
      end
    end else if (busy && prep_q) begin
      prep_q <= 1'b0;
      aa_m1 <= $signed({3'b0, aa}) - $signed({3'b0, mm});
      aa_m2 <= $signed({3'b0, aa}) - $signed({2'b0, mm, 1'b0});
    end else if (busy) begin
      res <= step_out;
      if (cnt == 9'd255) begin
        result <= step_out;
        busy <= 1'b0; done <= 1'b1;
      end
      cnt <= cnt + 9'd1;
    end else begin
      done <= 1'b0;
    end
  end
endmodule
`default_nettype wire
