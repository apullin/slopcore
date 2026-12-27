// Slopcore in-house core: B-extension (Zba/Zbb/Zbc/Zbs),
// Zicond, and scalar-crypto (Zbkb/Zbkx/Zkne/Zknd/Zknh)
// execution unit. Combinational; selected by ctrl.bext with
// the operation in ctrl.bext_op. The AES S-box is a shallow
// composite-field GF((2^4)^2) circuit (slop_bext_pkg);
// eight S-box lanes, each shared between SubBytes and
// InvSubBytes, serve aes64es/esm/ds/dsm and aes64ks1i.

module slop_bext import slop_bext_pkg::*; #(
    parameter bit PIPELINED = 1'b0
) (
    /* verilator lint_off UNUSEDSIGNAL */
    input  logic        clk_i,
    /* verilator lint_on UNUSEDSIGNAL */
    input  logic [5:0]  op_i,
    input  logic [63:0] a_i,       // rs1 (forwarded)
    input  logic [63:0] b_i,       // rs2 or shamt-bearing imm
    output logic [63:0] result_o
);

  // Op encodings + bit-manip/AES helpers: slop_bext_pkg.

  // 8-group partial CLMUL XOR reductions (8 rows per group -> 3 LUT levels
  // in Stage 1, followed by an 8-input XOR sum in Stage 2).
  logic [127:0] clp_g [8];
  always_comb begin
    for (int g = 0; g < 8; g++) begin
      logic [127:0] acc;
      acc = 128'd0;
      for (int k = 0; k < 8; k++) begin
        if (b_i[g*8 + k]) acc ^= (128'(a_i) << (g*8 + k));
      end
      clp_g[g] = acc;
    end
  end

  // Balanced byte popcount tree (replaces 63-deep sequential += chain).
  logic [3:0] cpop_b [8];
  logic [5:0] cpop_lo32, cpop_hi32;
  logic [6:0] cpop_all64;
  always_comb begin
    for (int b = 0; b < 8; b++) begin
      cpop_b[b] = {3'd0, a_i[b*8+0]} + {3'd0, a_i[b*8+1]} +
                  {3'd0, a_i[b*8+2]} + {3'd0, a_i[b*8+3]} +
                  {3'd0, a_i[b*8+4]} + {3'd0, a_i[b*8+5]} +
                  {3'd0, a_i[b*8+6]} + {3'd0, a_i[b*8+7]};
    end
    cpop_lo32  = ({2'd0, cpop_b[0]} + {2'd0, cpop_b[1]}) +
                 ({2'd0, cpop_b[2]} + {2'd0, cpop_b[3]});
    cpop_hi32  = ({2'd0, cpop_b[4]} + {2'd0, cpop_b[5]}) +
                 ({2'd0, cpop_b[6]} + {2'd0, cpop_b[7]});
    cpop_all64 = {1'b0, cpop_lo32} + {1'b0, cpop_hi32};
  end

  // ---- AES S-box lanes ------------------------------------------
  logic        sb_inv;
  logic [31:0] ks_w;
  logic [63:0] sb_in, sb_out;

  always_comb begin
    sb_inv = (op_i == BOP_AES_DS) || (op_i == BOP_AES_DSM);
    ks_w = a_i[63:32];
    if (b_i[3:0] != 4'hA) ks_w = {ks_w[7:0], ks_w[31:8]};
    sb_in = aes_shift_rows(a_i, b_i, sb_inv);
    if (op_i == BOP_AES_KS1I) sb_in[31:0] = ks_w;
    for (int i = 0; i < 8; i++) begin
      sb_out[i*8 +: 8] = aes_sbox_fi(sb_in[i*8 +: 8], sb_inv);
    end
  end

  // Stage-1 non-CLMUL / non-Sbox-MixCol result.
  logic [63:0] base_r;
  always_comb begin
    logic [63:0] r;
    logic [31:0] w32;
    logic [63:0] a32z;
    a32z = {32'b0, a_i[31:0]};
    r = 64'b0;
    w32 = 32'b0;

    unique case (op_i)
      BOP_ADD_UW:   r = a32z + b_i;
      BOP_SH1ADD:   r = (a_i << 1) + b_i;
      BOP_SH2ADD:   r = (a_i << 2) + b_i;
      BOP_SH3ADD:   r = (a_i << 3) + b_i;
      BOP_SH1ADDUW: r = (a32z << 1) + b_i;
      BOP_SH2ADDUW: r = (a32z << 2) + b_i;
      BOP_SH3ADDUW: r = (a32z << 3) + b_i;
      BOP_SLLI_UW:  r = a32z << b_i[5:0];
      BOP_ANDN:     r = a_i & ~b_i;
      BOP_ORN:      r = a_i | ~b_i;
      BOP_XNOR:     r = ~(a_i ^ b_i);
      BOP_CLZ:      r = {57'b0, clz64(a_i)};
      BOP_CLZW:     r = {57'b0, clz64(a32z) - 7'd32};
      BOP_CTZ:      r = {57'b0, ctz64(a_i)};
      BOP_CTZW:     r = a_i[31:0] == 32'b0 ? 64'd32
                        : {57'b0, ctz64({32'b0, a_i[31:0]})};
      BOP_CPOP:     r = {57'b0, cpop_all64};
      BOP_CPOPW:    r = {58'b0, cpop_lo32};
      BOP_MAX:  r = ($signed(a_i) >= $signed(b_i)) ? a_i : b_i;
      BOP_MAXU: r = (a_i >= b_i) ? a_i : b_i;
      BOP_MIN:  r = ($signed(a_i) <= $signed(b_i)) ? a_i : b_i;
      BOP_MINU: r = (a_i <= b_i) ? a_i : b_i;
      BOP_SEXT_B: r = {{56{a_i[7]}}, a_i[7:0]};
      BOP_SEXT_H: r = {{48{a_i[15]}}, a_i[15:0]};
      BOP_ROL:  r = ror64(a_i, 6'd0 - b_i[5:0]);
      BOP_ROLW: begin
        w32 = ror32(a_i[31:0], 5'd0 - b_i[4:0]);
        if (b_i[4:0] == 5'd0) w32 = a_i[31:0];
        r = {{32{w32[31]}}, w32};
      end
      BOP_ROR:  r = ror64(a_i, b_i[5:0]);
      BOP_RORW: begin
        w32 = ror32(a_i[31:0], b_i[4:0]);
        r = {{32{w32[31]}}, w32};
      end
      BOP_ORC_B: begin
        for (int i = 0; i < 8; i++) begin
          r[i*8 +: 8] = (a_i[i*8 +: 8] != 8'b0) ? 8'hFF : 8'h00;
        end
      end
      BOP_REV8: begin
        for (int i = 0; i < 8; i++) begin
          r[i*8 +: 8] = a_i[(7-i)*8 +: 8];
        end
      end
      BOP_BCLR: r = a_i & ~(64'b1 << b_i[5:0]);
      BOP_BEXT: r = {63'b0, a_i[b_i[5:0]]};
      BOP_BINV: r = a_i ^ (64'b1 << b_i[5:0]);
      BOP_BSET: r = a_i | (64'b1 << b_i[5:0]);
      BOP_CZEQZ: r = (b_i == 64'b0) ? 64'b0 : a_i;
      BOP_CZNEZ: r = (b_i != 64'b0) ? 64'b0 : a_i;
      BOP_PACK:  r = {b_i[31:0], a_i[31:0]};
      BOP_PACKH: r = {48'b0, b_i[7:0], a_i[7:0]};
      BOP_PACKW: begin
        w32 = {b_i[15:0], a_i[15:0]};
        r = {{32{w32[31]}}, w32};
      end
      BOP_BREV8: begin
        for (int i = 0; i < 8; i++) begin
          for (int j = 0; j < 8; j++) begin
            r[i*8+j] = a_i[i*8 + (7-j)];
          end
        end
      end
      BOP_XPERM4: begin
        for (int i = 0; i < 16; i++) begin
          r[i*4 +: 4] = a_i[b_i[i*4 +: 4]*4 +: 4];
        end
      end
      BOP_XPERM8: begin
        for (int i = 0; i < 8; i++) begin
          r[i*8 +: 8] = (b_i[i*8 +: 8] < 8'd8) ?
              a_i[b_i[i*8 +: 8]*8 +: 8] : 8'b0;
        end
      end
      BOP_AES_IM: r = {imixcol(a_i[63:32]), imixcol(a_i[31:0])};
      BOP_AES_KS2: begin
        w32 = a_i[63:32] ^ b_i[31:0];
        r = {w32 ^ b_i[63:32], w32};
      end
      BOP_SHA256SIG0: begin
        w32 = a_i[31:0];
        r = {{32{1'b0}}, ror32(w32, 5'd7) ^ ror32(w32, 5'd18) ^
             (w32 >> 3)} & 64'hFFFF_FFFF;
        r = {{32{r[31]}}, r[31:0]};
      end
      BOP_SHA256SIG1: begin
        w32 = a_i[31:0];
        r = {{32{1'b0}}, ror32(w32, 5'd17) ^ ror32(w32, 5'd19) ^
             (w32 >> 10)};
        r = {{32{r[31]}}, r[31:0]};
      end
      BOP_SHA256SUM0: begin
        w32 = a_i[31:0];
        r = {{32{1'b0}}, ror32(w32, 5'd2) ^ ror32(w32, 5'd13) ^
             ror32(w32, 5'd22)};
        r = {{32{r[31]}}, r[31:0]};
      end
      BOP_SHA256SUM1: begin
        w32 = a_i[31:0];
        r = {{32{1'b0}}, ror32(w32, 5'd6) ^ ror32(w32, 5'd11) ^
             ror32(w32, 5'd25)};
        r = {{32{r[31]}}, r[31:0]};
      end
      BOP_SHA512SIG0:
        r = ror64(a_i, 6'd1) ^ ror64(a_i, 6'd8) ^ (a_i >> 7);
      BOP_SHA512SIG1:
        r = ror64(a_i, 6'd19) ^ ror64(a_i, 6'd61) ^ (a_i >> 6);
      BOP_SHA512SUM0:
        r = ror64(a_i, 6'd28) ^ ror64(a_i, 6'd34) ^ ror64(a_i, 6'd39);
      BOP_SHA512SUM1:
        r = ror64(a_i, 6'd14) ^ ror64(a_i, 6'd18) ^ ror64(a_i, 6'd41);
      default: r = 64'b0;
    endcase
    base_r = r;
  end

  logic [5:0]   s2_op;
  logic [3:0]   s2_rcon;
  logic [63:0]  s2_sb, s2_base;
  logic [127:0] s2_clp_g [8];
  if (PIPELINED) begin : g_pipe
    always_ff @(posedge clk_i) begin
      s2_op   <= op_i;
      s2_rcon <= b_i[3:0];
      s2_sb   <= sb_out;
      s2_base <= base_r;
      for (int g = 0; g < 8; g++) s2_clp_g[g] <= clp_g[g];
    end
  end else begin : g_comb
    assign s2_op   = op_i;
    assign s2_rcon = b_i[3:0];
    assign s2_sb   = sb_out;
    assign s2_base = base_r;
    for (genvar g = 0; g < 8; g++) begin : g_cg
      assign s2_clp_g[g] = clp_g[g];
    end
  end

  always_comb begin
    logic [127:0] clp;
    logic [31:0]  ks1_w;
    clp = (s2_clp_g[0] ^ s2_clp_g[1]) ^ (s2_clp_g[2] ^ s2_clp_g[3]) ^
          (s2_clp_g[4] ^ s2_clp_g[5]) ^ (s2_clp_g[6] ^ s2_clp_g[7]);
    ks1_w = s2_sb[31:0] ^ {24'b0, aes_rcon(s2_rcon)};
    unique case (s2_op)
      BOP_CLMUL:    result_o = clp[63:0];
      BOP_CLMULH:   result_o = clp[127:64];
      BOP_CLMULR:   result_o = clp[126:63];
      BOP_AES_ES,
      BOP_AES_DS:   result_o = s2_sb;
      BOP_AES_ESM:  result_o = {mixcol(s2_sb[63:32]), mixcol(s2_sb[31:0])};
      BOP_AES_DSM:  result_o = {imixcol(s2_sb[63:32]), imixcol(s2_sb[31:0])};
      BOP_AES_KS1I: result_o = {ks1_w, ks1_w};
      default:      result_o = s2_base;
    endcase
  end

endmodule
