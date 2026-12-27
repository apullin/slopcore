// slop_ooo_iq, the ALU queues of the planned out-of-order core: every
// instruction that goes in leaves once, started or removed by a flush; not
// before its operands are there; and in each queue the oldest one that has
// them goes first. The ALUs get what has started, and nothing else. And what
// the other queues hear is right: an operand that waits for what wait_o says is
// ready when its register is there, not earlier and not later.
//
// Watched are two instructions, any two of the same queue, and one operand,
// any one of any instruction: A, a younger B, and O. Whatever is shown for
// them holds for all, because the solver may choose them as it likes. A reads
// the registers regs[0] and regs[1], and O reads regs[0]; these are chosen
// during the first reset, so that they can be followed from then on.
//
// Assumptions, all on inputs, as rename and the load pipe keep them:
//   - at most one instruction for each queue, and only if it has a place free,
//     counted from places_o; branches only in lane 0
//   - a register is given out only when its last owner is done, once, and not
//     while A or O still waits to read it; nothing is announced for it in this
//     very cycle
//   - `pair` and the bank of an operand are right
//   - ALU instructions neither read nor write f registers; the third operand
//     is one; and x0 is never read or written
// Results may be announced at any time, and came_i may say anything: the
// queues believe them.
`default_nettype none
module fv_ooo_iq
  import slop_ooo_pkg::*;
#(
    parameter bit BETS = 1'b0
) (
    input wire                              clk_i,
    input wire                              rst_ni,
    input wire uop_t [NUM_LANES-1:0]        uop_i,
    input wire wake_t                       wake_i,
    input wire pause_t                      pause_i,
    input wire flush_t                      flush_i,
    input wire [NUM_LANES-1:0]              came_i,
    input wire [NUM_LANES-1:0]              pick_a_i,    // watch this one as A
    input wire [NUM_LANES-1:0]              pick_b_i,
    input wire [NUM_LANES-1:0][2:0]         pick_o_i,
    input wire [1:0][REG_W:0]               regs_i       // {fp, tag}
);
  typedef logic [NUM_LANES-1:0][ALUQ-1:0] spots_t;
  typedef logic [REG_W:0] name_t;                        // {fp, tag}

  logic        started = 1'b0;                           // the first reset is over
  name_t [1:0] regs;
  always_ff @(posedge clk_i) begin
    started <= started || !rst_ni;
    if (!started) regs <= regs_i;
  end
  always_comb m_regs: assume ((regs_i[0] != '0) && (regs_i[1] != '0));

  wait_t   [NUM_LANES-1:0][2:0] waits;
  places_t                      places;
  alu_go_t [NUM_LANES-1:0]      go;
  slop_ooo_iq #(.BETS(BETS)) dut (
      .clk_i, .rst_ni, .uop_i, .flush_i, .pause_i, .came_i, .wake_i, .wait_o(waits),
      .places_o(places), .go_o(go));

  // ---- What comes in ----
  logic [NUM_LANES-1:0] alu;                             // for one of these queues
  always_comb
    for (int l = 0; l < NUM_LANES; l++)
      alu[l] = uop_i[l].d.valid && (uop_i[l].d.unit inside {U_ALU, U_BRANCH});
  function automatic name_t name(input reg_t r);
    return {r.fp, r.tag};
  endfunction

  // ---- The book ----
  // The two registers, as of the start of this cycle.
  logic [1:0]  there_q;                                  // whoever starts now or later finds it
  logic [1:0]  now_q;                                    // who starts now, too, if all bets are won
  spots_t [1:0] owner_q;                                 // an instruction in this place will write it. 0: the load pipe
  // A and B
  logic        a_q, b_q;                                 // in the queue
  logic        a_was_q, b_was_q;                         // went in once
  spots_t      a_at_q, b_at_q;                           // their places
  logic [NUM_LANES-1:0] a_queue_q;
  logic [1:0]  a_used_q;                                 // A reads regs[s]
  alu_go_t     a_go_q;                                   // what has to come out
  logic        a_try_q, a_won_q;                         // started on a bet one cycle ago; two ago, and won
  logic        a_out_q;                                  // started in the last cycle
  logic        a_over_q;                                 // left or was removed, and nobody has its place yet
  logic        a_lost_q;                                 // has lost a bet
  // O, as another queue keeps it
  logic        o_q;
  wait_t       o_wait_q;
  logic        o_now_q;                                  // ready in this cycle if all bets are won
  // Instructions in each queue; and whether one started in the last cycle
  logic [NUM_LANES-1:0][$clog2(ALUQ+1)-1:0] count_q;
  logic [NUM_LANES-1:0]                     out_q;

  logic [NUM_LANES-1:0]      mark_a, mark_b;
  logic [NUM_LANES-1:0][2:0] mark_o;
  always_comb begin
    logic a_seen, b_seen, o_seen;
    a_seen = a_was_q;
    b_seen = b_was_q;
    o_seen = o_q;
    for (int l = 0; l < NUM_LANES; l++) begin
      mark_b[l] = alu[l] && pick_b_i[l] && a_was_q && a_q && !b_seen && a_queue_q[uop_i[l].lane[0]];
      b_seen |= mark_b[l];
      mark_a[l] = alu[l] && pick_a_i[l] && !a_seen;
      for (int s = 0; s < 2; s++)
        if (uop_i[l].src[s].used && (name(uop_i[l].src[s].from) != regs[s])) mark_a[l] = 1'b0;
      a_seen |= mark_a[l];
      for (int s = 0; s < 3; s++) begin
        mark_o[l][s] = uop_i[l].d.valid && uop_i[l].src[s].used && pick_o_i[l][s] && !o_seen &&
                       (name(uop_i[l].src[s].from) == regs[0]);
        o_seen |= mark_o[l][s];
      end
    end
  end

  // ---- Assumptions ----
  logic ok_room, ok_kind, ok_given, ok_source, ok_wake;
  logic  [NUM_LANES-1:0][1:0] writes;                    // lane l writes regs[k]
  logic  [NUM_LANES-1:0][1:0] pair;                      // a lane before l does
  bank_t [NUM_LANES-1:0][1:0] maker;                     // who makes regs[k] for the reader in lane l
  always_comb
    for (int l = 0; l < NUM_LANES; l++)
      for (int k = 0; k < 2; k++) begin
        writes[l][k] = uop_i[l].d.valid && uop_i[l].d.writes && (name(uop_i[l].dst) == regs[k]);
        pair[l][k] = 1'b0;
        maker[l][k] = BANK_W'(BANK_L);
        for (int q = 0; q < NUM_LANES; q++) if (owner_q[k][q] != '0) maker[l][k] = BANK_W'(q);
        for (int m = 0; m < l; m++)
          if (uop_i[m].d.valid && uop_i[m].d.writes && (name(uop_i[m].dst) == regs[k])) begin
            pair[l][k] = 1'b1;
            maker[l][k] = uop_i[m].dst.bank;
          end
      end
  always_comb begin
    logic [NUM_LANES-1:0] taken;
    ok_room = 1'b1;
    ok_kind = 1'b1;
    ok_given = 1'b1;
    ok_source = 1'b1;
    ok_wake = 1'b1;
    taken = '0;
    for (int l = 0; l < NUM_LANES; l++) begin
      if (uop_i[l].d.valid) begin
        if (alu[l]) begin
          ok_room &= (uop_i[l].lane < BANK_W'(NUM_LANES)) && !taken[uop_i[l].lane[0]] &&
                     (count_q[uop_i[l].lane[0]] < ALUQ);
          taken[uop_i[l].lane[0]] = 1'b1;
          ok_kind &= ((uop_i[l].d.unit != U_BRANCH) || (uop_i[l].lane == '0)) && !uop_i[l].dst.fp &&
                     !uop_i[l].src[0].from.fp && !uop_i[l].src[1].from.fp && !uop_i[l].src[2].used;
        end
        if (uop_i[l].d.writes)
          ok_kind &= (uop_i[l].dst.bank == (alu[l] ? uop_i[l].lane : BANK_W'(BANK_L))) &&
                     (name(uop_i[l].dst) != '0);
        if (uop_i[l].src[2].used) ok_kind &= uop_i[l].src[2].from.fp;
      end
      // Given out: the last owner is done, and nobody waits for it.
      for (int k = 0; k < 2; k++)
        if (writes[l][k]) begin
          ok_given &= there_q[k] && !(a_q && a_used_q[k]) && !((k == 0) && o_q);
          for (int m = 0; m < l; m++) ok_given &= !writes[m][k];
          for (int m = 0; m <= l; m++) begin
            ok_given &= !(mark_a[m] && uop_i[m].src[k].used);
            if (k == 0) ok_given &= mark_o[m] == '0;
          end
          ok_wake &= !(wake_i.sure && ({wake_i.sure_fp, wake_i.sure_tag} == regs[k])) &&
                     !(wake_i.bet && ({wake_i.bet_fp, wake_i.bet_tag} == regs[k]));
        end
      // The operands of A and O: who makes them.
      for (int s = 0; s < 3; s++)
        for (int k = 0; k < 2; k++)
          if ((mark_a[l] && (s == k) && uop_i[l].src[s].used) || (mark_o[l][s] && (k == 0)))
            ok_source &= (uop_i[l].src[s].pair == pair[l][k]) &&
                         ((!pair[l][k] && there_q[k]) || (uop_i[l].src[s].from.bank == maker[l][k]));
    end
    if (!flush_i.valid) begin
      m_room:   assume (ok_room);
      m_kind:   assume (ok_kind);
      m_given:  assume (ok_given);
      m_source: assume (ok_source);
      m_wake:   assume (ok_wake);
    end
  end

  // ---- The next page of the book ----
  // Where the one of lane l goes. The queue decides; it only has to be free.
  spots_t [NUM_LANES-1:0] at;
  always_comb begin
    at = '0;
    for (int l = 0; l < NUM_LANES; l++)
      for (int q = 0; q < NUM_LANES; q++)
        if (alu[l] && (uop_i[l].lane == BANK_W'(q))) at[l][q] = dut.fresh[q];
  end
  logic a_ready, a_safe, a_paused, a_start, a_gone;
  always_comb begin
    a_ready = a_q && !a_try_q && !a_won_q;
    a_safe = 1'b1;
    for (int s = 0; s < 2; s++) begin
      a_ready &= !a_used_q[s] || there_q[s] || now_q[s];
      a_safe &= !BETS || !a_used_q[s] || there_q[s];
    end
    a_paused = pause_i.alu && a_queue_q[NUM_LANES-1];
    a_start = a_q && ((places.started & a_at_q) != '0);
    a_gone = a_q && ((places.gone & a_at_q) != '0);
  end
  function automatic spots_t queue_of(input logic [NUM_LANES-1:0] queues);
    for (int q = 0; q < NUM_LANES; q++) queue_of[q] = {ALUQ{queues[q]}};
  endfunction
  always_ff @(posedge clk_i) begin
    if (!rst_ni || flush_i.valid) begin
      there_q <= '1;
      now_q <= '0;
      owner_q <= '0;
      a_q <= 1'b0;
      b_q <= 1'b0;
      a_try_q <= 1'b0;
      a_won_q <= 1'b0;
      a_out_q <= 1'b0;
      o_q <= 1'b0;
      count_q <= '0;
      out_q <= '0;
      if (!rst_ni) begin
        a_was_q <= 1'b0;
        b_was_q <= 1'b0;
        a_over_q <= 1'b0;
        a_lost_q <= 1'b0;
      end else if (a_q) begin
        a_over_q <= 1'b1;
      end
    end else begin
      for (int k = 0; k < 2; k++) begin
        now_q[k] <= 1'b0;
        if (!there_q[k]) begin
          if (owner_q[k] != '0) begin
            if ((places.gone & owner_q[k]) != '0) there_q[k] <= 1'b1;
            if ((places.gone & owner_q[k]) != '0) owner_q[k] <= '0;
            now_q[k] <= (places.started & owner_q[k]) != '0;
          end else begin
            if (wake_i.sure && ({wake_i.sure_fp, wake_i.sure_tag} == regs[k])) there_q[k] <= 1'b1;
            now_q[k] <= wake_i.bet && ({wake_i.bet_fp, wake_i.bet_tag} == regs[k]);
          end
        end
        for (int l = 0; l < NUM_LANES; l++)
          if (writes[l][k]) begin
            there_q[k] <= 1'b0;
            owner_q[k] <= at[l];
          end
      end
      a_try_q <= a_start && !a_safe;
      a_won_q <= a_try_q && ((came_i & a_queue_q) != '0);
      a_out_q <= a_start;
      a_lost_q <= a_lost_q || (a_try_q && ((came_i & a_queue_q) == '0));
      if (a_gone) a_q <= 1'b0;
      if (a_gone) a_over_q <= 1'b1;
      for (int l = 0; l < NUM_LANES; l++) if ((at[l] & a_at_q) != '0) a_over_q <= 1'b0;
      if ((places.gone & b_at_q) != '0) b_q <= 1'b0;
      for (int l = 0; l < NUM_LANES; l++) begin
        if (mark_a[l]) begin
          a_q <= 1'b1;
          a_was_q <= 1'b1;
          a_at_q <= at[l];
          for (int q = 0; q < NUM_LANES; q++) a_queue_q[q] <= uop_i[l].lane == BANK_W'(q);
          for (int s = 0; s < 2; s++) a_used_q[s] <= uop_i[l].src[s].used;
          a_go_q <= '{
              valid: 1'b1, rob: uop_i[l].rob, is_branch: uop_i[l].d.unit == U_BRANCH,
              is_jalr: uop_i[l].d.insn[2], op: uop_i[l].d.op,
              src: {uop_i[l].src[1].used ? uop_i[l].src[1].from : reg_t'{1'b0, uop_i[l].src[1].from.bank, tag_t'(0)},
                    uop_i[l].src[0].used ? uop_i[l].src[0].from : reg_t'{1'b0, uop_i[l].src[0].from.bank, tag_t'(0)}},
              dst: uop_i[l].d.writes ? uop_i[l].dst.tag : tag_t'(0), use_konst: uop_i[l].d.use_konst,
              konst: uop_i[l].d.konst, offset: uop_i[l].d.offset, target: uop_i[l].d.target,
              taken: uop_i[l].d.taken, branch: uop_i[l].d.branch};
        end
        if (mark_b[l]) begin
          b_q <= 1'b1;
          b_was_q <= 1'b1;
          b_at_q <= at[l];
        end
      end
      if (o_q) begin
        o_wait_q.place <= o_wait_q.place & ~places.gone;
        if (wake_i.sure && ({wake_i.sure_fp, wake_i.sure_tag} == regs[0])) o_wait_q.load <= 1'b0;
        o_now_q <= ((o_wait_q.place & ~(places.started | places.gone)) == '0) &&
                   (!o_wait_q.load || (wake_i.bet && ({wake_i.bet_fp, wake_i.bet_tag} == regs[0])) ||
                    (wake_i.sure && ({wake_i.sure_fp, wake_i.sure_tag} == regs[0])));
        if (there_q[0]) o_q <= 1'b0;                     // it has started, or could have
      end
      for (int l = 0; l < NUM_LANES; l++)
        for (int s = 0; s < 3; s++)
          if (mark_o[l][s]) begin
            o_q <= 1'b1;
            o_wait_q <= waits[l][s];
            o_now_q <= ((waits[l][s].place & ~places.started) == '0) &&
                       (!waits[l][s].load || (wake_i.bet && ({wake_i.bet_fp, wake_i.bet_tag} == regs[0])));
          end
      for (int q = 0; q < NUM_LANES; q++) begin
        logic in;
        in = 1'b0;
        for (int l = 0; l < NUM_LANES; l++) in |= alu[l] && (uop_i[l].lane == BANK_W'(q));
        count_q[q] <= count_q[q] + $bits(count_q[q])'(in) -
                      ($bits(count_q[q])'($countones(places.gone[q])));
        out_q[q] <= places.started[q] != '0;
      end
    end
  end

  // ---- What must hold ----
  // One label for each promise: Yosys does not take a label in a loop.
  logic one, only, same, branch, place, other;
  always_comb begin
    one = 1'b1;
    only = 1'b1;
    same = 1'b1;
    branch = 1'b1;
    place = 1'b1;
    for (int q = 0; q < NUM_LANES; q++) begin
      one &= $onehot0(places.started[q]);
      only &= go[q].valid == out_q[q];
      if (a_out_q && a_queue_q[q]) begin
        same &= go[q].valid && (go[q].rob == a_go_q.rob) && (go[q].op == a_go_q.op) &&
                (go[q].src == a_go_q.src) && (go[q].dst == a_go_q.dst) &&
                (go[q].use_konst == a_go_q.use_konst) && (go[q].konst == a_go_q.konst);
        if (q == 0) branch &= go[q] == a_go_q;
      end
    end
    // Nobody gets the place of A while A is in it.
    for (int l = 0; l < NUM_LANES; l++)
      if (alu[l] && !flush_i.valid) place &= $onehot(at[l]) && (!a_q || ((at[l] & a_at_q) == '0));
    other = (places.started & queue_of(a_queue_q)) != '0;
  end
  logic held;                                            // A has all it needs, and stays
  assign held = a_ready && !a_paused && !a_start;
  always_comb if (started && rst_ni) begin
    a_one:     assert (one);
    a_only:    assert (only);
    a_same:    assert (same);
    a_branch:  assert (branch);
    a_place:   assert (place);
    a_once:    assert (!a_over_q || (((places.started | places.gone) & a_at_q) == '0));
    a_not_yet: assert (!a_start || (a_ready && !a_paused));
    a_leaves:  assert (a_gone == ((a_start && a_safe) || a_won_q));
    // Only for an older one, so not for B.
    a_starts:  assert (!held || other);
    a_oldest:  assert (!held || !b_q || ((places.started & b_at_q) == '0));
    a_there:   assert (!o_q || ((o_wait_q == '0) == there_q[0]));
    a_now:     assert (!o_q || (o_now_q == (there_q[0] || now_q[0])));
  end

  // ---- How the queues keep it, for the induction ----
  // Not promises to the outside: they tie the inside of the queues to the
  // book. They are proven like the rest.
  spots_t                              trying, winning;  // BETS: g_bets.try_q and won_q
  spots_t [NUM_LANES-1:0][ALUQ-1:0][1:0] view;
  assign view = dut.view;
  if (BETS) begin : g_bets
    assign trying = dut.g_bets.try_q;
    assign winning = dut.g_bets.won_q;
  end else begin : g_no_bets
    assign trying = '0;
    assign winning = '0;
  end
  logic [NUM_LANES-1:0] ram_a, picked_a;                 // the RAM has what has to come out, and reads it
  for (genvar q = 0; q < NUM_LANES; q++) begin : g_ram
    always_comb begin
      alu_go_t got;
      got = '0;
      picked_a[q] = 1'b0;
      for (int i = 0; i < ALUQ; i++)
        if (a_at_q[q][i]) begin
          got = dut.g_go[q].ram[i];
          picked_a[q] = dut.g_go[q].valid && (dut.g_go[q].at_q == $clog2(ALUQ)'(i));
        end
      ram_a[q] = got == a_go_q;
    end
  end
  function automatic logic is_before(input int q, input int i, input int j);
    return (i < j) ? dut.before_q[q][i][j] : !dut.before_q[q][j][i];
  endfunction
  logic order, counts, a_entry, a_spot, b_spot, o_waits;
  logic [1:0] owners;
  logic [1:0] a_open, a_load;                            // A waits for regs[s]; for the load pipe
  always_comb begin
    for (int s = 0; s < 2; s++) begin
      a_open[s] = a_used_q[s] && !there_q[s];
      a_load[s] = a_open[s] && (owner_q[s] == '0);
    end
    order = 1'b1;
    counts = (((trying | winning) & ~dut.valid_q) == '0) && ((trying & winning) == '0);
    a_entry = $onehot(a_at_q) && ((a_at_q & ~dut.valid_q) == '0);
    a_spot = $onehot(a_queue_q);
    b_spot = $onehot(b_at_q) && ((b_at_q & ~dut.valid_q) == '0);
    for (int q = 0; q < NUM_LANES; q++) begin
      counts &= count_q[q] == $bits(count_q[q])'($countones(dut.valid_q[q]));
      a_spot &= a_queue_q[q] == (a_at_q[q] != '0);
      for (int i = 0; i < ALUQ; i++) begin
        // Of three in a queue: an order.
        for (int j = 0; j < ALUQ; j++)
          for (int k = 0; k < ALUQ; k++)
            if ((i != j) && (j != k) && (i != k) && dut.valid_q[q][i] && dut.valid_q[q][j] &&
                dut.valid_q[q][k] && is_before(q, i, j) && is_before(q, j, k))
              order &= is_before(q, i, k);
        if (a_at_q[q][i]) begin
          a_entry &= (dut.dst_q[q][i] == a_go_q.dst) && (trying[q][i] == a_try_q) && (winning[q][i] == a_won_q);
          for (int s = 0; s < 2; s++)
            a_entry &= (dut.src_q[q][i][s] == (a_used_q[s] ? regs[s][REG_W-1:0] : '0)) &&
                       !(a_used_q[s] && regs[s][REG_W]) &&
                       (dut.waits_q[q][i][s] == (a_open[s] ? owner_q[s] : '0)) &&
                       (view[q][i][s] == ((a_open[s] && !(BETS && now_q[s])) ? owner_q[s] : '0)) &&
                       (dut.load_q[q][i][s] == a_load[s]) &&
                       (dut.hold_q[q][i][s] == (a_load[s] && !now_q[s]));
          for (int j = 0; j < ALUQ; j++)
            if (b_at_q[q][j]) b_spot &= !a_q || ((i != j) && is_before(q, i, j));
        end
        if (b_at_q[q][i]) b_spot &= !a_q || a_queue_q[q];
      end
    end
    for (int k = 0; k < 2; k++) begin
      owners[k] = (dut.busy_q[regs[k]] == (!there_q[k] && (owner_q[k] == '0))) &&
                  ((owner_q[k] == '0) || (!there_q[k] && $onehot(owner_q[k]) && !regs[k][REG_W] &&
                                          ((owner_q[k] & ~dut.valid_q) == '0)));
      for (int q = 0; q < NUM_LANES; q++)
        for (int i = 0; i < ALUQ; i++)
          if (!regs[k][REG_W] && dut.valid_q[q][i])
            owners[k] &= owner_q[k][q][i] == (dut.dst_q[q][i] == regs[k][REG_W-1:0]);
    end
    o_waits = (o_wait_q.place == (there_q[0] ? '0 : owner_q[0])) &&
              (o_wait_q.load == (!there_q[0] && (owner_q[0] == '0)));
  end
  always_comb h_regs: assert (!started || ((regs[0] != '0) && (regs[1] != '0)));
  always_comb if (started && rst_ni) begin
    h_order:  assert (order);
    h_count:  assert (counts);
    h_valid:  assert (!a_was_q || a_go_q.valid);
    h_a:      assert (!a_q || (a_was_q && a_entry && a_spot));
    h_go:     assert ((!a_q && !a_out_q) || ((ram_a | ~a_queue_q) == '1));
    h_out:    assert (!a_out_q || (a_was_q && a_spot && ((picked_a | ~a_queue_q) == '1)));
    h_try:    assert ((!a_try_q || (a_q && a_out_q)) && (!a_won_q || a_q) && !(a_try_q && a_won_q));
    h_b:      assert (!b_q || (a_was_q && b_was_q && b_spot));
    h_owner0: assert (owners[0]);
    h_owner1: assert (owners[1]);
    h_o:      assert (!o_q || o_waits);
    h_over:   assert (!a_over_q || (!a_q && a_was_q && ((a_at_q & (dut.valid_q | winning | trying)) == '0)));
    c_chain:  cover (a_start && a_used_q[0] && now_q[0] && there_q[0]);
    c_late:   cover (a_q && !a_ready && ((places.started & b_at_q) != '0) && b_q);
    c_load:   cover (a_start && a_used_q[1] && !there_q[1] && now_q[1] && (owner_q[1] == '0));
    c_drop:   cover (a_q && flush_i.valid && (dut.load_q != '0));
    c_full:   cover ((&dut.valid_q[0]) && a_q && !a_ready);
    c_pair:   cover (mark_o[1][1] && uop_i[1].src[1].pair && alu[0] && !flush_i.valid && ok_source && ok_given);
    c_lost:   cover (a_gone && a_lost_q);
  end
endmodule
`default_nettype wire
