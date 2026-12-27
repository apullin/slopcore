// slop_ooo_rename alone, with registers in front of it, so that a timing
// tool sees one cycle from register to register (#187).
`default_nettype none
module slop_ooo_rename_top #(
    parameter int LANES    = 2,
    parameter int TAG_W    = 6,
    parameter int BRANCHES = 8
) (
    input  wire                                clk_i,
    input  wire                                rst_ni,
    input  wire  [LANES-1:0]                   in_valid_i,
    input  wire  [LANES-1:0]                   in_branch_i,
    input  wire  [LANES-1:0][1:0][4:0]         in_src_i,
    input  wire  [LANES-1:0][4:0]              in_dst_i,
    output wire                                room_o,
    output wire  [LANES-1:0]                   out_valid_o,
    output wire  [LANES-1:0][1:0][TAG_W-1:0]   out_src_o,
    output wire  [LANES-1:0][TAG_W-1:0]        out_dst_o,
    output wire  [LANES-1:0][BRANCHES-1:0]     out_mask_o,
    output wire  [LANES-1:0][BRANCHES-1:0]     out_branch_o,
    input  wire  [BRANCHES-1:0]                resolve_i,
    input  wire  [BRANCHES-1:0]                flush_i,
    input  wire                                trap_i,
    input  wire  [LANES-1:0]                   com_valid_i,
    input  wire  [LANES-1:0][4:0]              com_dst_i,
    input  wire  [LANES-1:0][TAG_W-1:0]        com_new_i
);
  logic [LANES-1:0]            in_valid_q, in_branch_q, com_valid_q;
  logic [LANES-1:0][1:0][4:0]  in_src_q;
  logic [LANES-1:0][4:0]       in_dst_q, com_dst_q;
  logic [BRANCHES-1:0]         resolve_q, flush_q;
  logic                        trap_q;
  logic [LANES-1:0][TAG_W-1:0] com_new_q;
  always_ff @(posedge clk_i) begin
    in_valid_q  <= in_valid_i;
    in_branch_q <= in_branch_i;
    in_src_q    <= in_src_i;
    in_dst_q    <= in_dst_i;
    resolve_q   <= resolve_i;
    flush_q     <= flush_i;
    trap_q      <= trap_i;
    com_valid_q <= com_valid_i;
    com_dst_q   <= com_dst_i;
    com_new_q   <= com_new_i;
  end
  slop_ooo_rename #(.LANES(LANES), .TAG_W(TAG_W), .BRANCHES(BRANCHES)) u_rename (
      .clk_i, .rst_ni, .in_valid_i(in_valid_q), .in_branch_i(in_branch_q), .in_src_i(in_src_q),
      .in_dst_i(in_dst_q), .room_o, .out_valid_o, .out_src_o, .out_dst_o, .out_mask_o,
      .out_branch_o, .resolve_i(resolve_q), .flush_i(flush_q), .trap_i(trap_q),
      .com_valid_i(com_valid_q), .com_dst_i(com_dst_q), .com_new_i(com_new_q));
endmodule
`default_nettype wire
