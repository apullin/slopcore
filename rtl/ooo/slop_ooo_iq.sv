// Integer queue of the planned out-of-order core (#187, #190): wake and
// pick in one cycle. An instruction picked now makes the ones that wait
// for its result ready for the next cycle.
//
//   ready  ->  pick the oldest LANES  ->  who waited for them?  ->  ready
//
// An operand does not wait for a register number but for a place in the
// queue (waits_q), so the pick itself wakes it and no number has to be
// read and compared in the loop. "Nothing left to wait for" is a wide AND
// and uses a carry chain, the fastest one an FPGA has. Results from outside (loads, multiplies,
// the other pair of lanes) come with their register number and do take
// the compare, but they start at a register.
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
  localparam int LW = $clog2(LANES);

  logic [N-1:0]                 valid_q, branch_q;
  logic [N-1:0]                 ready_q, ready_br_q;  // others, branches
  logic [N-1:0][N-1:0]          older_q;   // [i][j]: j came before i
  logic [N-1:0][1:0][N-1:0]     waits_q;   // [i][s][j]: operand s waits for entry j
  logic [N-1:0][1:0]            out_q;     // it waits for a result from outside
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

  // Bit g: none of the entries 3g to 3g+2 is waited for, unless it is
  // picked now. Six inputs, one LUT.
  localparam int G = (N + 2) / 3;
  function automatic logic [G-1:0] over(input logic [N-1:0] waits, input logic [N-1:0] picked);
    over = '1;
    for (int j = 0; j < N; j++) if (waits[j] && !picked[j]) over[j/3] = 1'b0;
  endfunction
  // All bits set, with a carry chain.
  localparam int AW = 2 * G + 4;
  function automatic logic all(input logic [AW-1:0] v);
    logic [AW-1:0] unused;
    {all, unused} = {1'b0, v} + (AW+1)'(1);
  endfunction

  // ---- Pick: lane k takes the one with k older ones that start ----
  // Of the older ready branches at most BR_PICKS start.
  logic [N-1:0]            grant;
  logic [LANES-1:0][N-1:0] sel;
  for (genvar i = 0; i < N; i++) begin : g_pick
    logic [LANES:0]    others, start;    // [p]: p or more older ones
    logic [BR_PICKS:0] branches;
    logic              ready;
    slop_ooo_count #(.N(N), .MOST(LANES)) u_others (
        .v_i(ready_q & older_q[i]), .at_least_o(others));
    slop_ooo_count #(.N(N), .MOST(BR_PICKS)) u_branches (
        .v_i(ready_br_q & older_q[i]), .at_least_o(branches));
    always_comb begin
      start = others;
      for (int b = 1; b <= BR_PICKS; b++)
        for (int p = b; p <= LANES; p++) start[p] |= branches[b] && others[p-b];
      ready = ready_q[i] || (ready_br_q[i] && !branches[BR_PICKS]);
      grant[i] = ready && !start[LANES];
      for (int k = 0; k < LANES; k++) sel[k][i] = ready && start[k] && !start[k+1];
    end
  end

  // ---- Places for the new ones: from both ends, two each ----
  logic [LANES-1:0][N-1:0] place;    // one-hot, 0 if nothing comes in
  logic [LANES-1:0][N-1:0] earlier;  // those of the lanes before this one
  logic [N-1:0]            fresh;    // filled in this cycle
  logic [N-1:0][LW-1:0]    lane_of;  // by this lane
  for (genvar l = 0; l < LANES; l++) begin : g_place
    for (genvar i = 0; i < N; i++) begin : g_entry
      logic [N-1:0] nearer;          // free places nearer to this lane's end
      for (genvar j = 0; j < N; j++) begin : g_nearer
        assign nearer[j] = !valid_q[j] && ((l % 2 == 0) ? (j < i) : (j > i));
      end
      if (l < 2) begin : g_first
        assign place[l][i] = !valid_q[i] && !(|nearer) && ins_valid_i[l];
      end else begin : g_second
        logic [2:0] near;            // [k]: k or more of them
        slop_ooo_count #(.N(N), .MOST(2)) u_nearer (.v_i(nearer), .at_least_o(near));
        assign place[l][i] = !valid_q[i] && (near == 3'b011) && ins_valid_i[l];
      end
    end
  end
  always_comb begin
    fresh = '0;
    for (int l = 0; l < LANES; l++) begin
      earlier[l] = fresh;
      fresh |= place[l];
    end
    lane_of = '0;
    for (int i = 0; i < N; i++)
      for (int l = 0; l < LANES; l++) if (place[l][i]) lane_of[i] |= LW'(l);
  end

  // ---- What the new ones wait for ----
  logic [LANES-1:0][1:0][N-1:0] match;       // the operand comes from entry j
  logic [LANES-1:0][1:0][N-1:0] new_waits;   // the same less the ones picked now,
                                             // or from an earlier lane
  logic [LANES-1:0][1:0]        new_out;     // or from outside
  logic [LANES-1:0]             new_ready;
  always_comb begin
    for (int l = 0; l < LANES; l++) begin
      logic [1:0] lane;
      for (int s = 0; s < 2; s++) begin
        logic [TAG_W-1:0] r;
        r = ins_src_i[l][s];
        for (int j = 0; j < N; j++) match[l][s][j] = valid_q[j] && same(dst_q[j], r) && (r != '0);
        new_waits[l][s] = match[l][s] & ~grant;
        lane[s] = 1'b0;
        for (int m = 0; m < l; m++)
          if (same(ins_dst_i[m], r) && (r != '0)) begin
            lane[s] |= ins_valid_i[m];
            new_waits[l][s] |= place[m];
          end
        // The register may still be busy for its last owner, who was dropped.
        new_out[l][s] = busy_q[r] && !woken(r, wake_dst_i) && !lane[s];
        for (int a = 0; a < AWAY; a++) new_out[l][s] |= same(away_dst_i[a], r) && (r != '0);
      end
      new_ready[l] = all({~lane, ~new_out[l], over(match[l][0], grant), over(match[l][1], grant)});
    end
  end

  // ---- Next state ----
  logic [N-1:0]      killed, valid_d, branch_d;
  logic [1:0][N-1:0] stay, ready_d;    // [1]: branches, [0]: others
  always_comb begin
    for (int i = 0; i < N; i++) begin
      logic [1:0] here;
      killed[i] = |(flush_i & mask_q[i]);
      valid_d[i] = (valid_q[i] && !grant[i] && !killed[i]) || (fresh[i] && (flush_i == '0));
      branch_d[i] = fresh[i] ? ins_branch_i[lane_of[i]] : branch_q[i];
      for (int s = 0; s < 2; s++) here[s] = !out_q[i][s] || woken(src_q[i][s], wake_dst_i);
      for (int b = 0; b < 2; b++) begin
        // The new ones join behind the chains, in one LUT for each entry.
        stay[b][i] = all({here, !grant[i], valid_q[i] && !killed[i] && (branch_q[i] == b[0]),
                          over(waits_q[i][0], grant), over(waits_q[i][1], grant)});
        ready_d[b][i] = stay[b][i] || (fresh[i] && (branch_d[i] == b[0]) && (flush_i == '0) &&
                                       new_ready[lane_of[i]]);
      end
    end
  end

  // ---- Room for a full group in the next cycle ----
  // The places that are free now and those of the ones that start must be
  // enough for the group that comes in now and another one. What a flush
  // frees counts one cycle later. All of them: [k] for k or more.
  logic [2*LANES:0]  free;
  logic [LANES:0]    others, coming, start;
  logic [BR_PICKS:0] branches;
  logic              room;
  slop_ooo_count #(.N(N), .MOST(2*LANES)) u_free (.v_i(~valid_q), .at_least_o(free));
  slop_ooo_count #(.N(LANES), .MOST(LANES)) u_coming (.v_i(ins_valid_i), .at_least_o(coming));
  slop_ooo_count #(.N(N), .MOST(LANES)) u_others (.v_i(ready_q), .at_least_o(others));
  slop_ooo_count #(.N(N), .MOST(BR_PICKS)) u_branches (.v_i(ready_br_q), .at_least_o(branches));
  always_comb begin
    start = others;
    for (int b = 1; b <= BR_PICKS; b++)
      for (int p = b; p <= LANES; p++) start[p] |= branches[b] && others[p-b];
    room = 1'b0;
    for (int c = 0; c <= LANES; c++)
      for (int p = 0; p <= LANES; p++)
        room |= ((c == LANES) || !coming[(c+1)%(LANES+1)]) && start[p] && free[LANES+c-p];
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
      ready_q    <= ready_d[0];
      ready_br_q <= ready_d[1];
      room_o     <= room;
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
        waits_q[i][s] <= waits_q[i][s] & ~grant;
        if (woken(src_q[i][s], wake_dst_i)) out_q[i][s] <= 1'b0;
      end
      for (int j = 0; j < N; j++)
        if (fresh[j]) older_q[i][j] <= 1'b0;
      mask_q[i] <= mask_q[i] & ~resolve_i;
      if (fresh[i]) begin
        waits_q[i] <= new_waits[lane_of[i]];
        out_q[i]   <= new_out[lane_of[i]];
        older_q[i] <= valid_q | earlier[lane_of[i]];
        src_q[i]   <= ins_src_i[lane_of[i]];
        dst_q[i]   <= ins_dst_i[lane_of[i]];
        mask_q[i]  <= ins_mask_i[lane_of[i]] & ~resolve_i;
        data_q[i]  <= ins_data_i[lane_of[i]];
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
