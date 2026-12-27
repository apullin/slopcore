// slop_ooo_iq alone, with registers in front of it, so that a timing tool
// sees one cycle from register to register (#187).
//
// PAIRS = 2 is the four-lane core as two pairs: lanes 0 and 1 go to the
// first queue, 2 and 3 to the second. What one pair picks wakes its own
// queue at once and the other one a cycle later, from the pick registers,
// like a result from outside.
`default_nettype none
module slop_ooo_iq_top #(
    parameter int LANES    = 2,    // per pair
    parameter int PAIRS    = 1,
    parameter int ENTRIES  = 12,   // per pair
    parameter int TAG_W    = 6,
    parameter int BRANCHES = 8,
    parameter int BR_PICKS = 1,    // per pair
    parameter int WAKES    = 2,
    parameter int DATA_W   = 16
) (
    input  wire                                    clk_i,
    input  wire                                    rst_ni,
    input  wire  [PAIRS*LANES-1:0]                 ins_valid_i,
    input  wire  [PAIRS*LANES-1:0]                 ins_branch_i,
    input  wire  [PAIRS*LANES-1:0][1:0][TAG_W-1:0] ins_src_i,
    input  wire  [PAIRS*LANES-1:0][TAG_W-1:0]      ins_dst_i,
    input  wire  [PAIRS*LANES-1:0][BRANCHES-1:0]   ins_mask_i,
    input  wire  [PAIRS*LANES-1:0][DATA_W-1:0]     ins_data_i,
    input  wire  [PAIRS*LANES-1:0][TAG_W-1:0]      away_dst_i,
    input  wire  [WAKES-1:0][TAG_W-1:0]            wake_dst_i,
    input  wire  [BRANCHES-1:0]                    resolve_i,
    input  wire  [BRANCHES-1:0]                    flush_i,
    output wire  [PAIRS-1:0]                       room_o,
    output wire  [PAIRS*LANES-1:0]                 pick_valid_o,
    output wire  [PAIRS*LANES-1:0]                 pick_branch_o,
    output wire  [PAIRS*LANES-1:0][1:0][TAG_W-1:0] pick_src_o,
    output wire  [PAIRS*LANES-1:0][TAG_W-1:0]      pick_dst_o,
    output wire  [PAIRS*LANES-1:0][BRANCHES-1:0]   pick_mask_o,
    output wire  [PAIRS*LANES-1:0][DATA_W-1:0]     pick_data_o
);
  localparam int ALL = PAIRS * LANES;
  logic [ALL-1:0]                 valid_q, branch_q;
  logic [ALL-1:0][1:0][TAG_W-1:0] src_q;
  logic [ALL-1:0][TAG_W-1:0]      dst_q, away_q;
  logic [ALL-1:0][BRANCHES-1:0]   mask_q;
  logic [ALL-1:0][DATA_W-1:0]     data_q;
  logic [WAKES-1:0][TAG_W-1:0]    wake_q;
  logic [BRANCHES-1:0]            resolve_q, flush_q;
  always_ff @(posedge clk_i) begin
    valid_q   <= ins_valid_i;
    branch_q  <= ins_branch_i;
    src_q     <= ins_src_i;
    dst_q     <= ins_dst_i;
    mask_q    <= ins_mask_i;
    data_q    <= ins_data_i;
    away_q    <= away_dst_i;
    wake_q    <= wake_dst_i;
    resolve_q <= resolve_i;
    flush_q   <= flush_i;
  end

  // With one pair the other one is all zeros.
  logic [PAIRS-1:0][LANES-1:0][TAG_W-1:0] other_ins, other_pick;
  for (genvar p = 0; p < PAIRS; p++) begin : g_pair
    always_comb
      for (int l = 0; l < LANES; l++) begin
        other_ins[p][l]  = (PAIRS == 1 || !valid_q[(PAIRS-1-p)*LANES + l]) ? '0
                           : dst_q[(PAIRS-1-p)*LANES + l];
        other_pick[p][l] = (PAIRS == 1) ? '0 : pick_dst_o[(PAIRS-1-p)*LANES + l];
      end
    slop_ooo_iq #(
        .LANES(LANES), .ENTRIES(ENTRIES), .TAG_W(TAG_W), .BRANCHES(BRANCHES),
        .BR_PICKS(BR_PICKS), .AWAY(ALL + LANES), .WAKES(WAKES + LANES), .DATA_W(DATA_W)
    ) u_iq (
        .clk_i, .rst_ni,
        .ins_valid_i  (valid_q[p*LANES+:LANES]),
        .ins_branch_i (branch_q[p*LANES+:LANES]),
        .ins_src_i    (src_q[p*LANES+:LANES]),
        .ins_dst_i    (dst_q[p*LANES+:LANES]),
        .ins_mask_i   (mask_q[p*LANES+:LANES]),
        .ins_data_i   (data_q[p*LANES+:LANES]),
        .away_dst_i   ({other_ins[p], away_q}),
        .wake_dst_i   ({other_pick[p], wake_q}),
        .resolve_i    (resolve_q),
        .flush_i      (flush_q),
        .room_o       (room_o[p]),
        .pick_valid_o (pick_valid_o[p*LANES+:LANES]),
        .pick_branch_o(pick_branch_o[p*LANES+:LANES]),
        .pick_src_o   (pick_src_o[p*LANES+:LANES]),
        .pick_dst_o   (pick_dst_o[p*LANES+:LANES]),
        .pick_mask_o  (pick_mask_o[p*LANES+:LANES]),
        .pick_data_o  (pick_data_o[p*LANES+:LANES])
    );
  end
endmodule
`default_nettype wire
