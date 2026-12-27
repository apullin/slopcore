// Register renaming of the planned out-of-order core (#187, #189): gives
// every result its own physical register, for a whole group per cycle,
// and goes back to the state of any branch in one cycle.
//
//   map       which physical register holds x1 to x31 now, in flip-flops.
//             Register 0 is x0 and never given out
//   free list the numbers nobody uses: a ring in LUT RAM, one bank per
//             lane of 16 each. As many as there can be free ones, so it
//             never overflows, and going back is only moving a pointer
//   snapshots in LUT RAM too, because one is written and read as a whole:
//             the map before the group of the branch, and what this group
//             wrote up to the branch. Two banks, for two branches per group
//   committed the map as the finished instructions left it, for traps.
//             It also says which register a finishing instruction frees
//
//   in_*      a group, lane 0 first in the program, at most two branches.
//             Only when room_o is set. Ignored in the cycle of a flush or trap
//   out_*     the same group one cycle later
//   resolve_i branches that were guessed right: their snapshots are free
//   flush_i   the branch that was guessed wrong: back to just after it
//   trap_i    back to the last finished instruction (no com_* in this cycle)
//   com_*     instructions that finish and write a register, in order
//
// Branches have one bit each everywhere, x0 as destination means none.
`default_nettype none
module slop_ooo_rename #(
    parameter int LANES    = 2,
    parameter int TAG_W    = 6,    // of 32 + 16 * LANES physical registers
    parameter int BRANCHES = 8     // even
) (
    input  wire                                clk_i,
    input  wire                                rst_ni,
    input  wire  [LANES-1:0]                   in_valid_i,
    input  wire  [LANES-1:0]                   in_branch_i,
    input  wire  [LANES-1:0][1:0][4:0]         in_src_i,
    input  wire  [LANES-1:0][4:0]              in_dst_i,
    output logic                               room_o,
    output logic [LANES-1:0]                   out_valid_o,
    output logic [LANES-1:0][1:0][TAG_W-1:0]   out_src_o,
    output logic [LANES-1:0][TAG_W-1:0]        out_dst_o,
    output logic [LANES-1:0][BRANCHES-1:0]     out_mask_o,    // older open branches
    output logic [LANES-1:0][BRANCHES-1:0]     out_branch_o,  // its own bit
    input  wire  [BRANCHES-1:0]                resolve_i,
    input  wire  [BRANCHES-1:0]                flush_i,
    input  wire                                trap_i,
    input  wire  [LANES-1:0]                   com_valid_i,
    input  wire  [LANES-1:0][4:0]              com_dst_i,
    input  wire  [LANES-1:0][TAG_W-1:0]        com_new_i
);
  localparam int BW = (LANES > 2) ? 2 : 1;
  localparam int HALF = BRANCHES / 2;
  localparam int HW = $clog2(HALF);

  // A place in the ring: the bank that is next, and a row for each bank
  // with one bit more than the 16 rows need, to tell full from empty.
  typedef struct packed {
    logic [LANES-1:0][4:0] row;
    logic [BW-1:0]         bank;
  } place_t;
  typedef logic [31:0][TAG_W-1:0] map_t;   // [0] is always 0
  typedef struct packed {
    logic [LANES-1:0]            writes;    // never two to the same register
    logic [LANES-1:0][4:0]       dst;
    logic [LANES-1:0][TAG_W-1:0] to;
  } group_t;
  typedef struct packed {
    map_t   map;
    group_t group;
    place_t place;
  } snapshot_t;

  // Of the first n lanes, those whose result no later one replaces.
  function automatic logic [LANES-1:0] last(input logic [LANES-1:0] writes,
                                            input logic [LANES-1:0][4:0] dst, input int n);
    for (int l = 0; l < LANES; l++) begin
      last[l] = writes[l] && (l < n);
      for (int m = l + 1; m < n; m++) if (writes[m] && (dst[m] == dst[l])) last[l] = 1'b0;
    end
  endfunction
  // The place after n more numbers, n one-hot.
  function automatic place_t advance(input place_t p, input logic [LANES:0] n);
    advance = p;
    for (int h = 0; h < LANES; h++)
      for (int k = 1; k <= LANES; k++)
        if ((p.bank == BW'(h)) && n[k]) begin
          advance.bank = BW'((h + k) % LANES);
          for (int j = 0; j < k; j++) advance.row[(h+j)%LANES] = plus1(p.row[(h+j)%LANES]);
        end
  endfunction
  // Not "+": Yosys would take a carry chain for it.
  function automatic logic [4:0] plus1(input logic [4:0] r);
    return r ^ {&r[3:0], &r[2:0], &r[1:0], r[0], 1'b1};
  endfunction
  // How many are set below bit l, one-hot.
  function automatic logic [LANES:0] ones(input logic [LANES-1:0] v, input int l);
    ones = (LANES+1)'(1);
    for (int i = 0; i < l; i++) if (v[i]) ones = ones << 1;
  endfunction
  // Bank of the k-th next number, k one-hot.
  function automatic logic [BW-1:0] bank_of(input logic [BW-1:0] bank, input logic [LANES:0] k);
    bank_of = '0;
    for (int h = 0; h < LANES; h++)
      for (int j = 0; j < LANES; j++)
        if ((bank == BW'(h)) && k[j]) bank_of |= BW'((h + j) % LANES);
  endfunction

  map_t                 map_q, map_d, done_q;    // now, committed
  place_t               take_q, give_q;          // next number to give out, to take back
  logic [BRANCHES-1:0]  open_q;                  // branches in flight
  logic [BRANCHES-1:0][BRANCHES-1:0] older_q;    // [b]: the open ones older than b
  logic                 odd_first_q;             // changes every cycle, to use both halves
  logic [4:0]           fill_q;                  // after reset: fills the free list

  // ---- New registers ----
  logic [LANES-1:0][TAG_W-1:0] next;             // of each bank
  logic [LANES-1:0]            com_en;           // what goes back into each bank
  logic [LANES-1:0][TAG_W-1:0] com_free;
  logic [LANES-1:0]            writes;           // lanes that need a new register
  logic [LANES-1:0][TAG_W-1:0] to;
  for (genvar b = 0; b < LANES; b++) begin : g_free
    (* ram_style = "distributed" *) logic [TAG_W-1:0] ram_q [0:15];
    logic [3:0]       waddr;
    logic [TAG_W-1:0] wdata;
    assign waddr = fill_q[4] ? give_q.row[b][3:0] : fill_q[3:0];
    assign wdata = fill_q[4] ? com_free[b] : TAG_W'(32 + b + LANES * int'(fill_q[3:0]));
    always_ff @(posedge clk_i) if (com_en[b] || !fill_q[4]) ram_q[waddr] <= wdata;
    assign next[b] = ram_q[take_q.row[b][3:0]];
  end
  always_comb
    for (int l = 0; l < LANES; l++) begin
      writes[l] = in_valid_i[l] && (in_dst_i[l] != 5'd0);
      to[l]     = next[bank_of(take_q.bank, ones(writes, l))];
    end

  // ---- Sources: from the map or from an earlier lane ----
  logic [LANES-1:0][1:0][TAG_W-1:0] src;
  always_comb
    for (int l = 0; l < LANES; l++)
      for (int s = 0; s < 2; s++) begin
        src[l][s] = map_q[in_src_i[l][s]];
        for (int m = 0; m < l; m++)
          if (writes[m] && (in_dst_i[m] == in_src_i[l][s])) src[l][s] = to[m];
      end

  // ---- Branches: the first one of a group gets a bit of one half (even
  // or odd), the second one of the other half ----
  logic [1:0][BRANCHES-1:0]       pick;          // lowest free bit of each half
  logic [LANES-1:0][BRANCHES-1:0] own, mask;
  logic [1:0][LANES-1:0]          whose;         // lane that takes a bit of this half
  logic [BRANCHES-1:0]            open_d;
  always_comb begin
    pick = '0;
    for (int i = BRANCHES - 1; i >= 0; i--)
      if (!open_q[i]) begin
        pick[i%2] = '0;
        pick[i%2][i] = 1'b1;
      end
    own = '0;
    whose = '0;
    for (int l = 0; l < LANES; l++) begin
      logic second, half;
      second = 1'b0;
      mask[l] = open_q & ~resolve_i;
      for (int m = 0; m < l; m++) begin
        second |= in_valid_i[m] && in_branch_i[m];
        mask[l] |= own[m];
      end
      half = second ^ odd_first_q;
      if (in_valid_i[l] && in_branch_i[l]) begin
        own[l] = pick[half];
        whose[half][l] = 1'b1;
      end
    end
    open_d = open_q;
    for (int l = 0; l < LANES; l++) open_d |= own[l];
  end

  // ---- Snapshots ----
  snapshot_t [1:0] old;
  snapshot_t       back;
  for (genvar h = 0; h < 2; h++) begin : g_snapshot
    (* ram_style = "distributed" *) logic [$bits(snapshot_t)-1:0] ram_q [0:HALF-1];
    snapshot_t     snap;
    logic [HW-1:0] waddr, raddr;
    always_comb begin
      snap.map = map_q;
      snap.group = '{writes: '0, dst: in_dst_i, to: to};
      snap.place = take_q;
      for (int l = 0; l < LANES; l++)
        if (whose[h][l]) begin
          snap.group.writes = last(writes, in_dst_i, l + 1);
          snap.place = advance(take_q, ones(writes, l + 1));
        end
      waddr = '0;
      raddr = '0;
      for (int i = 0; i < HALF; i++) begin
        if (pick[h][2*i+h]) waddr |= HW'(i);
        if (flush_i[2*i+h]) raddr |= HW'(i);
      end
    end
    // Not only for branches: the bit is free, so nobody misses the old one.
    always_ff @(posedge clk_i) if (pick[h] != '0) ram_q[waddr] <= snap;
    assign old[h] = ram_q[raddr];
  end
  always_comb begin
    back = old[0];
    for (int i = 1; i < BRANCHES; i += 2) if (flush_i[i]) back = old[1];
  end

  // ---- Next map ----
  always_comb begin
    group_t g;
    g = (flush_i != '0) ? back.group
                        : '{writes: last(writes, in_dst_i, LANES), dst: in_dst_i, to: to};
    map_d = trap_i ? done_q : (flush_i != '0) ? back.map : map_q;
    for (int r = 1; r < 32; r++) begin
      logic             written;
      logic [TAG_W-1:0] by;
      written = 1'b0;
      by = '0;
      for (int l = 0; l < LANES; l++)
        if (g.writes[l] && (g.dst[l] == 5'(r)) && !trap_i) begin
          written = 1'b1;
          by |= g.to[l];
        end
      if (written) map_d[r] = by;
    end
    map_d[0] = '0;
  end

  // ---- Finished instructions: the register they replace is free ----
  logic [LANES-1:0]            frees;
  logic [LANES-1:0][TAG_W-1:0] replaced;
  always_comb begin
    com_en = '0;
    com_free = '0;
    for (int l = 0; l < LANES; l++) begin
      logic [BW-1:0] b;
      frees[l] = com_valid_i[l] && (com_dst_i[l] != 5'd0);
      replaced[l] = done_q[com_dst_i[l]];
      for (int m = 0; m < l; m++)
        if (frees[m] && (com_dst_i[m] == com_dst_i[l])) replaced[l] = com_new_i[m];
      b = bank_of(give_q.bank, ones(frees, l));
      if (frees[l]) begin
        com_en[b] = 1'b1;
        com_free[b] = replaced[l];
      end
    end
  end

  // ---- State ----
  place_t take_d, trap_place;
  logic   room_d;
  always_comb begin
    take_d = advance(take_q, ones(writes, LANES));
    // Room: each bank and each half of the branch bits has one left. What
    // is given back in this cycle counts one cycle later. After a flush no
    // group comes for some cycles, so the first of them may say no.
    room_d = fill_q[4] && (flush_i == '0) && !trap_i;
    for (int b = 0; b < LANES; b++) room_d &= |(take_d.row[b] ^ give_q.row[b]);
    for (int h = 0; h < 2; h++) begin
      logic left;
      left = 1'b0;
      for (int i = h; i < BRANCHES; i += 2) left |= !open_d[i];
      room_d &= left;
    end
    trap_place = give_q;
    for (int b = 0; b < LANES; b++) trap_place.row[b][4] = !give_q.row[b][4];
  end

  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      for (int r = 0; r < 32; r++) begin
        map_q[r]  <= TAG_W'(r);
        done_q[r] <= TAG_W'(r);
      end
      take_q      <= '0;
      give_q.bank <= '0;
      for (int b = 0; b < LANES; b++) give_q.row[b] <= 5'd16;
      open_q      <= '0;
      odd_first_q <= 1'b0;
      fill_q      <= '0;
      room_o      <= 1'b0;
      out_valid_o <= '0;
    end else begin
      map_q  <= map_d;
      take_q <= trap_i ? trap_place : (flush_i != '0) ? back.place : take_d;
      for (int l = 0; l < LANES; l++) if (frees[l]) done_q[com_dst_i[l]] <= com_new_i[l];
      give_q <= advance(give_q, ones(frees, LANES));
      open_q <= open_d & ~resolve_i;
      for (int i = 0; i < BRANCHES; i++) if (flush_i[i]) open_q <= older_q[i] & ~resolve_i;
      if (trap_i) open_q <= '0;
      odd_first_q <= !odd_first_q;
      if (!fill_q[4]) fill_q <= plus1(fill_q);
      room_o <= room_d;
      out_valid_o <= in_valid_i & {LANES{(flush_i == '0) && !trap_i}};
    end
  end
  always_ff @(posedge clk_i) begin
    out_src_o    <= src;
    out_mask_o   <= mask;
    out_branch_o <= own;
    for (int l = 0; l < LANES; l++) out_dst_o[l] <= to[l] & {TAG_W{writes[l]}};
    for (int b = 0; b < BRANCHES; b++) begin
      older_q[b] <= older_q[b] & ~resolve_i;
      for (int l = 0; l < LANES; l++) if (own[l][b]) older_q[b] <= mask[l];
    end
  end
endmodule
`default_nettype wire
