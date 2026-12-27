// Physical registers of the planned out-of-order core (#187) in LUT RAM.
// A LUT RAM has one write port, so every writer has its own copy of all
// registers (and every reader one of each of those). last_q says whose
// copy is the newest. Written at the clock edge, read from the next cycle
// on. Nobody writes register 0 and two never write the same one.
`default_nettype none
module slop_ooo_regfile #(
    parameter int REGS   = 64,
    parameter int TAG_W  = 6,
    parameter int WRITES = 4,
    parameter int READS  = 4
) (
    input  wire                          clk_i,
    input  wire  [WRITES-1:0]            we_i,
    input  wire  [WRITES-1:0][TAG_W-1:0] waddr_i,
    input  wire  [WRITES-1:0][63:0]      wdata_i,
    input  wire  [READS-1:0][TAG_W-1:0]  raddr_i,
    output logic [READS-1:0][63:0]       rdata_o   // register 0: anything
);
  localparam int WW = $clog2(WRITES);
  logic [REGS-1:0][WW-1:0]       last_q;
  logic [WRITES-1:0][READS-1:0][63:0] copy;
  always_ff @(posedge clk_i)
    for (int w = 0; w < WRITES; w++)
      if (we_i[w]) last_q[waddr_i[w]] <= WW'(w);

  for (genvar w = 0; w < WRITES; w++) begin : g_write
    for (genvar r = 0; r < READS; r++) begin : g_read
      (* ram_style = "distributed" *) logic [63:0] ram_q [0:REGS-1];
      always_ff @(posedge clk_i) if (we_i[w]) ram_q[waddr_i[w]] <= wdata_i[w];
      assign copy[w][r] = ram_q[raddr_i[r]];
    end
  end

  always_comb
    for (int r = 0; r < READS; r++) begin
      rdata_o[r] = '0;
      for (int w = 0; w < WRITES; w++)
        if (last_q[raddr_i[r]] == WW'(w)) rdata_o[r] |= copy[w][r];
    end
endmodule
`default_nettype wire
