// slop_ooo_iq, the integer queue of the planned out-of-order core: every
// instruction that goes in leaves once, unless a wrong guess drops it; not
// before its operands are there; and the oldest ready ones go first.
//
// Two instructions, any two, are watched. They carry a mark in the data that
// the queue hands through: A, and a younger one B. Whatever is shown for A
// holds for every instruction, because the solver may choose any as A.
// The operands of A are reg_n[0] and reg_n[1], chosen freely during the
// first reset, so that their owners can be followed from then on.
//
// Assumptions, all on inputs, as the rename stage and the units outside
// keep them:
//   - a group comes only when room_o was set
//   - the mask of an instruction is the set of open branches before it; only
//     open ones are resolved or flushed, one flush at a time, and not a
//     branch that is resolved in the same cycle
//   - a new destination is given out once, and not while A waits to read it
//     or its last owner is still on its way
//   - A does not read a register whose owner was dropped before it wrote it
// Results may be announced at any time (wake_dst_i): the queue believes them.
`default_nettype none
module fv_ooo_iq #(
    parameter int LANES    = 2,
    parameter int ENTRIES  = 6,
    parameter int TAG_W    = 3,
    parameter int BRANCHES = 2,
    parameter int BR_PICKS = 1,
    parameter int WAKES    = 1
) (
    input wire                              clk_i,
    input wire                              rst_ni,
    input wire [LANES-1:0]                  valid_i,
    input wire [LANES-1:0]                  branch_i,
    input wire [LANES-1:0][1:0][TAG_W-1:0]  src_i,
    input wire [LANES-1:0][TAG_W-1:0]       dst_i,
    input wire [LANES-1:0]                  open_i,     // this lane opens a branch
    input wire [LANES-1:0][BRANCHES-1:0]    open_bit_i, // with this bit
    input wire [LANES-1:0][TAG_W-1:0]       away_dst_i, // this lane's result comes from outside
    input wire [WAKES-1:0][TAG_W-1:0]       wake_dst_i,
    input wire [BRANCHES-1:0]               resolve_i,
    input wire [BRANCHES-1:0]               flush_i,
    input wire [LANES-1:0]                  pick_a_i,   // watch this one as A
    input wire [LANES-1:0]                  pick_b_i,
    input wire [1:0][TAG_W-1:0]             reg_n_i
);
  logic                  started = 1'b0;   // the first reset is over
  logic [1:0][TAG_W-1:0] reg_n;
  always_ff @(posedge clk_i) begin
    started <= started || !rst_ni;
    if (!started) reg_n <= reg_n_i;
  end

  logic                             room;
  logic [LANES-1:0]                 ins_valid, out_valid, out_branch;
  logic [LANES-1:0][BRANCHES-1:0]   ins_mask, out_mask;
  logic [LANES-1:0][1:0]            ins_data, out_data;   // {B, A}
  logic [LANES-1:0][1:0][TAG_W-1:0] out_src;
  logic [LANES-1:0][TAG_W-1:0]      out_dst;
  slop_ooo_iq #(
      .LANES(LANES), .ENTRIES(ENTRIES), .TAG_W(TAG_W), .BRANCHES(BRANCHES), .BR_PICKS(BR_PICKS),
      .AWAY(LANES), .WAKES(WAKES), .DATA_W(2)
  ) dut (
      .clk_i, .rst_ni, .ins_valid_i(ins_valid), .ins_branch_i(branch_i), .ins_src_i(src_i),
      .ins_dst_i(dst_i), .ins_mask_i(ins_mask), .ins_data_i(ins_data), .away_dst_i, .wake_dst_i,
      .resolve_i, .flush_i, .room_o(room), .pick_valid_o(out_valid), .pick_branch_o(out_branch),
      .pick_src_o(out_src), .pick_dst_o(out_dst), .pick_mask_o(out_mask), .pick_data_o(out_data));
  always_comb
    for (int l = 0; l < LANES; l++) ins_valid[l] = valid_i[l] && room && (away_dst_i[l] == '0);

  // ---- Open branches ----
  logic [BRANCHES-1:0]               open_q, opened;
  logic                              bits_free;
  logic [BRANCHES-1:0][BRANCHES-1:0] older_q;   // [b]: the open ones before b
  always_comb begin
    opened = '0;
    bits_free = 1'b1;
    for (int l = 0; l < LANES; l++) begin
      ins_mask[l] = open_q | opened;
      if (open_i[l]) begin
        bits_free &= $onehot(open_bit_i[l]) && ((open_bit_i[l] & ins_mask[l]) == '0);
        opened |= open_bit_i[l];
      end
    end
    m_bit:     assume (bits_free);
    m_resolve: assume ((resolve_i & ~open_q) == '0);
    m_flush:   assume (((flush_i & ~open_q) == '0) && ((flush_i & (flush_i - 1'b1)) == '0) &&
                       ((flush_i & resolve_i) == '0));
  end
  always_ff @(posedge clk_i) begin
    if (!rst_ni) begin
      open_q <= '0;
    end else begin
      open_q <= (open_q | ((flush_i != '0) ? '0 : opened)) & ~resolve_i & ~flush_i;
      for (int b = 0; b < BRANCHES; b++) begin
        if (|(older_q[b] & flush_i)) open_q[b] <= 1'b0;
        older_q[b] <= older_q[b] & ~resolve_i;
        for (int l = 0; l < LANES; l++)
          if (open_i[l] && open_bit_i[l][b]) older_q[b] <= ins_mask[l] & ~resolve_i;
      end
    end
  end

  // ---- What the queue should know, as of this cycle (now) and of the last
  // one (last_q), whose picks are on the outputs now ----
  typedef enum logic [1:0] {USABLE, IN_QUEUE, OUTSIDE, DROPPED} owner_e;
  typedef struct packed {
    logic                       a, b;      // they wait in the queue
    logic                       a_branch;
    logic [TAG_W-1:0]           a_dst;
    logic [BRANCHES-1:0]        a_mask, b_mask;
    logic                       a_was, b_was;       // they were put in once
    owner_e [1:0]               owner;     // of the operands of A
    logic [1:0][BRANCHES-1:0]   owner_mask;
  } state_t;
  typedef struct packed {                  // what came in
    logic [LANES-1:0]               valid, branch, a, b;
    logic [LANES-1:0][TAG_W-1:0]    dst;
    logic [LANES-1:0][BRANCHES-1:0] mask;
    logic [LANES-1:0][TAG_W-1:0]    away;
    logic [WAKES-1:0][TAG_W-1:0]    wake;
    logic [BRANCHES-1:0]            resolve, flush;
  } event_t;
  state_t last_q, now;
  event_t ev_q, ev;
  logic [LANES-1:0] out_a, out_b;
  always_comb begin
    now = last_q;
    for (int l = 0; l < LANES; l++) begin
      out_a[l] = out_valid[l] && out_data[l][0];
      out_b[l] = out_valid[l] && out_data[l][1];
    end
    if (|out_a || |(last_q.a_mask & ev_q.flush)) now.a = 1'b0;
    if (|out_b || |(last_q.b_mask & ev_q.flush)) now.b = 1'b0;
    for (int l = 0; l < LANES; l++) begin
      if (ev_q.a[l]) begin
        now.a = ev_q.flush == '0;
        now.a_was = 1'b1;
        now.a_branch = ev_q.branch[l];
        now.a_dst = ev_q.dst[l];
        now.a_mask = ev_q.mask[l];
      end
      if (ev_q.b[l]) begin
        now.b = ev_q.flush == '0;
        now.b_was = 1'b1;
        now.b_mask = ev_q.mask[l];
      end
    end
    now.a_mask &= ~ev_q.resolve;
    now.b_mask &= ~ev_q.resolve;
    for (int s = 0; s < 2; s++) begin
      for (int l = 0; l < LANES; l++)
        if (out_valid[l] && (out_dst[l] == reg_n[s]) && (last_q.owner[s] == IN_QUEUE))
          now.owner[s] = USABLE;
      for (int w = 0; w < WAKES; w++)
        if ((ev_q.wake[w] == reg_n[s]) && (last_q.owner[s] == OUTSIDE)) now.owner[s] = USABLE;
      if ((now.owner[s] != USABLE) && |(last_q.owner_mask[s] & ev_q.flush)) now.owner[s] = DROPPED;
      for (int l = 0; l < LANES; l++)
        if ((ev_q.valid[l] && (ev_q.dst[l] == reg_n[s])) || (ev_q.away[l] == reg_n[s])) begin
          now.owner[s] = (ev_q.flush != '0) ? DROPPED : ev_q.valid[l] ? IN_QUEUE : OUTSIDE;
          now.owner_mask[s] = ev_q.mask[l];
        end
      now.owner_mask[s] &= ~ev_q.resolve;
      if (reg_n[s] == '0) now.owner[s] = USABLE;
    end
  end

  // ---- The marks, and the rules for the registers ----
  logic [LANES-1:0] mark_a, mark_b;
  logic             a_reads, given_once, given_free;
  always_comb begin
    logic a_seen, b_seen;
    a_seen = now.a_was;
    b_seen = now.b_was;
    for (int l = 0; l < LANES; l++) begin
      mark_b[l] = ins_valid[l] && pick_b_i[l] && a_seen && !b_seen;
      b_seen |= mark_b[l];
      mark_a[l] = ins_valid[l] && pick_a_i[l] && !a_seen && (src_i[l] == reg_n);
      a_seen |= mark_a[l];
      ins_data[l] = {mark_b[l], mark_a[l]};
    end
    a_reads = 1'b1;
    given_once = 1'b1;
    given_free = 1'b1;
    for (int s = 0; s < 2; s++) begin
      logic given, read;                   // by the lanes up to this one
      given = 1'b0;
      read = 1'b0;
      for (int l = 0; l < LANES; l++) begin
        read |= mark_a[l];
        if (mark_a[l]) a_reads &= given || (now.owner[s] != DROPPED);
        if (((ins_valid[l] && (dst_i[l] == reg_n[s])) || (away_dst_i[l] == reg_n[s])) &&
            (reg_n[s] != '0)) begin
          given_once &= !given && !read;
          given = 1'b1;
        end
      end
      if (given) given_free &= !now.a && (now.owner[s] inside {USABLE, DROPPED});
    end
    m_a_reads:    assume (a_reads);
    m_given_once: assume (given_once);
    m_given_free: assume (given_free);
  end
  always_comb begin
    ev.valid = ins_valid;
    ev.branch = branch_i;
    ev.a = mark_a;
    ev.b = mark_b;
    ev.dst = dst_i;
    ev.mask = ins_mask;
    ev.away = away_dst_i;
    ev.wake = wake_dst_i;
    ev.resolve = resolve_i;
    ev.flush = flush_i;
  end
  always_ff @(posedge clk_i) begin
    if (!rst_ni) begin
      last_q <= '0;
      ev_q <= '0;
    end else begin
      last_q <= now;
      ev_q <= ev;
    end
  end

  // ---- What must hold ----
  localparam int CW = $clog2(LANES + 1);
  logic          a_ready, a_flushed, b_first, same, gap;
  logic [CW-1:0] picked, picked_branches;
  always_comb begin
    a_ready = last_q.a && (last_q.owner[0] == USABLE) && (last_q.owner[1] == USABLE);
    a_flushed = |(last_q.a_mask & ev_q.flush);
    picked = '0;
    picked_branches = '0;
    b_first = 1'b0;
    same = 1'b1;
    gap = 1'b0;
    for (int l = 0; l < LANES; l++) begin
      picked += CW'(out_valid[l]);
      picked_branches += CW'(out_valid[l] && out_branch[l]);
      gap |= out_valid[l] && (picked != CW'(l + 1));
      for (int k = l; k < LANES; k++) b_first |= out_b[l] && out_a[k];
      if (out_a[l])
        same &= (out_src[l] == reg_n) && (out_dst[l] == last_q.a_dst) &&
                (out_branch[l] == last_q.a_branch) &&
                (out_mask[l] == (last_q.a_mask & ~ev_q.resolve));
    end
  end
  always_comb if (started && rst_ni) begin
    if (|out_a) begin
      a_once:    assert (last_q.a && $onehot(out_a) && !a_flushed);
      a_not_yet: assert (a_ready);
      a_same:    assert (same);
    end
    a_lanes:    assert (!gap && !b_first);
    a_branches: assert (picked_branches <= CW'(BR_PICKS));
    // A is ready and stays behind: only for older ones, never for B.
    if (a_ready && !(|out_a) && !a_flushed) begin
      a_starts: assert ((picked == CW'(LANES)) ||
                        (last_q.a_branch && (picked_branches == CW'(BR_PICKS))));
      a_oldest: assert (!(|out_b) || (last_q.a_branch && !(|(out_b & out_branch)) &&
                                      (picked_branches == CW'(BR_PICKS))));
    end
  end

  // ---- How the queue keeps it, for the induction ----
  // Not promises to the outside: they tie the entries of the queue to what
  // was followed above. They are proven like the rest.
  logic [ENTRIES-1:0]      at_a, at_b, ready;
  logic [1:0][ENTRIES-1:0] at_reg;       // who writes the operands of A
  logic                    order, masks, kinds, a_entry, b_entry, owners, closed;
  assign ready = dut.ready_q | dut.ready_br_q;
  always_comb
    for (int i = 0; i < ENTRIES; i++) begin
      at_a[i] = dut.valid_q[i] && dut.data_q[i][0];
      at_b[i] = dut.valid_q[i] && dut.data_q[i][1];
      for (int s = 0; s < 2; s++) at_reg[s][i] = dut.valid_q[i] && (dut.dst_q[i] == reg_n[s]);
    end
  always_comb begin
    order = 1'b1;
    masks = 1'b1;
    kinds = (ready & ~dut.valid_q) == '0;
    a_entry = 1'b1;
    b_entry = 1'b1;
    for (int i = 0; i < ENTRIES; i++) begin
      kinds &= !(dut.ready_q[i] && dut.branch_q[i]) && !(dut.ready_br_q[i] && !dut.branch_q[i]);
      // Of two entries one is older; and that is an order.
      for (int j = 0; j < ENTRIES; j++)
        if ((i != j) && dut.valid_q[i] && dut.valid_q[j]) begin
          order &= dut.older_q[i][j] != dut.older_q[j][i];
          if (dut.older_q[i][j]) masks &= (dut.mask_q[j] & ~dut.mask_q[i]) == '0;
          for (int k = 0; k < ENTRIES; k++)
            if (dut.valid_q[k] && dut.older_q[i][j] && dut.older_q[j][k])
              order &= dut.older_q[i][k];
        end
      if (dut.valid_q[i]) begin
        order &= !dut.older_q[i][i];
        masks &= (dut.mask_q[i] & ~open_q) == '0;
        for (int b = 0; b < BRANCHES; b++)
          if (dut.mask_q[i][b]) masks &= (older_q[b] & ~dut.mask_q[i]) == '0;
      end
      if (at_a[i]) begin
        a_entry &= (dut.src_q[i] == reg_n) && (dut.dst_q[i] == now.a_dst) &&
                   (dut.branch_q[i] == now.a_branch) && (dut.mask_q[i] == now.a_mask) &&
                   (ready[i] == ((now.owner[0] == USABLE) && (now.owner[1] == USABLE)));
        for (int s = 0; s < 2; s++) begin
          a_entry &= (dut.waits_q[i][s] == ((now.owner[s] == IN_QUEUE) ? at_reg[s] : '0)) &&
                     (dut.out_q[i][s] == (now.owner[s] == OUTSIDE)) &&
                     (now.owner[s] != DROPPED) &&
                     ((now.owner[s] == USABLE) || ((now.owner_mask[s] & ~now.a_mask) == '0));
        end
      end
      if (at_b[i]) begin
        b_entry &= dut.mask_q[i] == now.b_mask;
        for (int j = 0; j < ENTRIES; j++) if (at_a[j]) b_entry &= dut.older_q[i][j];
      end
    end
  end
  always_comb begin
    owners = !dut.busy_q[0];
    for (int s = 0; s < 2; s++) begin
      if (reg_n[s] != '0) begin
        owners &= (now.owner[s] == IN_QUEUE) ? $onehot(at_reg[s]) : (at_reg[s] == '0);
        if (now.owner[s] != DROPPED)
          owners &= dut.busy_q[reg_n[s]] == (now.owner[s] == OUTSIDE);
        for (int i = 0; i < ENTRIES; i++)
          if (at_reg[s][i]) owners &= dut.mask_q[i] == now.owner_mask[s];
        if (now.owner[s] inside {IN_QUEUE, OUTSIDE}) begin
          owners &= (now.owner_mask[s] & ~open_q) == '0;
          for (int b = 0; b < BRANCHES; b++)
            if (now.owner_mask[s][b]) owners &= (older_q[b] & ~now.owner_mask[s]) == '0;
        end
      end
    end
    // The branches before an open branch, and before those.
    closed = 1'b1;
    for (int b = 0; b < BRANCHES; b++)
      if (open_q[b]) begin
        closed &= !older_q[b][b] && ((older_q[b] & ~open_q) == '0);
        for (int c = 0; c < BRANCHES; c++)
          if (older_q[b][c]) closed &= (older_q[c] & ~older_q[b]) == '0;
      end
  end
  always_comb if (started && rst_ni) begin
    h_open:   assert (closed);
    h_order:  assert (order);
    h_masks:  assert (masks);
    h_kinds:  assert (kinds);
    h_a:      assert ((now.a ? $onehot(at_a) : (at_a == '0)) && a_entry && (!now.a || now.a_was));
    h_b:      assert ((now.b ? $onehot(at_b) : (at_b == '0)) && b_entry && (!now.b || now.b_was) &&
                      (!now.b_was || now.a_was));
    h_owners: assert (owners);
    h_room:   assert (!room || ($countones(~dut.valid_q) >= LANES));
    c_wait:  cover (|out_a && last_q.b && (last_q.owner_mask[0] != '0) && (reg_n[0] != reg_n[1]));
    c_late:  cover (|out_b && now.a);
    c_drop:  cover (last_q.a && a_flushed && (last_q.owner[1] == OUTSIDE));
    c_full:  cover (&dut.valid_q && now.a);
  end
endmodule
`default_nettype wire
