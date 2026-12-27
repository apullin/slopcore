// Store queue of the planned out-of-order core (#187, #191): compares a
// load with all waiting stores in one cycle and gives it their data.
//
// For every byte the load needs, the youngest older store that writes it
// is found on its own, so bytes of several stores are put together
// without extra cost. The answer:
//
//   forward  all bytes are in the queue: here they are
//   cache    no older store writes any of them
//   wait     otherwise: some older store has no address yet, one that
//            overlaps has no data yet, or only some of the bytes are here.
//            Ask again later
//
// The queue is a ring. A place in it is an index and a lap bit that
// changes with every round. A load carries the place that was next when
// it was renamed: the stores before that are older.
//
//   add_i     so many stores enter, in order (one-hot, bit 0 for none).
//             Only when room_o is set. Ignored in the cycle of a flush
//   sta_*     the address of a store is known: bytes of one 8-byte word
//   std_*     its data is known, in the byte lanes of that word
//   pop_i     the oldest one has been written to the cache
//   flush_i   the stores from place flush_at_i on are dropped
//   ld_*      a load asks: ld_* of one cycle later is the answer
`default_nettype none
module slop_ooo_sq #(
    parameter int LANES   = 2,    // stores that can enter per cycle
    parameter int ENTRIES = 8,
    parameter int PORTS   = 1,    // loads, addresses and data per cycle
    parameter int ADDR_W  = 53    // physical address without the byte
) (
    input  wire                                    clk_i,
    input  wire                                    rst_ni,
    input  wire  [LANES:0]                         add_i,
    output logic                                   room_o,
    output logic [$clog2(ENTRIES):0]               next_o,     // place of the next store
    input  wire  [PORTS-1:0]                       sta_valid_i,
    input  wire  [PORTS-1:0][$clog2(ENTRIES)-1:0]  sta_at_i,
    input  wire  [PORTS-1:0][ADDR_W-1:0]           sta_addr_i,
    input  wire  [PORTS-1:0][7:0]                  sta_mask_i,
    input  wire  [PORTS-1:0]                       std_valid_i,
    input  wire  [PORTS-1:0][$clog2(ENTRIES)-1:0]  std_at_i,
    input  wire  [PORTS-1:0][63:0]                 std_data_i,
    input  wire                                    pop_i,
    input  wire                                    flush_i,
    input  wire  [$clog2(ENTRIES):0]               flush_at_i,
    input  wire  [PORTS-1:0]                       ld_valid_i,
    input  wire  [PORTS-1:0][$clog2(ENTRIES):0]    ld_at_i,
    input  wire  [PORTS-1:0][ADDR_W-1:0]           ld_addr_i,
    input  wire  [PORTS-1:0][7:0]                  ld_mask_i,
    output logic [PORTS-1:0]                       ld_forward_o,
    output logic [PORTS-1:0]                       ld_cache_o,
    output logic [PORTS-1:0]                       ld_wait_o,
    output logic [PORTS-1:0][63:0]                 ld_data_o
);
  localparam int N = ENTRIES;
  localparam int IW = $clog2(N);

  logic [N-1:0]             valid_q, lap_q;
  logic [N-1:0]             known_q, has_q;     // address, data
  logic [N-1:0][ADDR_W-1:0] addr_q;
  logic [N-1:0][7:0]        mask_q;
  logic [N-1:0][63:0]       data_q;
  logic [N-1:0]             head_q;             // the oldest, one-hot
  logic [N-1:0]             tail_q;             // the next one, one-hot
  logic                     tail_lap_q;

  // Entry i was filled before the place p. Entries of the lap of p are if
  // their index is smaller, those of the lap before if it is not.
  function automatic logic is_before(input logic [IW-1:0] i, input logic lap,
                                     input logic [IW:0] p);
    return (lap == p[IW]) ? (i < p[IW-1:0]) : (i >= p[IW-1:0]);
  endfunction

  // ---- Loads ----
  // Of two waiting stores the one with the higher index is younger, if
  // both are of the same lap.
  logic [N-1:0][N-1:0] younger;   // [i][k]: k is younger than i
  always_comb
    for (int i = 0; i < N; i++)
      for (int k = 0; k < N; k++) younger[i][k] = (k != i) && ((k > i) == (lap_q[i] == lap_q[k]));

  for (genvar p = 0; p < PORTS; p++) begin : g_load
    logic [N-1:0]      older, match;
    logic [7:0][N-1:0] hit, take;
    logic [63:0]       data;
    logic              ok, all, none;
    always_comb begin
      ok = 1'b1;
      for (int i = 0; i < N; i++) begin
        older[i] = valid_q[i] && is_before(IW'(i), lap_q[i], ld_at_i[p]);
        match[i] = !(|(addr_q[i] ^ ld_addr_i[p]));
        ok &= !(older[i] && !known_q[i]);
      end
      all = 1'b1;
      none = 1'b1;
      data = '0;
      for (int b = 0; b < 8; b++) begin
        for (int i = 0; i < N; i++) begin
          hit[b][i] = older[i] && match[i] && mask_q[i][b] && ld_mask_i[p][b];
          // Also if a younger store has the byte: rare, and one level less.
          ok &= !(hit[b][i] && !has_q[i]);
        end
        for (int i = 0; i < N; i++) begin
          take[b][i] = hit[b][i] && !(|(hit[b] & younger[i]));
          data[8*b+:8] |= data_q[i][8*b+:8] & {8{take[b][i]}};
        end
        all &= |hit[b] || !ld_mask_i[p][b];
        none &= !(|hit[b]);
      end
    end
    always_ff @(posedge clk_i or negedge rst_ni)
      if (!rst_ni) begin
        ld_forward_o[p] <= 1'b0;
        ld_cache_o[p]   <= 1'b0;
        ld_wait_o[p]    <= 1'b0;
      end else begin
        ld_forward_o[p] <= ld_valid_i[p] && ok && all && !none;
        ld_cache_o[p]   <= ld_valid_i[p] && ok && none;
        ld_wait_o[p]    <= ld_valid_i[p] && !(ok && (all || none));
      end
    always_ff @(posedge clk_i) ld_data_o[p] <= data;
  end

  // ---- The ring ----
  logic [N-1:0] fresh, fresh_lap, tail_d, valid_d;
  logic         lap_d;
  always_comb begin
    fresh = '0;
    fresh_lap = {N{tail_lap_q}};
    tail_d = '0;
    lap_d = tail_lap_q;
    for (int i = 0; i < N; i++) begin
      // Place i is the next one if the next one was n places before it and n come in.
      for (int n = 0; n <= LANES; n++) begin
        tail_d[i] |= add_i[n] && tail_q[(i+N-n)%N];
        lap_d ^= add_i[n] && tail_q[i] && (i + n >= N);
      end
      // It is filled if the next one was k places before it and more than k come in.
      for (int k = 0; k < LANES; k++) begin
        fresh[i] |= |(add_i >> (k + 1)) && tail_q[(i+N-k)%N];
        fresh_lap[i] ^= tail_q[(i+N-k)%N] && (k > i);
      end
    end
    if (flush_i) begin
      fresh = '0;
      lap_d = flush_at_i[IW];
      for (int i = 0; i < N; i++) tail_d[i] = (flush_at_i[IW-1:0] == IW'(i));
    end
    for (int i = 0; i < N; i++)
      valid_d[i] = fresh[i] || (valid_q[i] && !(pop_i && head_q[i]) &&
                                !(flush_i && !is_before(IW'(i), lap_q[i], flush_at_i)));
    next_o = {tail_lap_q, IW'(0)};
    for (int i = 0; i < N; i++) if (tail_q[i]) next_o[IW-1:0] |= IW'(i);
  end

  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      valid_q    <= '0;
      head_q     <= N'(1);
      tail_q     <= N'(1);
      tail_lap_q <= 1'b0;
      room_o     <= 1'b0;
    end else begin
      valid_q    <= valid_d;
      if (pop_i) head_q <= {head_q[N-2:0], head_q[N-1]};
      tail_q     <= tail_d;
      tail_lap_q <= lap_d;
      // The next LANES places are free if the last of them is. What a pop
      // frees counts one cycle later, and a flush says no for one cycle.
      room_o     <= !flush_i;
      for (int i = 0; i < N; i++)
        if (tail_d[i] && valid_q[(i+LANES-1)%N]) room_o <= 1'b0;
    end
  end
  always_ff @(posedge clk_i)
    for (int i = 0; i < N; i++) begin
      for (int p = 0; p < PORTS; p++) begin
        if (sta_valid_i[p] && (sta_at_i[p] == IW'(i))) begin
          known_q[i] <= 1'b1;
          addr_q[i]  <= sta_addr_i[p];
          mask_q[i]  <= sta_mask_i[p];
        end
        if (std_valid_i[p] && (std_at_i[p] == IW'(i))) begin
          has_q[i]  <= 1'b1;
          data_q[i] <= std_data_i[p];
        end
      end
      if (fresh[i]) begin
        lap_q[i]   <= fresh_lap[i];
        known_q[i] <= 1'b0;
        has_q[i]   <= 1'b0;
      end
    end
endmodule
`default_nettype wire
