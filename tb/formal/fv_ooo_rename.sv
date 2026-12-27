// slop_ooo_rename: every source gets the register of the last instruction
// before it that writes it, also after a wrong guess and after a trap; a new
// register is used by nobody else; and none is ever lost.
//
// Two registers are watched, any ones, chosen freely during the first reset.
//   reg_n of the program: now_q is the register its last writer got, and
//     then_q[b] the same for the place right after branch b.
//   phys_n of the hardware: it holds a finished value (at_done, at_reg), or
//     it has a place in the ring of the free list, where the instructions on
//     their way have the first `count` places.
// list_* are the instructions on their way that write a register, oldest
// first. They say what finishes next.
//
// Assumptions, all on inputs and built in by gating them:
//   - a group comes only when room_o says so, with two branches at most
//   - a branch is resolved or flushed once, while it is open; in the cycle
//     of a flush only branches before the flushed one are resolved
//   - instructions finish in order, with the registers they got, none
//     behind an open branch, and none in the cycle of a trap
`default_nettype none
module fv_ooo_rename #(
    parameter int LANES    = 2,            // 2 or 4
    parameter int TAG_W    = 6,
    parameter int BRANCHES = 4
) (
    input wire                          clk_i,
    input wire                          rst_ni,
    input wire [LANES-1:0]              valid_i,
    input wire [LANES-1:0]              branch_i,
    input wire [LANES-1:0][1:0][4:0]    src_i,
    input wire [LANES-1:0][4:0]         dst_i,
    input wire [BRANCHES-1:0]           resolve_i,
    input wire                          flush_i,
    input wire [$clog2(BRANCHES)-1:0]   flush_no_i,
    input wire                          trap_i,
    input wire [LANES-1:0]              com_i,        // this lane finishes one that writes,
    input wire [LANES-1:0]              com_none_i,   // or one that does not
    input wire [4:0]                    reg_n_i,
    input wire [TAG_W-1:0]              phys_n_i
);
  localparam int CAP = 16 * LANES;         // registers that can be on their way
  localparam int PW = $clog2(CAP) + 1;
  localparam int BW = (LANES > 2) ? 2 : 1;
  localparam int HALF = BRANCHES / 2;
  typedef logic [PW-1:0]    ptr_t;         // counts the writers, modulo 2 * CAP
  typedef logic [TAG_W-1:0] tag_t;
  function automatic logic [PW-2:0] slot(input ptr_t p);
    return p[PW-2:0];
  endfunction

  logic       started = 1'b0;
  logic [4:0] reg_n;
  tag_t       phys_n, phys_0;
  assign phys_0 = started ? phys_n : (int'(phys_n_i) < 32 + CAP) ? phys_n_i : '0;
  always_ff @(posedge clk_i) begin
    started <= started || !rst_ni;
    if (!started) begin
      reg_n <= reg_n_i;
      phys_n <= phys_0;
    end
  end

  // ---- The list, and the branches that are open ----
  logic [CAP-1:0][4:0] list_dst;
  tag_t [CAP-1:0]      list_new;
  ptr_t                give_q, take_q;     // oldest one, one after the newest
  tag_t                done_q;             // reg_n as the finished ones left it,
  tag_t                now_q;              // after the newest one
  tag_t [BRANCHES-1:0] then_q;             // and right after each branch
  logic [BRANCHES-1:0] open_q;
  logic [BRANCHES-1:0][BRANCHES-1:0] older_q;
  ptr_t [BRANCHES-1:0] pos_q;              // take_q right after the branch
  ptr_t                count;              // how many are on their way
  assign count = take_q - give_q;

  // ---- Inputs ----
  logic                            room;
  logic [LANES-1:0]                valid, branch, writes, com, com_valid;
  logic [LANES-1:0][4:0]           com_dst;
  tag_t [LANES-1:0]                com_new, new_reg;
  logic [BRANCHES-1:0]             resolve, flush;
  logic [LANES-1:0][BRANCHES-1:0]  own, mask;
  ptr_t [LANES:0]                  take, give;  // before each lane, after all
  assign valid = valid_i & {LANES{room}};
  assign flush = (flush_i && open_q[flush_no_i]) ? (BRANCHES'(1) << flush_no_i) : '0;
  assign resolve = resolve_i & open_q & ((flush != '0) ? older_q[flush_no_i] : '1);
  always_comb
    for (int l = 0; l < LANES; l++) begin
      branch[l] = valid[l] && branch_i[l];
      for (int m = 0; m < l; m++)
        for (int n = 0; n < m; n++) if (branch[m] && branch[n]) branch[l] = 1'b0;
    end
  always_comb begin
    take[0] = take_q;
    give[0] = give_q;
    for (int l = 0; l < LANES; l++) begin
      writes[l] = valid[l] && (dst_i[l] != 5'd0);
      take[l+1] = take[l] + ptr_t'(writes[l]);
      mask[l] = open_q & ~resolve;
      for (int m = 0; m < l; m++) mask[l] |= own[m];
      com[l] = com_i[l] && !trap_i && (give[l] != take_q);
      for (int b = 0; b < BRANCHES; b++) if (open_q[b] && (give[l] == pos_q[b])) com[l] = 1'b0;
      give[l+1] = give[l] + ptr_t'(com[l]);
      com_valid[l] = com[l] || (com_none_i[l] && !trap_i);
      com_dst[l] = com[l] ? list_dst[slot(give[l])] : 5'd0;
      com_new[l] = com[l] ? list_new[slot(give[l])] : phys_n_i;
    end
  end
  assign own = dut.own;                    // checked at the outputs, one cycle later
  assign new_reg = dut.to;

  logic [LANES-1:0]               out_valid;
  tag_t [LANES-1:0][1:0]          out_src;
  tag_t [LANES-1:0]               out_dst;
  logic [LANES-1:0][BRANCHES-1:0] out_mask, out_branch;
  slop_ooo_rename #(.LANES(LANES), .TAG_W(TAG_W), .BRANCHES(BRANCHES)) dut (
      .clk_i, .rst_ni, .in_valid_i(valid), .in_branch_i(branch), .in_src_i(src_i),
      .in_dst_i(dst_i), .room_o(room), .out_valid_o(out_valid), .out_src_o(out_src),
      .out_dst_o(out_dst), .out_mask_o(out_mask), .out_branch_o(out_branch),
      .resolve_i(resolve), .flush_i(flush), .trap_i, .com_valid_i(com_valid),
      .com_dst_i(com_dst), .com_new_i(com_new));

  logic go;
  assign go = (flush == '0) && !trap_i;
  tag_t [LANES:0] now;                     // before each lane, after all
  always_comb begin
    now[0] = now_q;
    for (int l = 0; l < LANES; l++)
      now[l+1] = (writes[l] && (dst_i[l] == reg_n)) ? new_reg[l] : now[l];
  end
  always_ff @(posedge clk_i) begin
    if (!rst_ni) begin
      give_q <= '0;
      take_q <= '0;
      open_q <= '0;
      done_q <= tag_t'(started ? reg_n : reg_n_i);
      now_q <= tag_t'(started ? reg_n : reg_n_i);
    end else begin
      give_q <= give[LANES];
      now_q <= trap_i ? done_q : (flush != '0) ? then_q[flush_no_i] : now[LANES];
      for (int l = 0; l < LANES; l++) if (com[l] && (com_dst[l] == reg_n)) done_q <= com_new[l];
      take_q <= trap_i ? give_q : (flush != '0) ? pos_q[flush_no_i] : take[LANES];
      open_q <= trap_i ? '0 : (((flush != '0) ? older_q[flush_no_i] : open_q) & ~resolve);
      for (int b = 0; b < BRANCHES; b++) older_q[b] <= older_q[b] & ~resolve;
      if (go)
        for (int l = 0; l < LANES; l++) begin
          if (writes[l]) begin
            list_dst[slot(take[l])] <= dst_i[l];
            list_new[slot(take[l])] <= new_reg[l];
          end
          for (int b = 0; b < BRANCHES; b++)
            if (branch[l] && own[l][b]) begin
              open_q[b] <= 1'b1;
              older_q[b] <= mask[l];
              pos_q[b] <= take[l+1];
              then_q[b] <= now[l+1];
            end
        end
    end
  end

  // ---- phys_n: in the finished state, on its way, or free ----
  logic          at_done_q, at_done, on_way;
  logic [4:0]    at_reg_q, at_reg;
  logic [PW-2:0] at_slot_q, at_slot;       // its place in the ring of the free list
  always_comb begin
    on_way = !at_done_q && (ptr_t'({1'b0, at_slot_q - slot(give_q)}) < count);
    at_done = at_done_q;
    at_reg = at_reg_q;
    at_slot = at_slot_q;
    for (int l = 0; l < LANES; l++)
      if (com[l]) begin
        if (com_new[l] == phys_n) begin
          at_done = 1'b1;
          at_reg = com_dst[l];
        end else if (at_done && (at_reg == com_dst[l])) begin
          at_done = 1'b0;
          at_slot = slot(give[l]);
        end
      end
  end
  always_ff @(posedge clk_i)
    if (!rst_ni) begin
      at_done_q <= int'(phys_0) < 32;
      at_reg_q <= 5'(phys_0);
      at_slot_q <= (PW-1)'(int'(phys_0) - 32);
    end else begin
      at_done_q <= at_done;
      at_reg_q <= at_reg;
      at_slot_q <= at_slot;
    end

  // ---- What the outputs must say, one cycle later ----
  logic [LANES-1:0]               w_valid_q, w_branch_q, w_writes_q;
  logic [LANES-1:0][1:0]          w_reads_q;    // reg_n
  tag_t [LANES-1:0][1:0]          w_src_q;
  tag_t [LANES-1:0]               w_dst_q;
  logic [LANES-1:0][BRANCHES-1:0] w_mask_q, w_own_q;
  logic                           w_used_q;     // phys_n was in use
  logic [BRANCHES-1:0]            w_open_q;
  logic                           w_go_q;       // no flush, no trap, the free list was filled
  ptr_t                           w_com_q;      // finished in the last cycle
  always_ff @(posedge clk_i) begin
    w_valid_q <= rst_ni ? (valid & {LANES{go}}) : '0;
    w_go_q <= go && rst_ni && dut.fill_q[4];
    w_branch_q <= branch;
    w_writes_q <= writes;
    w_mask_q <= mask;
    w_own_q <= own;
    w_dst_q <= new_reg;
    w_used_q <= at_done_q || on_way;
    w_open_q <= open_q;
    w_com_q <= give[LANES] - give_q;
    for (int l = 0; l < LANES; l++)
      for (int s = 0; s < 2; s++) begin
        w_reads_q[l][s] <= src_i[l][s] == reg_n;
        w_src_q[l][s] <= now[l];
      end
  end
  logic src_ok, new_ok, used, same_ok, branch_ok, short_of, bits_left;
  logic [BRANCHES-1:0] taken_bits;
  always_comb begin
    src_ok = 1'b1;
    new_ok = 1'b1;
    used = w_used_q;
    same_ok = 1'b1;
    branch_ok = 1'b1;
    taken_bits = w_open_q;
    for (int l = 0; l < LANES; l++)
      if (out_valid[l]) begin
        for (int s = 0; s < 2; s++) src_ok &= !w_reads_q[l][s] || (out_src[l][s] == w_src_q[l][s]);
        if (w_writes_q[l]) begin
          new_ok &= (out_dst[l] != '0) && !(used && (out_dst[l] == phys_n));
          used |= out_dst[l] == phys_n;
        end
        same_ok &= out_dst[l] == (w_writes_q[l] ? w_dst_q[l] : '0);
        branch_ok &= (out_mask[l] == w_mask_q[l]) && (out_branch[l] == w_own_q[l]) &&
                     (w_branch_q[l] ? $onehot(out_branch[l]) : (out_branch[l] == '0)) &&
                     ((out_branch[l] & taken_bits) == '0);
        taken_bits |= out_branch[l];
      end
    // A reason to have no room: too few registers, or bits for branches.
    short_of = (count + w_com_q) > ptr_t'(CAP - LANES);
    bits_left = 1'b1;                      // in each half, for two branches
    for (int h = 0; h < 2; h++) begin
      logic full, was_full;
      full = 1'b1;
      was_full = 1'b1;
      for (int i = h; i < BRANCHES; i += 2) begin
        full &= open_q[i];
        was_full &= open_q[i] || w_open_q[i];
      end
      bits_left &= !full;
      short_of |= was_full;
    end
  end
  always_comb if (started && rst_ni) begin
    a_valid:  assert (out_valid == w_valid_q);
    a_source: assert (src_ok);
    a_new:    assert (new_ok);
    a_same:   assert (same_ok);
    a_branch: assert (branch_ok);
    if (room) a_room: assert ((count <= ptr_t'(CAP - LANES)) && bits_left);
    // None is lost: with enough of them back there is room again.
    if (!room) a_none_lost: assert (!w_go_q || short_of);
    c_full:  cover (!room && w_go_q && (&open_q));
    c_flush: cover ((flush != '0) && $onehot(open_q & ~older_q[flush_no_i] & ~flush) &&
                    (now_q != then_q[flush_no_i]));
    c_trap:  cover (trap_i && (open_q != '0) && (now_q != done_q) && (give_q != '0));
    c_again: cover (at_done_q && (int'(phys_n) >= 32));
  end

  // ---- How the unit keeps it, for the induction ----
  // Not promises to the outside: they are proven like the rest.
  typedef struct packed {
    logic [LANES-1:0][4:0] row;
    logic [BW-1:0]         bank;
  } place_t;
  typedef struct packed {
    tag_t [31:0]           map;
    logic [LANES-1:0]      writes;
    logic [LANES-1:0][4:0] dst;
    tag_t [LANES-1:0]      to;
    place_t                place;
  } snapshot_t;
  function automatic place_t place(input ptr_t p);
    place.bank = BW'(p % ptr_t'(LANES));
    for (int b = 0; b < LANES; b++) place.row[b] = 5'((p + ptr_t'(LANES - 1 - b)) / ptr_t'(LANES));
  endfunction
  tag_t [CAP-1:0]           ring;
  snapshot_t [BRANCHES-1:0] snap;
  for (genvar i = 0; i < CAP; i++) assign ring[i] = dut.g_free[i%LANES].ram_q[i/LANES];
  for (genvar i = 0; i < BRANCHES; i++) assign snap[i] = dut.g_snapshot[i%2].ram_q[i/2];

  logic list_ok, free_ok, place_ok, order_ok, snap_ok, done_ok;
  logic [LANES-1:0] snap_writes;           // reg_n, in the group of the branch
  tag_t snap_reg;
  always_comb begin
    list_ok = 1'b1;
    free_ok = 1'b1;
    for (int i = 0; i < CAP; i++) begin
      if (ptr_t'({1'b0, (PW-1)'(i) - slot(give_q)}) < count)
        list_ok &= (ring[i] == list_new[i]) && (list_dst[i] != 5'd0);
      if (dut.fill_q[4] || (i / LANES < int'(dut.fill_q)))
        free_ok &= ((ring[i] == phys_n) == (!at_done_q && (at_slot_q == (PW-1)'(i)))) &&
                   (ring[i] != '0);
    end
    done_ok = 1'b1;
    for (int r = 0; r < 32; r++)
      done_ok &= ((dut.done_q[r] == phys_n) == (at_done_q && (at_reg_q == 5'(r)))) &&
                 ((dut.done_q[r] == '0) == (r == 0));
    place_ok = (dut.take_q == place(take_q)) && (dut.give_q == place(give_q + ptr_t'(CAP)));
    order_ok = dut.open_q == open_q;
    snap_ok = 1'b1;
    snap_reg = '0;
    snap_writes = '0;
    for (int b = 0; b < BRANCHES; b++)
      if (open_q[b]) begin
        order_ok &= (dut.older_q[b] == older_q[b]) && ((older_q[b] & ~open_q) == '0) &&
                    (ptr_t'(pos_q[b] - give_q) <= count) && !older_q[b][b];
        for (int c = 0; c < BRANCHES; c++)
          if (open_q[c] && (c != b)) begin
            order_ok &= older_q[b][c] != older_q[c][b];
            if (older_q[b][c])
              order_ok &= ((older_q[c] & ~older_q[b]) == '0) &&
                          (ptr_t'(pos_q[c] - give_q) <= ptr_t'(pos_q[b] - give_q));
          end
        snap_reg = snap[b].map[reg_n];
        for (int l = 0; l < LANES; l++) begin
          snap_writes[l] = snap[b].writes[l] && (snap[b].dst[l] == reg_n);
          if (snap_writes[l]) snap_reg = snap[b].to[l];
        end
        snap_ok &= $onehot0(snap_writes) && ((reg_n != 5'd0) || (snap_writes == '0)) &&
                   (snap_reg == then_q[b]) && (snap[b].place == place(pos_q[b])) &&
                   (snap[b].map[0] == '0);
      end
  end
  always_comb if (started) h_exists: assert (int'(phys_n) < 32 + CAP);  // in a reset too
  always_comb if (started && rst_ni) begin
    if (dut.fill_q[4]) h_filled: assert (dut.fill_q == 5'd16);
    else h_filling: assert ((count == '0) && (give_q == '0) && !room && (open_q == '0) &&
                            (at_done_q == (int'(phys_n) < 32)) && (at_reg_q == 5'(phys_n)) &&
                            (at_slot_q == (PW-1)'(int'(phys_n) - 32)));
    h_inside: assert (count <= ptr_t'(CAP));
    h_place:  assert (place_ok);
    h_list:   assert (list_ok);
    h_free:   assert (free_ok);
    h_done:   assert (done_ok && (dut.done_q[reg_n] == done_q));
    h_map:    assert ((dut.map_q[reg_n] == now_q) && (dut.map_q[0] == '0));
    h_order:  assert (order_ok);
    h_snap:   assert (snap_ok);
  end
endmodule
`default_nettype wire
