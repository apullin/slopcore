// The AES instructions (Zkne, Zknd) of slop_crypto_pipe, one per cycle:
//
//   EX   S-box inputs selected ((Inv)ShiftRows, RotWord), sampled  (en_i)
//   MEM  eight S-boxes, each for both directions                   (en_i)
//   WB   result_o, after (Inv)MixColumns
//
// FPGA_TIMING = 1 looks the S-box up in block RAM (#208). The RAM samples
// the address at the end of EX and loads its output register at the end
// of MEM, so the timing above stays the same.
//
// req_i: an AES instruction is in EX. Without one the registers keep
// still. en_i is the pipeline-register enable (see slop_mul_pipe).
`default_nettype none

// Two S-box lookups per cycle from one block RAM with two read ports.
// tab_i: 0 SubBytes, 1 InvSubBytes, 2 the byte itself.
module slop_aes_rom import slop_bext_pkg::*; (
    input  wire             clk_i,
    input  wire             rd_i,     // sample the address
    input  wire             ld_i,     // load the output register
    input  wire  [1:0]      tab_i,
    input  wire  [1:0][7:0] x_i,
    output logic [1:0][7:0] y_o
);
  (* rom_style = "block" *) logic [7:0] rom [768];
  initial
    for (int i = 0; i < 256; i++) begin
      rom[i]       = aes_sbox_fi(8'(i), 1'b0);
      rom[256 + i] = aes_sbox_fi(8'(i), 1'b1);
      rom[512 + i] = 8'(i);
    end
  logic [1:0][7:0] rd_q;
  for (genvar p = 0; p < 2; p++) begin : g_port
    always_ff @(posedge clk_i) begin
      if (rd_i) rd_q[p] <= rom[{tab_i, x_i[p]}];
      if (ld_i) y_o[p] <= rd_q[p];
    end
  end
endmodule

module slop_aes import slop_bext_pkg::*; #(
    parameter bit FPGA_TIMING = 1'b0
) (
    input  wire         clk_i,
    input  wire         en_i,
    input  wire         req_i,
    input  wire  [5:0]  op_i,         // BOP_AES_*
    input  wire  [63:0] a_i,
    input  wire  [63:0] b_i,          // AES64KS1I: the round number
    output logic [63:0] result_o
);

  // EX. AES64KS1I substitutes RotWord(rs1[63:32]), without the rotation
  // for round number 0xA (the AES-256 schedule), in lanes 0-3.
  logic [31:0] ks1, ks2;
  logic [63:0] x_d;
  assign ks1 = (b_i[3:0] != 4'hA) ? {a_i[39:32], a_i[63:40]} : a_i[63:32];
  assign ks2 = a_i[63:32] ^ b_i[31:0];
  always_comb begin
    unique case (op_i)
      BOP_AES_IM:              x_d = a_i;
      BOP_AES_KS1I:            x_d = {ks1, ks1};
      BOP_AES_KS2:             x_d = {ks2 ^ b_i[63:32], ks2};
      BOP_AES_DS, BOP_AES_DSM: x_d = aes_shift_rows(a_i, b_i, 1'b1);
      default:                 x_d = aes_shift_rows(a_i, b_i, 1'b0);
    endcase
  end

  logic inv, plain;                   // plain: no S-box step
  assign inv = (op_i == BOP_AES_DS) || (op_i == BOP_AES_DSM);
  assign plain = (op_i == BOP_AES_IM) || (op_i == BOP_AES_KS2);

  // No reset: a result is only used after its instruction went through.
  logic m_req_q, m_mix_q, m_imix_q, w_mix_q, w_imix_q;
  always_ff @(posedge clk_i) begin
    if (en_i) begin
      m_req_q <= req_i;
      if (req_i) begin
        m_mix_q  <= (op_i == BOP_AES_ESM);
        m_imix_q <= (op_i == BOP_AES_DSM) || (op_i == BOP_AES_IM);
      end
      if (m_req_q) begin
        w_mix_q  <= m_mix_q;
        w_imix_q <= m_imix_q;
      end
    end
  end

  if (FPGA_TIMING) begin : g_rom
    // Every instruction goes through the RAM, so nothing but the round
    // constant of AES64KS1I has to travel beside it.
    logic [7:0]      m_rcon_q, w_rcon_q;
    logic [7:0][7:0] s, p;
    for (genvar i = 0; i < 8; i += 2) begin : g_lane
      slop_aes_rom u_rom (
          .clk_i (clk_i),
          .rd_i  (en_i && req_i),
          .ld_i  (en_i && m_req_q),
          .tab_i ({plain, inv}),
          .x_i   (x_d[i*8 +: 16]),
          .y_o   (s[i +: 2])
      );
`ifndef SYNTHESIS
      logic            chk_idle;
      logic [1:0][7:0] chk_rd;
      initial chk_idle = 1'b0;
      always @(posedge clk_i) begin
        chk_idle <= !(en_i && req_i);
        chk_rd <= u_rom.rd_q;
        if (chk_idle && (u_rom.rd_q != chk_rd))
          $error("slop_aes: S-box RAM read without an instruction");
      end
`endif
    end
    always_ff @(posedge clk_i) begin
      if (en_i) begin
        if (req_i) m_rcon_q <= (op_i == BOP_AES_KS1I) ? aes_rcon(b_i[3:0]) : 8'd0;
        if (m_req_q) w_rcon_q <= m_rcon_q;
      end
    end

    // InvMixColumns is MixColumns after one more step, which adds to each
    // byte 4 times the sum of itself and the opposite byte of its column.
    always_comb begin
      for (int i = 0; i < 8; i++)
        p[i] = s[i] ^ (w_imix_q ? gf_mul(s[i] ^ s[i ^ 2], 8'h04) : 8'd0);
      result_o = s ^ {2{24'd0, w_rcon_q}};
      if (w_mix_q || w_imix_q) result_o = {mixcol(p[7:4]), mixcol(p[3:0])};
    end
  end else begin : g_logic
    // MEM
    logic        m_inv_q, m_sub_q, m_ks1_q;
    logic [7:0]  m_rcon_q;
    logic [63:0] m_x_q, sub, s_d;
    always_comb begin
      for (int i = 0; i < 8; i++) sub[i*8 +: 8] = aes_sbox_fi(m_x_q[i*8 +: 8], m_inv_q);
      s_d = m_x_q;
      if (m_sub_q) s_d = sub;
      if (m_ks1_q) s_d = {sub[31:8], sub[7:0] ^ m_rcon_q, sub[31:8], sub[7:0] ^ m_rcon_q};
    end

    // WB
    logic [63:0] w_s_q;
    always_comb begin
      result_o = w_s_q;
      if (w_mix_q)  result_o = {mixcol(w_s_q[63:32]), mixcol(w_s_q[31:0])};
      if (w_imix_q) result_o = {imixcol(w_s_q[63:32]), imixcol(w_s_q[31:0])};
    end

    always_ff @(posedge clk_i) begin
      if (en_i) begin
        if (req_i) begin
          m_x_q    <= x_d;
          m_inv_q  <= inv;
          m_sub_q  <= !plain;
          m_ks1_q  <= (op_i == BOP_AES_KS1I);
          m_rcon_q <= aes_rcon(b_i[3:0]);
        end
        if (m_req_q) w_s_q <= s_d;
      end
    end
  end

endmodule
`default_nettype wire
