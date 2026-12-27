// RISC-V PLIC subset: 32 sources, 2 contexts (0=M, 1=S,
// hart 0), SiFive register layout as modelled in
// tb/cpp/soc_tb.cpp and sw/linux/slop.dts. Bus is the
// core's aligned-64-bit data word (see slop_clint).
// Registers are 32-bit word accesses (as the Linux PLIC
// driver issues); claim/complete is at ctx_base+4: a load
// completing with re_i claims (side effect at the clock
// edge), a store completes. Level sources re-pend after
// completion while still asserted.
// Per the RISC-V PLIC spec: priorities and thresholds are WARL
// with PRIO_BITS implemented bits (upper bits read 0; a write
// keeps only the low PRIO_BITS bits, i.e. truncates rather than
// clamps: writing 8 stores 0; priority 0 = never interrupt); the
// threshold only gates the EIP
// notification, not what a claim returns (the highest-priority
// pending enabled source with priority > 0); a completion for a
// source not enabled for that context is ignored.
`default_nettype none
module slop_plic (
    input  wire        clk_i,
    input  wire        rst_ni,
    /* verilator lint_off UNUSEDSIGNAL */
    input  wire [25:0] addr_i,
    /* verilator lint_on UNUSEDSIGNAL */
    input  wire        re_i,
    input  wire [7:0]  be_i,
    input  wire [63:0] wdata_i,
    output wire [63:0] rdata_o,
    input  wire [31:0] irq_sources_i,
    output wire [1:0]  eip_o
);
  localparam int PRIO_BITS = 3;   // priorities 0..7
  logic [PRIO_BITS-1:0] prio_q [0:31];
  logic [31:0]          enable_q [0:1];
  logic [PRIO_BITS-1:0] threshold_q [0:1];
  logic [31:0] claimed_q;

  logic [31:0] pending, irq_src_eff;
`ifdef SLOP_FPGA_TIMING
  logic [31:0] irq_src_q;
  always_ff @(posedge clk_i) begin
    if (!re_i) irq_src_q <= irq_sources_i;
  end
  assign irq_src_eff = re_i ? irq_src_q : irq_sources_i;
`else
  assign irq_src_eff = irq_sources_i;
`endif
  assign pending = irq_src_eff & ~claimed_q;

  // Claimable per context: pending, enabled and priority > 0
  // (source 0 does not exist). EIP also needs priority above
  // the context's threshold; claims ignore the threshold.
  logic [1:0][31:0] elig, above;
  always_comb begin
    for (int c = 0; c < 2; c++) begin
      elig[c][0] = 1'b0;
      above[c][0] = 1'b0;
      for (int s = 1; s < 32; s++) begin
        elig[c][s] = pending[s] && enable_q[c][s] &&
                     (prio_q[s] != '0);
        above[c][s] = prio_q[s] > threshold_q[c];
      end
    end
  end
  assign eip_o = {|(elig[1] & above[1]), |(elig[0] & above[0])};

  // Highest-priority claimable source per context (ties: lowest
  // id, matching the C++ model; 0 = none), as a 5-level
  // tournament tree. Under SLOP_FPGA_TIMING, split after 3 levels
  // (32 -> 4 candidates) into mid_*_q updated on every !re_i cycle
  // (fabric D_DEC guarantees !re_i right before D_ACC's claim read,
  // and holding while re_i keeps rdata_o and claimed_q identical).
  logic [1:0][3:0]                mid_v_d, mid_v_q;
  logic [1:0][3:0][PRIO_BITS-1:0] mid_p_d, mid_p_q;
  logic [1:0][3:0][4:0]           mid_id_d, mid_id_q;
  logic [1:0][4:0]                best_id;
  always_comb begin
    logic [31:0]                tv;
    logic [31:0][PRIO_BITS-1:0] tp;
    logic [31:0][4:0]           tid;
    logic                       r;
    for (int c = 0; c < 2; c++) begin
      for (int s = 0; s < 32; s++) begin
        tv[s] = elig[c][s];
        tp[s] = prio_q[s];
        tid[s] = 5'(s);
      end
      for (int l = 0; l < 3; l++) begin
        for (int n = 0; n < 16; n++) begin
          if (n < (16 >> l)) begin
            r = tv[2*n+1] && (!tv[2*n] || (tp[2*n+1] > tp[2*n]));
            tv[n] = tv[2*n] || tv[2*n+1];
            tp[n] = r ? tp[2*n+1] : tp[2*n];
            tid[n] = r ? tid[2*n+1] : tid[2*n];
          end
        end
      end
      for (int k = 0; k < 4; k++) begin
        mid_v_d[c][k]  = tv[k];
        mid_p_d[c][k]  = tp[k];
        mid_id_d[c][k] = tid[k];
      end
    end
  end
`ifdef SLOP_FPGA_TIMING
  always_ff @(posedge clk_i) begin
    if (!re_i) begin
      mid_v_q  <= mid_v_d;
      mid_p_q  <= mid_p_d;
      mid_id_q <= mid_id_d;
    end
  end
`else
  assign mid_v_q  = mid_v_d;
  assign mid_p_q  = mid_p_d;
  assign mid_id_q = mid_id_d;
`endif
  always_comb begin
    logic [3:0]                tv;
    logic [3:0][PRIO_BITS-1:0] tp;
    logic [3:0][4:0]           tid;
    logic                      r;
    for (int c = 0; c < 2; c++) begin
      tv  = mid_v_q[c];
      tp  = mid_p_q[c];
      tid = mid_id_q[c];
      for (int l = 0; l < 2; l++) begin
        for (int n = 0; n < 2; n++) begin
          if (n < (2 >> l)) begin
            r = tv[2*n+1] && (!tv[2*n] || (tp[2*n+1] > tp[2*n]));
            tv[n] = tv[2*n] || tv[2*n+1];
            tp[n] = r ? tp[2*n+1] : tp[2*n];
            tid[n] = r ? tid[2*n+1] : tid[2*n];
          end
        end
      end
      best_id[c] = tv[0] ? tid[0] : 5'd0;
    end
  end

  function automatic logic [31:0] best_source(input logic ctx);
    return {27'd0, best_id[ctx]};
  endfunction

  // One 32-bit PLIC register by word-aligned byte offset.
  function automatic logic [31:0] plic_word(input logic [25:0] off);
    logic [31:0] r;
    r = 32'd0;
    if (off < 26'h80) r = 32'(prio_q[off[6:2]]);
    else if (off == 26'h1000) r = pending;
    else if (off == 26'h2000) r = enable_q[0];
    else if (off == 26'h2080) r = enable_q[1];
    else if (off == 26'h20_0000) r = 32'(threshold_q[0]);
    else if (off == 26'h20_1000) r = 32'(threshold_q[1]);
    else if (off == 26'h20_0004) r = re_i ? best_source(0) : 32'd0;
    else if (off == 26'h20_1004) r = re_i ? best_source(1) : 32'd0;
    return r;
  endfunction

  logic [25:0] align_off, word_off;
  assign align_off = {addr_i[25:3], 3'b000};
  assign word_off = {addr_i[25:2], 2'b00};
  assign rdata_o = {plic_word(align_off + 26'd4),
                    plic_word(align_off)};

  logic        is_claim0_c, is_claim1_c, is_claim0, is_claim1, is_claim;
  logic [31:0] claim_val, store_word;
  assign is_claim0_c = (word_off == 26'h20_0004);
  assign is_claim1_c = (word_off == 26'h20_1004);
`ifdef SLOP_FPGA_TIMING
  always_ff @(posedge clk_i) begin
    if (!re_i && (be_i == 8'd0)) begin
      is_claim0 <= is_claim0_c;
      is_claim1 <= is_claim1_c;
    end
  end
`else
  assign is_claim0 = is_claim0_c;
  assign is_claim1 = is_claim1_c;
`endif
  assign is_claim = is_claim0 || is_claim1;
  assign claim_val = is_claim0 ? best_source(0) :
                     is_claim1 ? best_source(1) : 32'd0;
  assign store_word = addr_i[2] ? wdata_i[63:32] : wdata_i[31:0];

  function automatic logic [31:0] merge_word(
      input logic [31:0] cur, input logic [63:0] wdata,
      input logic [7:0] be, input logic hi);
    logic [31:0] r;
    r = cur;
    for (int i = 0; i < 4; i++) begin
      if (be[i + (hi ? 4 : 0)]) begin
        r[8*i +: 8] = wdata[8*(i + (hi ? 4 : 0)) +: 8];
      end
    end
    return r;
  endfunction

  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      for (int s = 0; s < 32; s++) prio_q[s] <= '0;
      enable_q[0] <= 32'd0;
      enable_q[1] <= 32'd0;
      threshold_q[0] <= '0;
      threshold_q[1] <= '0;
      claimed_q <= 32'd0;
    end else begin
      if (re_i && is_claim && claim_val != 32'd0) begin
        claimed_q[claim_val[4:0]] <= 1'b1;
      end
      if (be_i != 8'd0) begin
        if (is_claim) begin
          // Ignored unless the source is enabled for the context.
          if ((store_word < 32'd32) &&
              enable_q[is_claim1][store_word[4:0]])
            claimed_q[store_word[4:0]] <= 1'b0;
        end else if (word_off < 26'h80) begin
          prio_q[word_off[6:2]] <= PRIO_BITS'(
              merge_word(32'(prio_q[word_off[6:2]]), wdata_i, be_i,
                         addr_i[2]));
        end else if (word_off == 26'h2000) begin
          enable_q[0] <= merge_word(enable_q[0], wdata_i, be_i,
                                     addr_i[2]);
        end else if (word_off == 26'h2080) begin
          enable_q[1] <= merge_word(enable_q[1], wdata_i, be_i,
                                     addr_i[2]);
        end else if (word_off == 26'h20_0000) begin
          threshold_q[0] <= PRIO_BITS'(merge_word(32'(threshold_q[0]),
                                        wdata_i, be_i, addr_i[2]));
        end else if (word_off == 26'h20_1000) begin
          threshold_q[1] <= PRIO_BITS'(merge_word(32'(threshold_q[1]),
                                        wdata_i, be_i, addr_i[2]));
        end
      end
    end
  end
endmodule
`default_nettype wire
