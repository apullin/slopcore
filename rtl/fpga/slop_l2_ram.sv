// Memory array of the second-level cache (slop_l2cache): one port, one
// read or one write per cycle, write enable per lane. Read data comes
// from a register LAT cycles after the read and stays until the next
// read's data replaces it; a write does not change it. The registers
// have no reset, so Vivado can move them into the memory blocks (the
// output register of an UltraRAM or a block RAM, LAT > 2 between
// cascaded blocks).
//
// The contents are undefined at power-up and kept over a reset:
// UltraRAM cannot be initialised. slop_l2cache relies on neither.
`default_nettype none
module slop_l2_ram #(
    parameter int unsigned WIDTH = 512,
    parameter int unsigned DEPTH = 16384,
    parameter int unsigned LANES = 64,   // WIDTH % LANES == 0
    parameter int unsigned LAT = 2,      // >= 2
    /* verilator lint_off UNUSEDPARAM */
    parameter STYLE = "ultra"            // ram_style: "ultra" or "block"
    /* verilator lint_on UNUSEDPARAM */
) (
    input  wire                     clk_i,
    input  wire                     en_i,
    input  wire [LANES-1:0]         we_i,   // 0 = read
    input  wire [$clog2(DEPTH)-1:0] addr_i,
    input  wire [WIDTH-1:0]         wdata_i,
    output logic [WIDTH-1:0]        rdata_o
);
  localparam int unsigned LW = WIDTH / LANES;
  (* ram_style = STYLE *) logic [WIDTH-1:0] mem_q [DEPTH];
  logic [WIDTH-1:0] rd_q [LAT];
  logic [LAT-1:0]   new_q;      // rd_q[k] was loaded in the last cycle

  always_ff @(posedge clk_i) begin
    if (en_i) begin
      if (|we_i) begin
        for (int l = 0; l < int'(LANES); l++) begin
          if (we_i[l]) mem_q[addr_i][l*LW +: LW] <= wdata_i[l*LW +: LW];
        end
      end else begin
        rd_q[0] <= mem_q[addr_i];
      end
    end
  end
  always_ff @(posedge clk_i) begin
    new_q <= {new_q[LAT-2:0], en_i && !(|we_i)};
    for (int k = 1; k < int'(LAT); k++) begin
      if (new_q[k-1]) rd_q[k] <= rd_q[k-1];
    end
  end
  assign rdata_o = rd_q[LAT-1];
endmodule
`default_nettype wire
