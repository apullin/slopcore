// Register read and ALUs of the planned out-of-order core (#187, #190),
// with the forwarding that lets an instruction use the result of the one
// that started in the cycle before.
//
//   cycle 1  READ   registers and results that are there already
//                   -> last multiplexer: results of the ALUs in this cycle
//   cycle 2  ALU    -> result to the last multiplexer and res_*
//   cycle 3         res_* to READ, written to the registers
//
// The loop is operand register -> ALU -> last multiplexer -> operand
// register. Only the ALUs of one's own pair (NEAR lanes) are in it.
// Results of the other pair come from res_*, one cycle later, and so in
// time for instructions that the queue starts one cycle later.
//
// ext_*: results of loads and multiplies. An instruction that reads its
// registers in this cycle gets them.
`default_nettype none
module slop_ooo_exec import slop_ooo_pkg::*; #(
    parameter int LANES = 2,
    parameter int NEAR  = 2,
    parameter int REGS  = 64,
    parameter int TAG_W = 6,
    parameter int EXT   = 2
) (
    input  wire                              clk_i,
    input  wire                              rst_ni,
    input  wire  [LANES-1:0]                 valid_i,
    input  wire  [LANES-1:0][5:0]            op_i,
    input  wire  [LANES-1:0][1:0][TAG_W-1:0] src_i,      // 0: the value 0
    input  wire  [LANES-1:0][TAG_W-1:0]      dst_i,      // 0: none
    input  wire  [LANES-1:0]                 use_imm_i,  // instead of the second operand
    input  wire  [LANES-1:0][31:0]           imm_i,
    input  wire  [EXT-1:0][TAG_W-1:0]        ext_dst_i,  // 0: none
    input  wire  [EXT-1:0][63:0]             ext_data_i,
    output logic [LANES-1:0]                 res_valid_o,
    output logic [LANES-1:0][TAG_W-1:0]      res_dst_o,
    output logic [LANES-1:0][63:0]           res_data_o
);
  function automatic logic same(input logic [TAG_W-1:0] a, b);
    return !(|(a ^ b));
  endfunction

  // ---- Registers: written by the lanes, then by the outside ----
  localparam int WRITES = LANES + EXT;
  localparam int NW = $clog2(NEAR);
  logic [WRITES-1:0]            we;
  logic [WRITES-1:0][TAG_W-1:0] waddr;
  logic [WRITES-1:0][63:0]      wdata;
  assign waddr = {ext_dst_i, res_dst_o};
  assign wdata = {ext_data_i, res_data_o};
  always_comb for (int w = 0; w < WRITES; w++) we[w] = (waddr[w] != '0);
  logic [LANES-1:0][1:0][63:0]  from_regs;
  slop_ooo_regfile #(.REGS(REGS), .TAG_W(TAG_W), .WRITES(WRITES), .READS(2 * LANES)) u_regs (
      .clk_i, .we_i(we), .waddr_i(waddr), .wdata_i(wdata), .raddr_i(src_i), .rdata_o(from_regs));

  // ---- READ ----
  logic [LANES-1:0]            valid_q;
  logic [LANES-1:0][TAG_W-1:0] dst_q;          // 0: none
  ctrl_t                       ctrl_q [LANES];
  logic [LANES-1:0][1:0][63:0] opnd_d, opnd_q;
  logic [LANES-1:0][63:0]      result;
  always_comb
    for (int l = 0; l < LANES; l++)
      for (int s = 0; s < 2; s++) begin
        logic [63:0]   early;     // everything but the ALUs of this cycle
        logic          none, imm; // no register, or the immediate instead
        logic          written;   // it is written in this cycle
        logic          now;       // it is the result of ALU number who
        logic [NW-1:0] who;
        imm = (s == 1) && use_imm_i[l];
        none = imm || (src_i[l][s] == '0);
        now = 1'b0;
        who = '0;
        for (int k = 0; k < NEAR; k++)
          if (same(dst_q[l/NEAR*NEAR+k], src_i[l][s]) && !none) begin
            now = 1'b1;
            who |= NW'(k);
          end
        early = imm ? {{32{imm_i[l][31]}}, imm_i[l]} : '0;
        written = 1'b0;
        for (int w = 0; w < WRITES; w++)
          if (same(waddr[w], src_i[l][s]) && !none) begin
            early |= wdata[w];
            written = 1'b1;
          end
        if (!(none || now || written)) early |= from_regs[l][s];
        // The last multiplexer: nothing after it but the register.
        opnd_d[l][s] = early | ({64{now}} & result[l/NEAR*NEAR + int'(who)]);
      end

  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      valid_q     <= '0;
      dst_q       <= '0;
      res_valid_o <= '0;
      res_dst_o   <= '0;
    end else begin
      valid_q     <= valid_i;
      for (int l = 0; l < LANES; l++) dst_q[l] <= dst_i[l] & {TAG_W{valid_i[l]}};
      res_valid_o <= valid_q;
      res_dst_o   <= dst_q;
    end
  end
  always_ff @(posedge clk_i) begin
    for (int l = 0; l < LANES; l++) ctrl_q[l] <= decode(op_i[l]);
    opnd_q     <= opnd_d;
    res_data_o <= result;
  end

  // ---- ALU ----
  for (genvar l = 0; l < LANES; l++) begin : g_alu
    slop_ooo_alu u_alu (.c_i(ctrl_q[l]), .a_i(opnd_q[l][0]), .b_i(opnd_q[l][1]),
                        .result_o(result[l]));
  end
endmodule
`default_nettype wire
