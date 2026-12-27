// Direction predictor (#180): guesses conditional branches from the
// directions of the branches before them. docs/CORE.md, "Direction
// predictor", explains it with an example.
//
// Two tables in block RAM are picked by 11 and by 64 directions of
// history (tagged tables with several history lengths: TAGE, Seznec and
// Michaud 2006). A block RAM answers a cycle later, and the tag compare
// takes another one, so the lookup starts early (ahead pipelining, Seznec
// and Fraboulet 2003). Branches are numbered as IF hands them to ID; block
// n is the code from branch n-1 to branch n. In the cycle after branch
// n-1, when the start of block n and all directions before it are known,
//   - the entries for branch n+2 are read, and
//   - those for branch n+1, read by block n-1, are compared with a tag.
// So the guess for a branch waits in known_ram, for both directions of the
// branch before it, long before IF gets there. Without an entry that
// knows the branch, one of 64 two-bit counters guesses.
//
// Guesses are hints: EX checks each one. A redirect (a wrong guess, a
// trap, xRET, FENCE.I, ...) takes the branch numbers and the history back
// to the instructions that stay, and one cycle later (replay_q) reads
// again the entries that the wrong path has pushed out.
`default_nettype none
module slop_bpred #(
    parameter int unsigned IW = 11      // 2**IW entries in each table
) (
    input  wire        clk_i,
    input  wire        rst_ni,
    // IF: the first instruction of this cycle, and the second one if that
    // is 2 or 4 bytes behind it. The guesses count if it is a branch.
    input  wire [15:1] pc_i,
    input  wire [1:0][6:1] pc2_i,
    input  wire        br_i,            // the first one is a branch
    output wire        taken_o,
    output wire [1:0]  taken2_o,
    input  wire        give_i,          // a branch goes to ID: the first one,
    input  wire        give2_i,         // the second one,
    input  wire        give2_taken_i,   // with this guess
    // EX: a branch leaves it.
    input  wire        done_i,
    input  wire        taken_i,
    input  wire        wrong_i,         // the guess was wrong
    // Fetch starts again somewhere else, because of EX or of a trap.
    input  wire        redirect_i,
    input  wire        trap_i,
    // MEM: its instruction moves on, so nothing before it can trap.
    input  wire        mem_go_i,
    input  wire [6:1]  mem_pc_i
);
  localparam int unsigned TW = 8;       // tag bits
  localparam int unsigned H0 = 11;      // history of table 0,
  localparam int unsigned H1 = 64;      // of table 1,
  localparam int unsigned H1T = 32;     // and as far as its tag covers

  typedef logic [2:0] num_t;            // number of a branch, modulo 8
  typedef struct packed {
    logic       after;                  // direction of the branch before
    logic [2:0] ctr;                    // signed: taken if >= 0
    logic       useful;                 // its last guess was right
  } entry_t;
  typedef struct packed {
    logic [TW-1:0] tag;                 // what the tag should be
    logic          match;               // and whether it was
    entry_t        e;
  } seen_t;

  // ------------------------------------------------------------
  // Branch numbers and directions
  // ------------------------------------------------------------
  // At most four branches are on their way (two in ID, EX, MEM), so with
  // the lookups ahead of them eight numbers are enough. In the cycle in which
  // an interrupt is taken it can be five: the branch whose place it took in ID
  // still counts. The trap throws all of them away, so nothing uses a lookup
  // for the fifth.
  num_t       next_q, ex_q, mem_q;      // next branch to leave IF, EX, MEM
  num_t       block_q;                  // next block to look up
  logic [1:0] wait_q;                   // blocks that wait for that
  logic [2:0] dirs_q;                   // last directions given, newest lowest
  logic       ex_dir_q;                 // direction of the last one out of EX
  logic       moved_q, replay_q;        // last cycle: branch or redirect / redirect
  logic       look;
  assign look = (wait_q != 2'd0) && !replay_q;

  // MEM and what comes after it: the branches that count.
  logic            mem_v_q, mem_taken_q, mem_wrong_q, retire;
  logic [H1:0]     old_q;               // their directions, newest lowest
  logic [IW-1:0]   old_fi_q;            // the last H1 of them, folded
  logic [TW-1:0]   old_ft_q;            // the last H1T of them, folded
  assign retire = mem_v_q && mem_go_i && !trap_i;

  num_t ex_keep;
  logic ex_dir;
  assign ex_keep = trap_i ? mem_q : ex_q;
  assign ex_dir = trap_i ? old_q[0] : done_i ? taken_i : ex_dir_q;
  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      next_q <= 3'd0;
      ex_q <= 3'd0;
      mem_q <= 3'd0;
      block_q <= 3'd1;
      wait_q <= 2'd0;
      dirs_q <= 3'd0;
      ex_dir_q <= 1'b0;
      moved_q <= 1'b0;
      replay_q <= 1'b0;
      mem_v_q <= 1'b0;
      mem_taken_q <= 1'b0;
      mem_wrong_q <= 1'b0;
    end else begin
      moved_q <= redirect_i || give_i || give2_i;
      replay_q <= redirect_i;
      ex_dir_q <= ex_dir;
      ex_q <= ex_keep + 3'(done_i && !trap_i);
      if (redirect_i) begin
        // After a wrong guess the block behind that branch starts now.
        next_q <= ex_keep + 3'(done_i && !trap_i);
        block_q <= ex_keep + 3'd1;
        wait_q <= {1'b0, done_i && !trap_i};
        dirs_q[0] <= ex_dir;
      end else begin
        next_q <= next_q + 3'(give_i) + 3'(give2_i);
        block_q <= block_q + 3'(look);
        wait_q <= wait_q - 2'(look) + 2'(give_i) + 2'(give2_i);
        if (give_i && give2_i) dirs_q <= {dirs_q[0], 1'b0, give2_taken_i};
        else if (give_i)       dirs_q <= {dirs_q[1:0], taken_o};
        else if (give2_i)      dirs_q <= {dirs_q[1:0], give2_taken_i};
      end
      if (trap_i) begin
        mem_v_q <= 1'b0;
      end else if (mem_go_i) begin
        mem_v_q <= done_i;
        mem_taken_q <= taken_i;
        mem_wrong_q <= wrong_i;
        if (mem_v_q) mem_q <= mem_q + 3'd1;
      end
    end
  end

  // ------------------------------------------------------------
  // The guess
  // ------------------------------------------------------------
  // By branch: {known, taken} if the branch before it was taken, and if not.
  (* ram_style = "distributed" *) logic [3:0] known_ram [8];
  // By address: two-bit counters.
  (* ram_style = "distributed" *) logic [1:0] fast_ram [64];
  logic [3:0] known1, known_d;
  logic [1:0] guess1, guess2;           // {known, taken}: next branch, the one after
  logic [1:0] fast_old;
  assign known1 = known_ram[next_q];
  assign guess1 = dirs_q[0] ? known1[3:2] : known1[1:0];
  assign guess2 = 2'(known_ram[next_q + 3'd1]);   // IF got there: the first was not taken
  // Looked up already? (Only the block before the branch matters.)
  logic have1, have2;
  assign have1 = !wait_q[1] && guess1[1];
  assign have2 = (wait_q == 2'd0) && guess2[1];
  logic       fast1;
  logic [1:0] fast2;
  assign fast1 = fast_ram[pc_i[6:1]][1];
  assign taken_o = have1 ? guess1[0] : fast1;
  for (genvar c = 0; c < 2; c++) begin : g_second
    assign fast2[c] = fast_ram[pc2_i[c]][1];
    assign taken2_o[c] = (br_i ? have2 : have1) ? (br_i ? guess2[0] : guess1[0]) : fast2[c];
  end
  assign fast_old = fast_ram[mem_pc_i];
  always_ff @(posedge clk_i) begin
    if (retire && mem_taken_q && (fast_old != 2'b11)) fast_ram[mem_pc_i] <= fast_old + 2'd1;
    if (retire && !mem_taken_q && (fast_old != 2'b00)) fast_ram[mem_pc_i] <= fast_old - 2'd1;
  end

  // ------------------------------------------------------------
  // Lookup, when block block_q starts
  // ------------------------------------------------------------
  // Its address: where IF went on after the last branch.
  /* verilator lint_off UNUSEDSIGNAL */
  logic [15:1] start_q, start;          // a small table leaves out some bits
  /* verilator lint_on UNUSEDSIGNAL */
  assign start = moved_q ? pc_i : start_q;
  // History up to the block before it, and with the branch in between. All
  // 11 directions for table 0; table 1 keeps folds (exclusive-or of groups),
  // where a new direction comes in at bit 0 and the oldest one goes out.
  logic            dir;
  logic [H0-1:0]   h0;
  logic [H0-2:0]   h0_q;
  logic [IW-1:0]   fi_q, fi;
  logic [TW-1:0]   ft_q, ft;
  assign dir = dirs_q[wait_q - 2'd1];
  assign h0 = {h0_q, dir};
  // The oldest ones have retired; how long ago depends on how many
  // branches are on their way.
  num_t       ahead;
  logic [7:0] out_i, out_t;
  assign ahead = block_q - mem_q;       // 0 to 4, or 5 as a trap is taken
  for (genvar k = 0; k < 8; k++) begin : g_out
    assign out_i[k] = (k <= 4) && old_q[H1 - (k % 5)];
    assign out_t[k] = (k <= 4) && old_q[H1T - (k % 5)];
  end
  function automatic logic [IW-1:0] step_i(logic [IW-1:0] f, logic in, logic out);
    step_i = {f[IW-2:0], f[IW-1]};
    step_i[0] ^= in;
    step_i[H1 % IW] ^= out;
  endfunction
  function automatic logic [TW-1:0] step_t(logic [TW-1:0] f, logic in, logic out);
    step_t = {f[TW-2:0], f[TW-1]};
    step_t[0] ^= in;
    step_t[H1T % TW] ^= out;
  endfunction
  assign fi = step_i(fi_q, dir, out_i[ahead]);
  assign ft = step_t(ft_q, dir, out_t[ahead]);
  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      start_q <= 15'd0;
      h0_q <= '0;
      fi_q <= '0;
      ft_q <= '0;
      old_q <= '0;
      old_fi_q <= '0;
      old_ft_q <= '0;
    end else begin
      if (moved_q) start_q <= pc_i;
      if (replay_q) begin
        h0_q <= old_q[H0-2:0];
        fi_q <= old_fi_q;
        ft_q <= old_ft_q;
      end else if (look) begin
        h0_q <= h0[H0-2:0];
        fi_q <= fi;
        ft_q <= ft;
      end
      if (retire) begin
        old_q <= {old_q[H1-1:0], mem_taken_q};
        old_fi_q <= step_i(old_fi_q, mem_taken_q, old_q[H1-1]);
        old_ft_q <= step_t(old_ft_q, mem_taken_q, old_q[H1T-1]);
      end
    end
  end

  logic [1:0][IW-1:0] index;
  logic [1:0][TW-1:0] tag;
  always_comb begin
    index = {fi, {IW{1'b0}}};
    tag = {ft, {TW{1'b0}}};
    for (int i = 0; i < int'(H0); i++) begin
      index[0][i % IW] ^= h0[i];
      tag[0][i % TW] ^= h0[i];
    end
    for (int t = 0; t < 2; t++) begin
      index[t] ^= start[IW:1];
      tag[t] ^= start[TW:1] ^ {start[15:12], 4'd0};
    end
  end

  // By branch: the entries read for it, and what they said.
  (* ram_style = "distributed" *) logic [1:0][IW-1:0] index_ram [8];
  (* ram_style = "distributed" *) seen_t [1:0]        seen_ram [8];
  num_t               index_no;
  logic [1:0][IW-1:0] index_rd, raddr;
  seen_t [1:0]        seen;
  logic [1:0]         sure;
  assign index_rd = index_ram[index_no];
  assign raddr = replay_q ? index_rd : index;
  always_comb begin
    known_d = 4'd0;
    for (int t = 0; t < 2; t++) begin
      // A counter in the middle does not know yet.
      sure[t] = seen[t].match && (seen[t].e.ctr != 3'b000) && (seen[t].e.ctr != 3'b111);
      if (sure[t]) known_d[2 * seen[t].e.after +: 2] = {1'b1, !seen[t].e.ctr[2]};
    end
  end
  always_ff @(posedge clk_i) begin
    if (look) begin
      index_ram[block_q + 3'd2] <= raddr;
      seen_ram[block_q + 3'd1] <= seen;
      known_ram[block_q + 3'd1] <= known_d;
    end
  end

  // ------------------------------------------------------------
  // Training, in the cycle after the branch left MEM
  // ------------------------------------------------------------
  // The entry with the longest history that knows the branch learns. After a
  // wrong guess, a table with a longer one gets a new entry, in place of one
  // that was not useful the last time. If there is none, all of them lose
  // their protection. A replay needs index_ram first; if the next branch
  // leaves MEM in that cycle, this one is not learned (it hardly matters).
  logic        train_q, train_taken_q, train_wrong_q, train_after_q, train;
  num_t        train_no_q;
  seen_t [1:0] was;
  logic [1:0]  knows, hit, we, we_tag;
  assign train = train_q && !replay_q;
  assign index_no = replay_q ? block_q + 3'd1 : train_no_q;
  assign was = seen_ram[train_no_q];
  assign knows[0] = was[0].match && (was[0].e.after == train_after_q);
  assign knows[1] = was[1].match && (was[1].e.after == train_after_q);
  assign hit = {knows[1], knows[0] && !knows[1]};
  logic grow0, grow1;                   // a new entry, or lost protection
  assign grow0 = train_wrong_q && (hit == 2'b00) && (!was[0].e.useful || was[1].e.useful);
  assign grow1 = train_wrong_q && !hit[1] && (hit[0] || was[0].e.useful);
  assign we = {2{train}} & (hit | {grow1, grow0});
  assign we_tag = {2{train}} & {grow1 && !was[1].e.useful, grow0 && !was[0].e.useful};
  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      train_q <= 1'b0;
      train_no_q <= 3'd0;
      train_taken_q <= 1'b0;
      train_wrong_q <= 1'b0;
      train_after_q <= 1'b0;
    end else begin
      train_q <= retire || (train_q && replay_q);
      if (retire) begin
        train_no_q <= mem_q;
        train_taken_q <= mem_taken_q;
        train_wrong_q <= mem_wrong_q;
        train_after_q <= old_q[0];
      end
    end
  end

  for (genvar t = 0; t < 2; t++) begin : g_table
    // A block RAM has no reset, and a reset may even damage it (#233). That
    // does no harm: whatever an entry holds, it is only a hint.
    (* ram_style = "block" *) logic [TW-1:0] tag_ram [2**IW];
    (* ram_style = "block" *) entry_t        entry_ram [2**IW];
`ifndef SLOP_RANDOM_TABLES
    initial begin
      for (int i = 0; i < 2**IW; i++) begin
        tag_ram[i] = '0;
        entry_ram[i] = '0;
      end
    end
`endif
    logic [TW-1:0] tag_q;
    entry_t        entry_q, entry_d;
    assign seen[t] = '{tag: tag[t], match: tag_q == tag[t], e: entry_q};
    always_comb begin
      entry_d = was[t].e;
      if (hit[t]) begin
        if (train_taken_q && (was[t].e.ctr != 3'b011)) entry_d.ctr = was[t].e.ctr + 3'd1;
        if (!train_taken_q && (was[t].e.ctr != 3'b100)) entry_d.ctr = was[t].e.ctr - 3'd1;
        entry_d.useful = (was[t].e.ctr[2] != train_taken_q);
      end else if (was[t].e.useful) begin
        entry_d.useful = 1'b0;
      end else begin
        entry_d = '{after: train_after_q, ctr: {3{!train_taken_q}}, useful: 1'b0};
      end
    end
    always_ff @(posedge clk_i) begin
      if (we_tag[t]) tag_ram[index_rd[t]] <= was[t].tag;
      if (we[t]) entry_ram[index_rd[t]] <= entry_d;
      if (look || replay_q) begin
        tag_q <= tag_ram[raddr[t]];
        entry_q <= entry_ram[raddr[t]];
      end
    end
  end
`ifndef SLOP_RANDOM_TABLES   // core-xinit
  initial begin
    for (int i = 0; i < 8; i++) begin
      known_ram[i] = '0;
      seen_ram[i] = '0;
      index_ram[i] = '0;
    end
    for (int i = 0; i < 64; i++) fast_ram[i] = 2'b01;
  end
`endif

`ifndef SYNTHESIS
  // A wrong history shows in no result, only in more wrong guesses. So
  // every simulation checks it against the directions themselves.
  logic         chk_live_q;
  logic [127:0] chk_q, chk_hist;        // directions given, newest lowest
  num_t         chk_open, chk_done;
  logic [IW-1:0] chk_fi;
  logic [TW-1:0] chk_ft;
  assign chk_open = next_q - block_q;
  assign chk_done = block_q + 3'(look) - ex_keep - 3'd1;
  assign chk_hist = chk_q >> chk_open;
  always_comb begin
    chk_fi = '0;
    chk_ft = '0;
    for (int i = 0; i < int'(H1); i++) chk_fi[i % IW] ^= chk_hist[i];
    for (int i = 0; i < int'(H1T); i++) chk_ft[i % TW] ^= chk_hist[i];
  end
  initial chk_live_q = 1'b0;
  always @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      chk_live_q <= 1'b1;
      chk_q <= '0;
    end else if (chk_live_q) begin
      if (redirect_i) begin
        chk_q <= chk_q >> num_t'(next_q - ex_keep - 3'(done_i && !trap_i));
        if (done_i && !trap_i) chk_q[0] <= taken_i;
      end else if (give_i && give2_i) begin
        chk_q <= {chk_q[125:0], taken_o, give2_taken_i};
      end else if (give_i || give2_i) begin
        chk_q <= {chk_q[126:0], give_i ? taken_o : give2_taken_i};
      end
      if (look && (ahead != 3'd5) && ({h0, fi, ft} != {chk_hist[H0-1:0], chk_fi, chk_ft}))
        $error("slop_bpred: wrong history");
      if (retire && (mem_taken_q != chk_q[7'(num_t'(next_q - mem_q - 3'd1))]))
        $error("slop_bpred: a branch retired with another direction");
      if ((mem_go_i && (num_t'(next_q - mem_q) > (trap_i ? 3'd5 : 3'd4))) ||
          (3'(wait_q) + 3'(give_i) + 3'(give2_i) - 3'(look) > 3'd3))
        $error("slop_bpred: too many branches on their way");
      if (redirect_i && (chk_done > (trap_i ? 3'd5 : 3'd4)))
        $error("slop_bpred: a block was not looked up");
      if (trap_i && !redirect_i)
        $error("slop_bpred: a trap without a redirect");
      if (give_i && give2_i && taken_o)
        $error("slop_bpred: a branch behind a taken one");
    end
  end
`endif
endmodule
`default_nettype wire
