// Jump predictor (#182): guesses where indirect jumps and returns go.
// docs/CORE.md, "Jump predictor", explains it with an example.
//
// Returns: a stack of 8 return addresses. IF pushes and pops it before EX
// has seen the calls and returns, so a redirect takes the pointer back, and
// the entry that the wrong path popped and may have overwritten (Skadron et
// al., 1998).
//
// Indirect jumps, that is JALR other than returns: three tables of targets
// in block RAM. Table 0 is picked by the start of the block, the address
// where the code went on after the last taken jump or branch. Up to the next
// jump the code is a straight line, so this names the jump before IF gets
// there. A jump whose target in table 0 was wrong gets an entry in table 1
// or 2 as well (a cascade: Driesen and Hoelzle, 1998). These are picked by
// the block and the path, 16 bits made of the last 16 starts (Nair, 1995;
// Chang, Hao and Patt, 1997). A block RAM answers a cycle later and the tag
// compare takes another one: from the third cycle of a block the guess
// waits in a register.
//
// Guesses are hints: EX checks each one.
`default_nettype none
module slop_jpred #(
    parameter int unsigned IW = 9       // 2**IW entries in each table; 0: no tables
) (
    input  wire        clk_i,
    input  wire        rst_ni,
    // IF: its pc, and what it hands to ID in this cycle.
    /* verilator lint_off UNUSEDSIGNAL */ // without tables
    input  wire [18:1] pc_i,
    input  wire        jump_i,          // it goes on somewhere else: a jump or
                                        // a branch guessed taken
    input  wire        call_i,          // a call that returns to after_i
    input  wire [38:1] after_i,
    input  wire        ret_i,           // a return
    input  wire        ind_i,           // an indirect jump, with or without a guess
    output wire [38:1] ret_o,           // where the next return goes
    output logic       known_o,         // where the next indirect jump goes,
    output logic [38:1] to_o,           // if known
    // EX: an instruction leaves it.
    input  wire        done_i,
    input  wire        ex_jump_i,       // it goes on somewhere else: to
    input  wire [38:1] ex_to_i,
    input  wire        ex_call_i,
    input  wire        ex_ret_i,
    input  wire        ex_ind_i,
    input  wire        ex_guessed_i,    // IF followed a guess
    input  wire        ex_wrong_i,      // that was wrong, or there was none
    /* verilator lint_on UNUSEDSIGNAL */
    // Fetch starts again somewhere else, because of EX or of a trap.
    input  wire        redirect_i,
    input  wire        trap_i,
    // MEM: its instruction moves on, so nothing before it can trap.
    input  wire        mem_go_i
);
  localparam int unsigned PW = 16;      // path bits
  localparam int unsigned TW = 8;       // tag bits

  // ------------------------------------------------------------
  // What IF has handed over, what of it has left EX, and MEM
  // ------------------------------------------------------------
  typedef struct packed {
    logic [PW-1:0] path;
    logic [2:0]    top;                 // newest entry of the return stack
    logic [1:0]    pops;                // returns, modulo 4
    logic [1:0]    no;                  // indirect jumps, modulo 4: two in ID,
  } state_t;                            // one in EX, one that is learned
  function automatic state_t step(state_t s, logic call, logic ret, logic ind);
    step.path = s.path;
    step.top = s.top + 3'(call) - 3'(ret);
    step.pops = s.pops + 2'(ret);
    step.no = s.no + 2'(ind);
  endfunction
  function automatic logic [PW-1:0] add(logic [PW-1:0] path, logic [16:1] start);
    add = path << 1;
    add[7:0] ^= start[8:1] ^ start[16:9];
  endfunction

  state_t        if_q, ex_q, mem_q, ex_d;
  logic          jumped_q;              // IF has jumped: pc_i is not in path yet
  /* verilator lint_off UNUSEDSIGNAL */ // without tables
  logic          start_q;               // the first cycle of a block
  /* verilator lint_on UNUSEDSIGNAL */
  logic [PW-1:0] path;
  assign path = jumped_q ? add(if_q.path, pc_i[16:1]) : if_q.path;
  always_comb begin
    ex_d = trap_i ? mem_q : ex_q;
    if (done_i) begin
      ex_d = step(ex_q, ex_call_i, ex_ret_i, ex_ind_i);
      if (ex_jump_i) ex_d.path = add(ex_q.path, ex_to_i[16:1]);
    end
  end
  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      if_q <= '0;
      ex_q <= '0;
      mem_q <= '0;
      jumped_q <= 1'b0;
      start_q <= 1'b0;
    end else begin
      ex_q <= ex_d;
      if (mem_go_i && !trap_i) mem_q <= ex_q;
      jumped_q <= jump_i;
      start_q <= jump_i || redirect_i;
      if (redirect_i) begin
        if_q <= ex_d;
      end else begin
        if_q <= step(if_q, call_i, ret_i, ind_i);
        if_q.path <= path;
      end
    end
  end

  // ------------------------------------------------------------
  // Return stack
  // ------------------------------------------------------------
  (* ram_style = "distributed" *) logic [38:1] stack_ram [8];
  logic [38:1] popped_q;                // what the last return took,
  logic [2:0]  popped_at_q;             // and from where
  logic        put_back;
  assign ret_o = stack_ram[if_q.top];
  assign put_back = redirect_i && (if_q.pops != ex_d.pops);
  always_ff @(posedge clk_i) begin
    if (ret_i) begin
      popped_q <= ret_o;
      popped_at_q <= if_q.top;
    end
    if (put_back)    stack_ram[popped_at_q] <= popped_q;
    else if (call_i) stack_ram[if_q.top + 3'd1] <= after_i;
  end
`ifndef SLOP_RANDOM_TABLES   // core-xinit
  initial begin
    popped_q = '0;
    popped_at_q = '0;
    for (int i = 0; i < 8; i++) stack_ram[i] = '0;
  end
`endif

  if (IW != 0) begin : g_tables
    // ----------------------------------------------------------
    // Lookup: read in the first cycle of a block, compare in the second
    // ----------------------------------------------------------
    typedef struct packed {
      logic [1:0][IW-1:0] index;        // table 0; tables 1 and 2
      logic [1:0][TW-1:0] tag;
    } where_t;
    typedef struct packed {
      where_t     at;
      logic [2:0] hit;                  // by table
    } look_t;
    where_t at, at_q;
    logic   comp_q;                     // the second cycle
    logic [1:0] no_q;                   // the jump it is for
    always_comb begin
      at.index = {2{pc_i[IW:1] ^ pc_i[2*IW:IW+1]}};
      at.tag = {2{pc_i[15:8]}};
      for (int i = 0; i < int'(PW); i++) begin
        at.index[1][i % IW] ^= path[i];
        at.tag[1][i % TW] ^= path[i];
        at.tag[1][i % (TW - 1) + 1] ^= path[i];
      end
    end

    look_t       look, was;
    logic [38:1] to [3];
    assign look.at = at_q;
    // By number: what the tables said about the jumps on their way to EX.
    (* ram_style = "distributed" *) look_t look_ram [4];
`ifndef SLOP_RANDOM_TABLES
    initial for (int i = 0; i < 4; i++) look_ram[i] = '0;
`endif
    always_ff @(posedge clk_i) begin
      if (start_q) begin
        at_q <= at;
        no_q <= if_q.no;
      end
      if (comp_q) begin
        look_ram[no_q] <= look;
        to_o <= look.hit[1] ? to[1] : look.hit[2] ? to[2] : to[0];
      end
    end
    always_ff @(posedge clk_i or negedge rst_ni) begin
      if (!rst_ni) begin
        comp_q <= 1'b0;
        known_o <= 1'b0;
      end else begin
        comp_q <= start_q;
        known_o <= !jump_i && !redirect_i && !start_q && (comp_q ? (|look.hit) : known_o);
      end
    end

    // ----------------------------------------------------------
    // Learning, in the cycle after a jump left EX without a right guess
    // ----------------------------------------------------------
    // The table that knew it gets the new target. If that was table 0, table
    // 1 or 2 gets an entry too, in turns. (A trap may still throw the jump
    // away; then it is learned twice.)
    logic        learn_q, guessed_q, turn_q, spread;
    logic [1:0]  learn_no_q;
    logic [38:1] learn_to_q;
    logic [2:0]  we;
    assign was = look_ram[learn_no_q];
    assign spread = learn_q && guessed_q && (was.hit == 3'b001);
    assign we[0] = learn_q && (was.hit[2:1] == 2'b00);
    assign we[1] = (learn_q && was.hit[1]) || (spread && !turn_q);
    assign we[2] = (learn_q && (was.hit[2:1] == 2'b10)) || (spread && turn_q);
    always_ff @(posedge clk_i or negedge rst_ni) begin
      if (!rst_ni) begin
        learn_q <= 1'b0;
        turn_q <= 1'b0;
      end else begin
        learn_q <= done_i && ex_ind_i && ex_wrong_i;
        turn_q <= turn_q ^ spread;
      end
    end
    always_ff @(posedge clk_i) begin
      learn_no_q <= ex_q.no;
      learn_to_q <= ex_to_i;
      guessed_q <= ex_guessed_i;
    end

    for (genvar t = 0; t < 3; t++) begin : g_table
      localparam int unsigned K = (t == 0) ? 0 : 1;
      // A block RAM has no reset, and a reset may even damage it (#233).
      // That does no harm: whatever an entry holds, it is only a hint.
      (* ram_style = "block" *) logic [TW+37:0] entry_ram [2**IW];
`ifndef SLOP_RANDOM_TABLES
      initial for (int i = 0; i < 2**IW; i++) entry_ram[i] = '0;
`endif
      logic [TW+37:0] entry_q;
      assign to[t] = entry_q[37:0];
      assign look.hit[t] = (entry_q[TW+37:38] == at_q.tag[K]);
      always_ff @(posedge clk_i) begin
        if (we[t]) entry_ram[was.at.index[K]] <= {was.at.tag[K], learn_to_q};
        if (start_q) entry_q <= entry_ram[at.index[K]];
      end
    end
  end else begin : g_no_tables
    assign known_o = 1'b0;
    assign to_o = '0;
  end

`ifndef SYNTHESIS
  always @(posedge clk_i or negedge rst_ni) if (rst_ni) begin
    if (redirect_i && (jump_i || call_i || ret_i || ind_i))
      $error("slop_jpred: IF hands over an instruction during a redirect");
    if (trap_i && (done_i || !redirect_i))
      $error("slop_jpred: a trap without a redirect, or EX goes on");
  end
`endif
endmodule
`default_nettype wire
