// slop_ooo_sq alone, with registers in front of it, so that a timing tool
// sees one cycle from register to register (#187).
`default_nettype none
module slop_ooo_sq_top #(
    parameter int LANES   = 2,
    parameter int ENTRIES = 8,
    parameter int PORTS   = 1,
    parameter int ADDR_W  = 53
) (
    input  wire                                    clk_i,
    input  wire                                    rst_ni,
    input  wire  [LANES:0]                         add_i,
    output wire                                    room_o,
    output wire  [$clog2(ENTRIES):0]               next_o,
    input  wire  [PORTS-1:0]                       sta_valid_i,
    input  wire  [PORTS-1:0][$clog2(ENTRIES)-1:0]  sta_at_i,
    input  wire  [PORTS-1:0][ADDR_W-1:0]           sta_addr_i,
    input  wire  [PORTS-1:0][7:0]                  sta_mask_i,
    input  wire  [PORTS-1:0]                       std_valid_i,
    input  wire  [PORTS-1:0][$clog2(ENTRIES)-1:0]  std_at_i,
    input  wire  [PORTS-1:0][63:0]                 std_data_i,
    input  wire                                    pop_i,
    input  wire                                    flush_i,
    input  wire  [$clog2(ENTRIES):0]               flush_at_i,
    input  wire  [PORTS-1:0]                       ld_valid_i,
    input  wire  [PORTS-1:0][$clog2(ENTRIES):0]    ld_at_i,
    input  wire  [PORTS-1:0][ADDR_W-1:0]           ld_addr_i,
    input  wire  [PORTS-1:0][7:0]                  ld_mask_i,
    output wire  [PORTS-1:0]                       ld_forward_o,
    output wire  [PORTS-1:0]                       ld_cache_o,
    output wire  [PORTS-1:0]                       ld_wait_o,
    output wire  [PORTS-1:0][63:0]                 ld_data_o
);
  localparam int IW = $clog2(ENTRIES);
  logic [LANES:0]               add_q;
  logic [PORTS-1:0]             sta_valid_q, std_valid_q, ld_valid_q;
  logic [PORTS-1:0][IW-1:0]     sta_at_q, std_at_q;
  logic [PORTS-1:0][ADDR_W-1:0] sta_addr_q, ld_addr_q;
  logic [PORTS-1:0][7:0]        sta_mask_q, ld_mask_q;
  logic [PORTS-1:0][63:0]       std_data_q;
  logic                         pop_q, flush_q;
  logic [IW:0]                  flush_at_q;
  logic [PORTS-1:0][IW:0]       ld_at_q;
  always_ff @(posedge clk_i) begin
    add_q       <= add_i;
    sta_valid_q <= sta_valid_i;
    sta_at_q    <= sta_at_i;
    sta_addr_q  <= sta_addr_i;
    sta_mask_q  <= sta_mask_i;
    std_valid_q <= std_valid_i;
    std_at_q    <= std_at_i;
    std_data_q  <= std_data_i;
    pop_q       <= pop_i;
    flush_q     <= flush_i;
    flush_at_q  <= flush_at_i;
    ld_valid_q  <= ld_valid_i;
    ld_at_q     <= ld_at_i;
    ld_addr_q   <= ld_addr_i;
    ld_mask_q   <= ld_mask_i;
  end
  slop_ooo_sq #(.LANES(LANES), .ENTRIES(ENTRIES), .PORTS(PORTS), .ADDR_W(ADDR_W)) u_sq (
      .clk_i, .rst_ni, .add_i(add_q), .room_o, .next_o,
      .sta_valid_i(sta_valid_q), .sta_at_i(sta_at_q), .sta_addr_i(sta_addr_q),
      .sta_mask_i(sta_mask_q), .std_valid_i(std_valid_q), .std_at_i(std_at_q),
      .std_data_i(std_data_q), .pop_i(pop_q), .flush_i(flush_q), .flush_at_i(flush_at_q),
      .ld_valid_i(ld_valid_q), .ld_at_i(ld_at_q), .ld_addr_i(ld_addr_q), .ld_mask_i(ld_mask_q),
      .ld_forward_o, .ld_cache_o, .ld_wait_o, .ld_data_o);
endmodule
`default_nettype wire
