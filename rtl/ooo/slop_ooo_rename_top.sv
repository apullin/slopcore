// slop_ooo_rename alone, with registers around it, so that a timing tool sees
// one cycle from register to register (#187). In the core decode has the ones
// behind take_o.
`default_nettype none
module slop_ooo_rename_top import slop_ooo_pkg::*; (
    input  wire                          clk_i,
    input  wire                          rst_ni,
    input  wire dec_t    [NUM_LANES-1:0] dec_i,
    output logic         [NUM_LANES-1:0] take_o,
    output wire uop_t    [NUM_LANES-1:0] uop_o,
    output wire                          empty_o,
    input  wire                          irq_i,
    input  wire commit_t [NUM_LANES-1:0] commit_i,
    input  wire flush_t                  flush_i,
    input  wire resolve_t                resolve_i,
    input  wire places_t                 places_i,
    input  wire                          mem_gone_i,
    input  wire                          slow_gone_i,
    input  wire                          head_gone_i,
    input  wire mem_left_t               left_i,
    input  wire head_runs_t              over_i
);
  dec_t [NUM_LANES-1:0]    dec_q;
  commit_t [NUM_LANES-1:0] commit_q;
  flush_t                  flush_q;
  resolve_t                resolve_q;
  places_t                 places_q;
  mem_left_t               left_q;
  head_runs_t              over_q;
  logic                    irq_q, mem_gone_q, slow_gone_q, head_gone_q;
  logic [NUM_LANES-1:0]    take;
  always_ff @(posedge clk_i) begin
    dec_q       <= dec_i;
    commit_q    <= commit_i;
    flush_q     <= flush_i;
    resolve_q   <= resolve_i;
    places_q    <= places_i;
    left_q      <= left_i;
    over_q      <= over_i;
    irq_q       <= irq_i;
    mem_gone_q  <= mem_gone_i;
    slow_gone_q <= slow_gone_i;
    head_gone_q <= head_gone_i;
    take_o      <= take;
  end
  slop_ooo_rename u_rename (
      .clk_i, .rst_ni, .dec_i(dec_q), .take_o(take), .uop_o, .empty_o, .irq_i(irq_q),
      .commit_i(commit_q), .flush_i(flush_q), .resolve_i(resolve_q), .places_i(places_q),
      .left_i(left_q), .mem_gone_i(mem_gone_q), .slow_gone_i(slow_gone_q),
      .head_gone_i(head_gone_q), .over_i(over_q));
endmodule
`default_nettype wire
