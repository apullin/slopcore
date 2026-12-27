// Atomics in the memory stage: the two halves of an AMO, and the
// reservation of LR and SC. Plain loads and stores pass through, because
// they answer the same way and a store can end the reservation.
//
// An AMO is a load and then a store of the combined value. Nobody else may
// reach memory between the two (one hart, no DMA): that is up to the core.
`default_nettype none
module slop_amo import slop_pkg::*; (
    input  wire        clk_i,
    input  wire        rst_ni,
    // The instruction that accesses memory. It stays until complete_i.
    /* verilator lint_off UNUSEDSIGNAL */ // only the fields of memory instructions
    input  wire ctrl_t ctrl_i,
    /* verilator lint_on UNUSEDSIGNAL */
    input  wire [63:0] pa_i,          // physical address
    input  wire [2:0]  offset_i,      // its lowest bits, known before the translation
    input  wire [63:0] rs2_i,
    // Memory
    input  wire        rsp_i,         // memory answers,
    input  wire [63:0] rdata_i,       // with the aligned doubleword
    output wire        done_o,        // and that was the last answer
    output wire        write_o,       // AMO: it has read, now it writes
    output logic [63:0] wdata_o,      // rs2, or what the AMO has computed
    output wire [63:0] rdata_o,       // rdata_i, or what the AMO has read
    // Reservation
    input  wire        complete_i,    // the instruction is done, without a trap
    input  wire        trap_i,        // a trap is taken
    // A store that does not come through here: the out-of-order core puts it into
    // the cache when it has committed.
    input  wire        store_i,
    input  wire [55:3] store_pa_i,
    input  wire [7:0]  store_bytes_i,
    output wire        sc_ok_o        // the SC may write
);
  logic        amo_wr_q;        // AMO read phase done; write next
  logic [63:0] amo_rdata_q;
  // The final (or only) phase of the access responds.
  assign done_o = rsp_i && (!ctrl_i.amo || amo_wr_q);
  assign write_o = amo_wr_q;
  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      amo_wr_q <= 1'b0;
      amo_rdata_q <= 64'd0;
    end else if (rsp_i && ctrl_i.amo && !amo_wr_q) begin
      amo_wr_q <= 1'b1;
      amo_rdata_q <= rdata_i;
    end else if (done_o) begin
      amo_wr_q <= 1'b0;
    end
  end
  assign rdata_o = amo_wr_q ? amo_rdata_q : rdata_i;

  // AMO read-modify-write: the write phase combines the
  // value saved from the read phase with rs2.
  logic [63:0] amo_old;
  assign amo_old = amo_rdata_q >> {offset_i, 3'b000};
  always_comb begin
    logic [31:0] a32, b32, r32;
    logic [63:0] r64;
    a32 = amo_old[31:0];
    b32 = rs2_i[31:0];
    unique case (ctrl_i.amo_op)
      5'b00000: begin  // AMOADD
        r32 = a32 + b32;
        r64 = amo_old + rs2_i;
      end
      5'b00100: begin  // AMOXOR
        r32 = a32 ^ b32;
        r64 = amo_old ^ rs2_i;
      end
      5'b01000: begin  // AMOOR
        r32 = a32 | b32;
        r64 = amo_old | rs2_i;
      end
      5'b01100: begin  // AMOAND
        r32 = a32 & b32;
        r64 = amo_old & rs2_i;
      end
      5'b10000: begin  // AMOMIN
        r32 = ($signed(a32) < $signed(b32)) ? a32 : b32;
        r64 = ($signed(amo_old) < $signed(rs2_i))
              ? amo_old : rs2_i;
      end
      5'b10100: begin  // AMOMAX
        r32 = ($signed(a32) > $signed(b32)) ? a32 : b32;
        r64 = ($signed(amo_old) > $signed(rs2_i))
              ? amo_old : rs2_i;
      end
      5'b11000: begin  // AMOMINU
        r32 = (a32 < b32) ? a32 : b32;
        r64 = (amo_old < rs2_i)
              ? amo_old : rs2_i;
      end
      5'b11100: begin  // AMOMAXU
        r32 = (a32 > b32) ? a32 : b32;
        r64 = (amo_old > rs2_i)
              ? amo_old : rs2_i;
      end
      default: begin  // AMOSWAP
        r32 = b32;
        r64 = rs2_i;
      end
    endcase
    wdata_o = ctrl_i.amo
        ? ((ctrl_i.funct3 == 3'b010) ? {32'd0, r32} : r64)
        : rs2_i;
  end

  // LR/SC reservation (physical address + access size). Set
  // by a completing LR; cleared by any SC attempt, by a
  // store/AMO overlapping the reserved bytes, and on traps.
  logic        res_valid_q;
  logic [63:0] res_pa_q;
  logic        res_is_d_q;  // reserved access size: 1 = 8B, 0 = 4B
  logic [63:0] store_end, res_end;
  assign store_end = pa_i + (64'd1 << ctrl_i.funct3[1:0]);
  assign res_end = res_pa_q + (res_is_d_q ? 64'd8 : 64'd4);
  logic [7:0]  res_bytes;
  assign res_bytes = res_is_d_q ? 8'hFF : (8'h0F << {res_pa_q[2], 2'b00});
  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      res_valid_q <= 1'b0;
      res_pa_q <= 64'd0;
      res_is_d_q <= 1'b0;
    end else if (trap_i) begin
      res_valid_q <= 1'b0;
    end else if (store_i && (store_pa_i == res_pa_q[55:3]) && (|(store_bytes_i & res_bytes))) begin
      res_valid_q <= 1'b0;
    end else if (complete_i) begin
      if (ctrl_i.lr) begin
        res_valid_q <= 1'b1;
        res_pa_q <= pa_i;
        res_is_d_q <= (ctrl_i.funct3 == 3'b011);
      end else if (ctrl_i.sc) begin
        res_valid_q <= 1'b0;
      end else if (ctrl_i.mem_write && res_valid_q &&
                   (pa_i < res_end) && (res_pa_q < store_end)) begin
        res_valid_q <= 1'b0;
      end
    end
  end
  // "Reserve exactly enough to cover the access": an SC
  // succeeds iff its whole access lies within the LR's range.
  assign sc_ok_o = res_valid_q && (res_pa_q == pa_i) &&
                   (res_is_d_q || (ctrl_i.funct3 == 3'b010));
endmodule
`default_nettype wire
