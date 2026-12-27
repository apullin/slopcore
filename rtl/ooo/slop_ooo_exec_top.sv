// slop_ooo_exec alone, with registers in front of it, so that a timing
// tool sees one cycle from register to register (#187). In the core these
// are the pick registers of the queue and the result registers of the
// data cache and the multiplier.
`default_nettype none
module slop_ooo_exec_top #(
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
    input  wire  [LANES-1:0][1:0][TAG_W-1:0] src_i,
    input  wire  [LANES-1:0][TAG_W-1:0]      dst_i,
    input  wire  [LANES-1:0]                 use_imm_i,
    input  wire  [LANES-1:0][31:0]           imm_i,
    input  wire  [EXT-1:0][TAG_W-1:0]        ext_dst_i,
    input  wire  [EXT-1:0][63:0]             ext_data_i,
    output wire  [LANES-1:0]                 res_valid_o,
    output wire  [LANES-1:0][TAG_W-1:0]      res_dst_o,
    output wire  [LANES-1:0][63:0]           res_data_o
);
  logic [LANES-1:0]                 valid_q, use_imm_q;
  logic [LANES-1:0][5:0]            op_q;
  logic [LANES-1:0][1:0][TAG_W-1:0] src_q;
  logic [LANES-1:0][TAG_W-1:0]      dst_q;
  logic [LANES-1:0][31:0]           imm_q;
  logic [EXT-1:0][TAG_W-1:0]        ext_dst_q;
  logic [EXT-1:0][63:0]             ext_data_q;
  always_ff @(posedge clk_i) begin
    valid_q    <= valid_i;
    op_q       <= op_i;
    src_q      <= src_i;
    dst_q      <= dst_i;
    use_imm_q  <= use_imm_i;
    imm_q      <= imm_i;
    ext_dst_q  <= ext_dst_i;
    ext_data_q <= ext_data_i;
  end
  slop_ooo_exec #(.LANES(LANES), .NEAR(NEAR), .REGS(REGS), .TAG_W(TAG_W), .EXT(EXT)) u_exec (
      .clk_i, .rst_ni, .valid_i(valid_q), .op_i(op_q), .src_i(src_q), .dst_i(dst_q),
      .use_imm_i(use_imm_q), .imm_i(imm_q), .ext_dst_i(ext_dst_q), .ext_data_i(ext_data_q),
      .res_valid_o, .res_dst_o, .res_data_o);
endmodule
`default_nettype wire
