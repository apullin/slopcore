// Integer queue of the planned out-of-order core (#187, #190): wake and
// pick in one cycle. An instruction picked now makes the ones that wait
// for its result ready for the next cycle.
//
//   ready  ->  pick the oldest LANES  ->  who waited for them?  ->  ready
//
// An operand does not wait for a register number but for a place in the
// queue (from_q): "was my place picked?" is one multiplexer, and no number
// has to be read and compared in the loop. Results from outside (loads,
// multiplies, the other pair of lanes) come with their register number
// and do take the compare, but they start at a register.
//
//   ins_*     a group from rename, lane 0 first in the program. Only
//             when room_o is set
//   away_*    instructions of the same cycle whose result comes from
//             outside: their register is waited for until wake_*
//   resolve_i branches that were guessed right: forget them
//   flush_i   a branch that was guessed wrong: drop everything younger,
//             the group that comes in this cycle included
//
// Register number 0 means no register: x0 is always there.
`default_nettype none
module slop_ooo_iq #(
    parameter int LANES    = 2,    // instructions in and out per cycle
    parameter int ENTRIES  = 12,
    parameter int TAG_W    = 6,    // physical register number
    parameter int BRANCHES = 8,    // branches in flight, one bit each
    parameter int BR_PICKS = 1,    // branches started per cycle
    parameter int AWAY     = 2,
    parameter int WAKES    = 2,
    parameter int DATA_W   = 16    // whatever else the instruction needs next
) (
    input  wire                                clk_i,
    input  wire                                rst_ni,
    input  wire  [LANES-1:0]                   ins_valid_i,
    input  wire  [LANES-1:0]                   ins_branch_i,
    input  wire  [LANES-1:0][1:0][TAG_W-1:0]   ins_src_i,
    input  wire  [LANES-1:0][TAG_W-1:0]        ins_dst_i,
    input  wire  [LANES-1:0][BRANCHES-1:0]     ins_mask_i,    // the older branches
    input  wire  [LANES-1:0][DATA_W-1:0]       ins_data_i,
    input  wire  [AWAY-1:0][TAG_W-1:0]         away_dst_i,    // 0: none
    input  wire  [WAKES-1:0][TAG_W-1:0]        wake_dst_i,    // 0: none
    input  wire  [BRANCHES-1:0]                resolve_i,
    input  wire  [BRANCHES-1:0]                flush_i,
    output logic                               room_o,
    output logic [LANES-1:0]                   pick_valid_o,  // lane 0: the oldest
    output logic [LANES-1:0]                   pick_branch_o,
    output logic [LANES-1:0][1:0][TAG_W-1:0]   pick_src_o,
    output logic [LANES-1:0][TAG_W-1:0]        pick_dst_o,
    output logic [LANES-1:0][BRANCHES-1:0]     pick_mask_o,
    output logic [LANES-1:0][DATA_W-1:0]       pick_data_o
);
  localparam int N = ENTRIES;
  localparam int IW = $clog2(N);

  logic [N-1:0]                 valid_q, branch_q;
  logic [N-1:0]                 ready_q, ready_br_q;  // others, branches
  logic [N-1:0][N-1:0]          older_q;   // [i][j]: j came before i
  logic [N-1:0][1:0]            wait_q;    // operand s waits for an instruction
  logic [N-1:0][1:0][IW-1:0]    from_q;    // in this entry
  logic [N-1:0][1:0]            out_q;     // or for a result from outside
  logic [N-1:0][1:0][TAG_W-1:0] src_q;
  logic [N-1:0][TAG_W-1:0]      dst_q;
  logic [N-1:0][BRANCHES-1:0]   mask_q;
  logic [N-1:0][DATA_W-1:0]     data_q;
  logic [2**TAG_W-1:0]          busy_q;    // registers that come from outside

  function automatic logic same(input logic [TAG_W-1:0] a, b);
    return !(|(a ^ b));
  endfunction
  function automatic logic woken(input logic [TAG_W-1:0] r, input logic [WAKES-1:0][TAG_W-1:0] w);
    woken = 1'b0;
    for (int k = 0; k < WAKES; k++) woken |= same(r, w[k]);
  endfunction

  function automatic logic [IW-1:0] number(input logic [N-1:0] one_hot);
    number = '0;
    for (int i = 0; i < N; i++) if (one_hot[i]) number |= IW'(i);
  endfunction

  // ---- Pick: lane k takes the one with k older ones that start ----
  // Of the older ready branches at most BR_PICKS start.
  logic [N-1:0]            grant;
  logic [LANES-1:0][N-1:0] sel;
  for (genvar i = 0; i < N; i++) begin : g_pick
    logic [LANES:0]    others;
    logic [BR_PICKS:0] branches;
    slop_ooo_count #(.N(N), .MOST(LANES)) u_others (
        .v_i(ready_q & older_q[i]), .is_o(others));
    slop_ooo_count #(.N(N), .MOST(BR_PICKS)) u_branches (
        .v_i(ready_br_q & older_q[i]), .is_o(branches));
    always_comb begin
      grant[i] = 1'b0;
      for (int k = 0; k < LANES; k++) begin
        sel[k][i] = 1'b0;
        for (int b = 0; (b <= BR_PICKS) && (b <= k); b++)
          sel[k][i] |= others[k-b] && branches[b] &&
                       (ready_q[i] || (ready_br_q[i] && (b != BR_PICKS)));
        grant[i] |= sel[k][i];
      end
    end
  end

  // ---- Places for the new ones: from both ends, two each ----
  logic [LANES-1:0][N-1:0] place;    // one-hot, 0 if nothing comes in
  logic [LANES-1:0][N-1:0] earlier;  // those of the lanes before this one
  logic [N-1:0]            fresh;    // filled in this cycle
  for (genvar l = 0; l < LANES; l++) begin : g_place
    for (genvar i = 0; i < N; i++) begin : g_entry
      logic [N-1:0] nearer;          // free places nearer to this lane's end
      for (genvar j = 0; j < N; j++) begin : g_nearer
        assign nearer[j] = !valid_q[j] && ((l % 2 == 0) ? (j < i) : (j > i));
      end
      if (l < 2) begin : g_first
        assign place[l][i] = !valid_q[i] && !(|nearer) && ins_valid_i[l];
      end else begin : g_second
        logic [2:0] is;
        slop_ooo_count #(.N(N), .MOST(2)) u_nearer (.v_i(nearer), .is_o(is));
        assign place[l][i] = !valid_q[i] && (is == 3'b010) && ins_valid_i[l];
      end
    end
  end
  always_comb begin
    fresh = '0;
    for (int l = 0; l < LANES; l++) begin
      earlier[l] = fresh;
      fresh |= place[l];
    end
  end

  // ---- What the new ones wait for ----
  logic [LANES-1:0][1:0]         new_wait;   // for an entry that is not picked now
  logic [LANES-1:0][1:0][IW-1:0] new_from;
  logic [LANES-1:0][1:0]         new_out;    // for a result from outside
  logic [LANES-1:0]              new_ready;
  always_comb begin
    for (int l = 0; l < LANES; l++) begin
      new_ready[l] = 1'b1;
      for (int s = 0; s < 2; s++) begin
        logic [TAG_W-1:0] r;
        logic [N-1:0]     match;
        logic             lane;      // it comes from an earlier lane
        r = ins_src_i[l][s];
        for (int j = 0; j < N; j++) match[j] = valid_q[j] && same(dst_q[j], r) && (r != '0);
        lane = 1'b0;
        new_from[l][s] = number(match);
        new_wait[l][s] = |match && !grant[number(match)];
        for (int m = 0; m < l; m++)
          if (same(ins_dst_i[m], r) && ins_valid_i[m] && (r != '0)) begin
            lane = 1'b1;
            new_from[l][s] = number(place[m]);
          end
        // The register may still be busy for its last owner, who was dropped.
        new_out[l][s] = busy_q[r] && !woken(r, wake_dst_i) && !lane;
        for (int a = 0; a < AWAY; a++) new_out[l][s] |= same(away_dst_i[a], r) && (r != '0);
        new_wait[l][s] |= lane;
        new_ready[l] &= !new_wait[l][s] && !new_out[l][s];
      end
    end
  end

  // ---- Next state ----
  logic [N-1:0] killed, valid_d, ready_d, branch_d;
  always_comb begin
    for (int i = 0; i < N; i++) begin
      killed[i] = |(flush_i & (mask_q[i] | {BRANCHES{fresh[i]}}));
      valid_d[i] = ((valid_q[i] && !grant[i]) || fresh[i]) && !killed[i];
      branch_d[i] = branch_q[i];
      ready_d[i] = valid_q[i];
      for (int s = 0; s < 2; s++)
        ready_d[i] &= !(wait_q[i][s] && !grant[from_q[i][s]]) &&
                      !(out_q[i][s] && !woken(src_q[i][s], wake_dst_i));
      for (int l = 0; l < LANES; l++) begin
        ready_d[i] |= place[l][i] && new_ready[l];
        if (place[l][i]) branch_d[i] = ins_branch_i[l];
      end
      ready_d[i] &= !grant[i] && !killed[i];
    end
  end

  // ---- Room for a full group in the next cycle ----
  // Free places less the ones filled now, plus those of the ones that
  // start. What a flush frees counts one cycle later.
  logic [2*LANES:0]  free;
  logic [LANES:0]    others, coming, start;
  logic [BR_PICKS:0] branches;
  logic [LANES:0]    enough;    // [p]: room if p of them start
  slop_ooo_count #(.N(N), .MOST(2*LANES)) u_free (.v_i(~valid_q), .is_o(free));
  slop_ooo_count #(.N(LANES), .MOST(LANES)) u_coming (.v_i(ins_valid_i), .is_o(coming));
  slop_ooo_count #(.N(N), .MOST(LANES)) u_others (.v_i(ready_q), .is_o(others));
  slop_ooo_count #(.N(N), .MOST(BR_PICKS)) u_branches (.v_i(ready_br_q), .is_o(branches));
  always_comb begin
    enough = '0;
    for (int p = 0; p <= LANES; p++)
      for (int f = 0; f <= 2 * LANES; f++)
        for (int c = 0; c <= LANES; c++)
          if (f - c + p >= LANES) enough[p] |= free[f] && coming[c];
    start = '0;
    for (int o = 0; o <= LANES; o++)
      for (int b = 0; b <= BR_PICKS; b++)
        start[(o + b > LANES) ? LANES : o + b] |= others[o] && branches[b];
  end

  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      valid_q    <= '0;
      ready_q    <= '0;
      ready_br_q <= '0;
      busy_q     <= '0;
      room_o     <= 1'b0;
    end else begin
      valid_q    <= valid_d;
      ready_q    <= ready_d & ~branch_d;
      ready_br_q <= ready_d & branch_d;
      room_o     <= |(start & enough);
      for (int r = 1; r < 2**TAG_W; r++) begin
        if (woken(TAG_W'(r), wake_dst_i)) busy_q[r] <= 1'b0;
        for (int l = 0; l < LANES; l++)
          if (same(TAG_W'(r), ins_dst_i[l]) && ins_valid_i[l]) busy_q[r] <= 1'b0;
        for (int a = 0; a < AWAY; a++)
          if (same(TAG_W'(r), away_dst_i[a])) busy_q[r] <= 1'b1;
      end
    end
  end

  always_ff @(posedge clk_i) begin
    branch_q <= branch_d;
    for (int i = 0; i < N; i++) begin
      for (int s = 0; s < 2; s++) begin
        if (grant[from_q[i][s]]) wait_q[i][s] <= 1'b0;
        if (woken(src_q[i][s], wake_dst_i)) out_q[i][s] <= 1'b0;
      end
      for (int j = 0; j < N; j++)
        if (fresh[j]) older_q[i][j] <= 1'b0;
      mask_q[i] <= mask_q[i] & ~resolve_i;
      for (int l = 0; l < LANES; l++)
        if (place[l][i]) begin
          wait_q[i]  <= new_wait[l];
          from_q[i]  <= new_from[l];
          out_q[i]   <= new_out[l];
          for (int j = 0; j < N; j++) older_q[i][j] <= (j != i) && (valid_q[j] || earlier[l][j]);
          src_q[i]   <= ins_src_i[l];
          dst_q[i]   <= ins_dst_i[l];
          mask_q[i]  <= ins_mask_i[l] & ~resolve_i;
          data_q[i]  <= ins_data_i[l];
        end
    end
  end

  // ---- The picked ones, for the register read ----
  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) pick_valid_o <= '0;
    else
      for (int k = 0; k < LANES; k++) pick_valid_o[k] <= |(sel[k] & ~killed);
  end
  always_ff @(posedge clk_i) begin
    for (int k = 0; k < LANES; k++) begin
      logic                  branch;
      logic [1:0][TAG_W-1:0] src;
      logic [TAG_W-1:0]      dst;
      logic [BRANCHES-1:0]   mask;
      logic [DATA_W-1:0]     data;
      branch = 1'b0;
      src = '0;
      dst = '0;
      mask = '0;
      data = '0;
      for (int i = 0; i < N; i++)
        if (sel[k][i]) begin
          branch |= branch_q[i];
          src    |= src_q[i];
          dst    |= dst_q[i];
          mask   |= mask_q[i];
          data   |= data_q[i];
        end
      pick_branch_o[k] <= branch;
      pick_src_o[k]    <= src;
      pick_dst_o[k]    <= dst;
      pick_mask_o[k]   <= mask & ~resolve_i;
      pick_data_o[k]   <= data;
    end
  end
endmodule
`default_nettype wire
