// slop_fifo: every byte that goes in comes out, once and in order, and the
// flags and the count are right.
//
// One byte, any one, is watched from its push to its pop: `pick` is free, so
// the proof holds for all of them.
//
// Assumptions: none. Push, pop, flush and reset may come at any time.
`default_nettype none
module fv_fifo #(
    parameter int unsigned WIDTH = 2,
    parameter int unsigned DEPTH = 16
) (
    input wire             clk_i,
    input wire             rst_ni,
    input wire             flush_i,
    input wire             push_i,
    input wire             pop_i,
    input wire [WIDTH-1:0] data_i,
    input wire             pick
);
  localparam int unsigned AW = $clog2(DEPTH);
  logic             full, empty, push, pop;
  logic [WIDTH-1:0] data;
  logic [AW:0]      count;
  slop_fifo #(.WIDTH(WIDTH), .DEPTH(DEPTH)) dut (
      .clk_i, .rst_ni, .flush_i, .push_i, .data_i, .full_o(full),
      .pop_i, .data_o(data), .empty_o(empty), .count_o(count));

  logic [AW:0]      inside_q;      // how many there should be
  logic             watch_q;
  logic [AW:0]      ahead_q;       // how many leave before the watched one
  logic [WIDTH-1:0] watch_data_q;
  assign push = push_i && (inside_q != (AW+1)'(DEPTH));
  assign pop = pop_i && (inside_q != '0);
  always_ff @(posedge clk_i) begin
    if (!rst_ni || flush_i) begin
      inside_q <= '0;
      watch_q <= 1'b0;
    end else begin
      inside_q <= inside_q + (AW+1)'(push) - (AW+1)'(pop);
      if (watch_q && pop) begin
        watch_q <= ahead_q != '0;
        ahead_q <= ahead_q - 1'b1;
      end
      if (!watch_q && push && pick) begin
        watch_q <= 1'b1;
        ahead_q <= inside_q - (AW+1)'(pop);
        watch_data_q <= data_i;
      end
    end
  end

  logic started = 1'b0;
  always_ff @(posedge clk_i) started <= started || !rst_ni;
  always_comb if (started && rst_ni) begin
    a_count: assert (count == inside_q);
    a_full:  assert (full == (inside_q == (AW+1)'(DEPTH)));
    a_empty: assert (empty == (inside_q == '0));
    if (watch_q && (ahead_q == '0)) a_data: assert (!empty && (data == watch_data_q));
    // Where the FIFO keeps it, for the induction.
    h_pointers: assert (dut.wptr_q == AW'(dut.rptr_q + inside_q));
    h_inside:   assert ((inside_q <= (AW+1)'(DEPTH)) && (!watch_q || (ahead_q < inside_q)));
    if (watch_q) h_place: assert (dut.mem_q[AW'(dut.rptr_q + ahead_q)] == watch_data_q);
    c_full:  cover (full && watch_q && (ahead_q == '0));
    c_wrap:  cover (watch_q && pop && (ahead_q == '0) && (dut.rptr_q == AW'(DEPTH - 1)));
  end
endmodule
`default_nettype wire
