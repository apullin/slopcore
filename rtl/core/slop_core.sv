// In-house RV64 core (issue #18). Five-stage in-order pipeline
// (IF/ID/EX/MEM/WB) with M/S/U privilege, precise traps,
// interrupts, PMP, and an Sv39+Svnapot MMU, over two
// latency-tolerant request/response memory ports (instruction
// fetch and data) that the L1 caches serve (slop_cpu.sv);
// see docs/CORE.md for the contract and staging plan.
//
// Pipeline policy:
// - Full forwarding to EX (EX/MEM and MEM/WB) plus a WB->ID
//   bypass so an instruction reading a register in the cycle its
//   producer is in WB latches the new value.
// - One bubble on load-use (consumer in ID against a load in EX).
// - IF predicts branches, direct jumps and returns (64 two-bit
//   counters, targets from the instruction, a 4-entry return
//   stack). All control transfers resolve in EX: a wrong or
//   missing prediction, xRET, SFENCE and FENCE.I flush IF/ID +
//   ID/EX.
// - CSR writes commit on the EX->MEM edge; CSR reads in EX see
//   all older writes. Privilege changes only via trap entry
//   (WB) and xRET (EX), both of which flush, so priv_o always
//   names the privilege of every instruction in flight.
// - Exceptions travel with their instruction to WB; the
//   trapping instruction and everything younger perform no
//   register, memory, or CSR write. At WB the trap is taken
//   (redirect to the handler) unless trap_halt_i requests the
//   stage-1/2 freeze-and-report behavior for directed TBs.
// - Interrupts are injected in ID as an exception on the next
//   unexecuted instruction, making epc precise by construction.
// - Virtual memory: fetch translates combinationally (TLB hit)
//   or stalls IF while the walker runs; a data miss stalls the
//   whole pipeline with the access parked in MEM. PMP is always
//   checked on physical addresses (port C covers PTE accesses).
// - Memory ports (L1 stage): each port has at most one request
//   in flight and every accepted request gets exactly one
//   response, at the earliest the next cycle. IF holds the PC
//   until its fetch word arrives (a flush or trap marks an
//   outstanding fetch stale and its response is dropped). MEM
//   holds the whole pipeline (mem_stall) until its access
//   responds; a MEM access is only issued when no older
//   instruction is trapping, so it is never abandoned. The
//   page-table walker shares the data port (MEM first); AMOs
//   are a read then a write with the port held in between.
`default_nettype none
module slop_core import slop_pkg::*, slop_cache_pkg::*; (
    input  wire        clk_i,
    input  wire        rst_ni,
    input  wire [63:0] boot_pc_i,     // reset PC strap (0 for directed TBs); read
                                      // until the first PC update after reset,
                                      // so it must stay stable until then
    // Instruction fetch port: PA of an aligned 32-bit word.
    output logic       ireq_valid_o,
    input  wire        ireq_ready_i,
    output wire [63:0] ireq_addr_o,
    output wire        ireq_spec_o,     // older instructions still in the pipeline
    input  wire        irsp_valid_i,
    input  wire [63:0] irsp_rdata_i,    // aligned doubleword around it
    input  wire        irsp_wide_i,     // both words valid (else the requested one)
    output wire        icache_inval_o,  // FENCE.I: invalidate I$
    // Data port (op: slop_cache_pkg DOP_LOAD/STORE/CLEAN).
    // LOAD returns the aligned 64-bit word; be names the
    // accessed lanes for loads and stores alike.
    output logic       dreq_valid_o,
    input  wire        dreq_ready_i,
    output logic [63:0] dreq_addr_o,
    output logic [1:0] dreq_op_o,
    output logic [63:0] dreq_wdata_o,
    output logic [7:0] dreq_be_o,
    input  wire        drsp_valid_i,
    input  wire [63:0] drsp_rdata_i,
    // Trap observability: pulses the cycle a trap is taken.
    output wire        trap_o,
    output wire [63:0] trap_cause_o,
    output wire [63:0] trap_pc_o,
    // 1 = freeze on first trap (directed-TB mode), 0 = take trap.
    input  wire        trap_halt_i,
    // Interrupt lines (CLINT/PLIC equivalents in a future SoC).
    input  wire        irq_m_timer_i,
    input  wire        irq_m_soft_i,
    input  wire        irq_m_ext_i,
    input  wire        irq_s_timer_i,
    input  wire        irq_s_ext_i
);

  // ------------------------------------------------------------
  // CSR / privileged state (declared first: ID/EX read it)
  // ------------------------------------------------------------
  logic [1:0]  priv;
  // The core consumes mstatus.MPRV/MPP today; satp feeds the MMU.
  /* verilator lint_off UNUSEDSIGNAL */
  logic [63:0] csr_mstatus, csr_satp, csr_hgatp;
  logic [63:0] csr_fsatp, csr_vsatp;
  logic        virt, dvirt, csr_virt_inst, csr_sum, csr_mxr, csr_hs_mxr;
  logic        csr_spvp, csr_vs_sum, csr_vs_mxr;
  /* verilator lint_on UNUSEDSIGNAL */
  logic [1:0]  eff_priv_data;  // MPRV-adjusted privilege for data
  assign eff_priv_data = (priv == 2'b11 && csr_mstatus[17])
                             ? csr_mstatus[12:11] : priv;

  logic [11:0] csr_addr;
  logic [63:0] csr_rdata, csr_rmw_rdata, csr_wdata, csr_src;
  logic        csr_illegal, csr_we, csr_wr_intent, csr_fetch_ctx;
  logic        sys_illegal;
  logic [2:0]  sys_op;
  logic [63:0] xret_pc;
  logic        irq_valid;
  logic [63:0] irq_cause;
  logic        trap_fire, trap_take;
  logic [63:0] trap_target;
  logic [1:0]  trap_priv_unused;
  logic        pmp_raw_fetch, pmp_raw_fpa, pmp_raw_data, pmp_raw_walk;
  logic        pmp_unif_a, pmp_unif_b, pmp_unif_c;
  logic        pmp_allow_fetch, fpa_allow, pmp_allow_data, pmp_allow_walk;
  logic        if_pmp_wait, fpa_pmp_wait, mem_pmp_wait, walk_pmp_wait;
  logic        boot_hold, if_redirect, if_consume;

  // MMU (instantiated after MEM; signals declared here for IF)
  logic [63:0] mmu_if_pa, mmu_d_pa;
  logic        mmu_if_ok, mmu_if_fault, mmu_if_fault_page;
  logic        mmu_d_ok, mmu_d_fault, mmu_d_fault_page;
  logic        mmu_if_fault_guest, mmu_d_fault_guest;
  logic [63:0] mmu_if_fault_gpa, mmu_d_fault_gpa;
  logic        walk_req, walk_we, walk_grant, walk_abandon, walk_lock;
  logic [63:0] walk_addr, walk_wdata;
  logic [1:0]  walk_acc;
  // MMU data lookup port (FPGA_TIMING, #53; see g_dl)
  logic [63:0] dl_va, dl_satp;
  logic [1:0]  dl_priv;
  logic        dl_write, dl_exec, dl_virt, dl_sum, dl_mxr, dl_mem, dl_ld, dl_vld;
  logic        mem_stall;     // MEM waiting (translation or port): hold all regs
  logic        mem_port_done; // MEM's data-port access completes this cycle
  logic        fpu_req, fpu_done;
  logic        muldiv_req, muldiv_done;
  // M unit mode: multi-cycle (default) or, with
  // +define+SLOP_MULDIV_COMB, the legacy single-cycle unit
  // behind the same handshake (done in the issue cycle).
`ifdef SLOP_MULDIV_COMB
  localparam int unsigned MuldivComb = 1;
`else
  localparam int unsigned MuldivComb = 0;
`endif
  logic        ex_mc_busy;    // a multi-cycle EX unit is still working
  logic        ex_hold;       // EX holds (multi-cycle unit / vector WB)
  logic        ex_ir_wait;    // EX holds: minstret access, older ones not counted yet
  logic        ex_advance;    // EX contents move to EX/MEM this cycle
  logic        sfence_fire;   // SFENCE.VMA commits this cycle
  // Forward declarations for signals driven in later
  // stages but read in EX/ID gating (slang synthesis
  // requires declaration before use; Verilator did not).
  logic        vec_ex_stall, vec_fflags_we, mem_exc;
  logic        ex_csr_write;  // a CSR write is in EX
  logic [63:0] load_shifted;

  // ------------------------------------------------------------
  // IF stage
  // ------------------------------------------------------------
  logic [63:0] pc_q, pc_d;
  // Reset PC without an async-load flop: pc_r resets to 0 and
  // boot_q (async-set, cleared by the first PC update after
  // reset) selects boot_pc_i until then. With boot_pc_i stable
  // until that update (a strap), pc_q reads exactly as an async
  // load of boot_pc_i would, but maps to plain set/reset flops
  // (ASIC libraries have no async-load D flop).
  logic [63:0] pc_r;
  logic        boot_q;
  assign boot_hold = FPGA_TIMING && boot_q;
  assign pc_q = FPGA_TIMING ? pc_r : (boot_q ? boot_pc_i : pc_r);
  logic        stall, lu_stall, csr_stall;  // ID waits: load-use, CSR write
  logic        flush;
  logic [63:0] redirect_pc;
  logic        freeze;
  logic        fetch_fault, fetch_stall;
  logic [63:0] fetch_cause;

  // Fetch realignment for 16-bit parcels (stage 5 C):
  // the MMU translates (and the PMP checks) one aligned 32-bit
  // fetch word at a time. A 32-bit instruction starting in the
  // upper half completes in the same cycle when the fetch buffer
  // holds its second parcel and that word is known to be allowed
  // (split_ok, below). Otherwise it latches its low parcel
  // (straddle_q) and completes from the next aligned word next
  // cycle; that second fetch is translated (and may fault)
  // independently, with tval naming the second half's address.
  logic        straddle_q;
  logic [15:0] straddle_lo_q;
  logic [63:0] straddle_va_q;
  logic [63:0] fetch_va;
  assign fetch_va = straddle_q ? straddle_va_q
                               : {pc_q[63:2], 2'b00};
  // Physical addresses are 56 bits: an untranslated (M-mode /
  // Bare) address at or above 2^56 access-faults. Translated
  // PAs from the MMU are 56-bit by construction. Gated on
  // mmu_if_ok: while a walk is in flight if_pa_o still carries
  // the raw VA, which may be a high canonical address.
  logic fetch_pa_illegal;
  assign fetch_pa_illegal = !boot_hold && mmu_if_ok && |mmu_if_pa[63:56];
  // IALIGN=16 (C extension): only translation and PMP faults
  // remain at fetch.
  assign fetch_fault = !boot_hold &&
                       (mmu_if_fault || fetch_pa_illegal ||
                        (mmu_if_ok && !if_pmp_wait && !pmp_allow_fetch));
  assign fetch_cause = mmu_if_fault ?
      (mmu_if_fault_guest ? 64'd20 :
       mmu_if_fault_page ? 64'd12 : 64'd1) : 64'd1;
  // Fetch buffer (#61): two doubleword slots. Slot 0 holds the
  // doubleword of pc_q, slot 1 the one after it; fb_v_q marks the
  // valid 32-bit words (an uncacheable fetch returns only one).
  // The buffer supplies data only: the word IF consumes is still
  // translated and PMP-checked in that cycle, as before, so faults
  // and their priority do not depend on what was prefetched.
  // A demand request fetches the word IF waits for. While IF has
  // its word and slot 1 is empty, the next doubleword is
  // prefetched if it is in the same page (same translation), slot 0
  // came from cacheable memory (cacheability is per page or
  // coarser), and the PMP allows all of it.
  logic [63:0] fb_q [2];
  logic [1:0]  fb_v_q [2];
  logic        fb_wide_q, fb_wide1_q;   // slot 0/1: whole, from cacheable memory
  logic        ifq_pend_q, ifq_drop_q;  // request outstanding / stale
  logic        ifq_slot_q, ifq_w1_q;    // its slot, its word in it
  logic        fencei_block, if_shift, fb_kill;
  logic        rsp_ok;
  logic [1:0]  rsp_mask;
  assign rsp_ok = irsp_valid_i && ifq_pend_q && !ifq_drop_q;
  assign rsp_mask = irsp_wide_i ? 2'b11 : ifq_w1_q ? 2'b10 : 2'b01;
  // Slot contents including this cycle's response.
  logic [63:0] fb_d [2];
  logic [1:0]  fb_v [2];
  always_comb begin
    for (int s = 0; s < 2; s++) begin
      fb_v[s] = fb_v_q[s];
      if (rsp_ok && (ifq_slot_q == s[0])) fb_v[s] = fb_v_q[s] | rsp_mask;
      fb_d[s][31:0]  = fb_v_q[s][0] ? fb_q[s][31:0]  : irsp_rdata_i[31:0];
      fb_d[s][63:32] = fb_v_q[s][1] ? fb_q[s][63:32] : irsp_rdata_i[63:32];
    end
  end
  logic        need_slot, need_w1, fetch_word_ok, need_held, same_page;
  logic [31:0] fetch_word;
  assign need_slot = straddle_q && pc_q[2];
  assign need_w1 = straddle_q ? !pc_q[2] : pc_q[2];
  assign fetch_word_ok = FPGA_TIMING ? need_held : fb_v[need_slot][need_w1];
  assign need_held = fb_v_q[need_slot][need_w1];
  assign fetch_word = FPGA_TIMING
      ? (need_w1 ? fb_q[need_slot][63:32] : fb_q[need_slot][31:0])
      : (need_w1 ? fb_d[need_slot][63:32] : fb_d[need_slot][31:0]);
  assign same_page = (pc_q[11:3] != 9'h1FF);
  // A translation miss, or a translated (non-faulting) fetch
  // whose word has not arrived yet.
  assign fetch_stall = boot_hold ||
                       (!fetch_fault && !(mmu_if_ok && !if_pmp_wait && fetch_word_ok));

  // PMP verdict for the whole doubleword of each slot, from a
  // registered address: slot 0 first, then slot 1. A verdict is
  // usable in the cycle it is computed and then kept.
  logic [60:0] fpa_q;
  logic        fpa_v_q, fpa_slot_q;
  logic [1:0]  fp_known_q, fp_ok_q, fp_known, fp_ok;
  logic        fpa_set, fpa_slot;
  always_comb begin
    fp_known = fp_known_q;
    fp_ok = fp_ok_q;
    if (fpa_v_q && !fpa_pmp_wait) begin
      fp_known[fpa_slot_q] = 1'b1;
      fp_ok[fpa_slot_q] = fpa_allow;
    end
  end
  assign fpa_slot = fp_known[0];
  assign fpa_set = !boot_hold && mmu_if_ok && !if_pmp_wait && !fpa_pmp_wait &&
                   !fetch_fault && !straddle_q &&
                   (!fp_known[0] || (!fp_known[1] && same_page));

  logic ifq_demand, ifq_ahead, bp_taken;
  assign ifq_demand = !boot_hold && mmu_if_ok && !if_pmp_wait && !fetch_fault && !need_held;
  assign ifq_ahead = !boot_hold && mmu_if_ok && !if_pmp_wait && !fetch_fault &&
                     need_held && !straddle_q &&
                     (fb_v_q[1] == 2'b00) && fb_wide_q && same_page &&
                     fp_known[1] && fp_ok[1] &&
                     (FPGA_TIMING ? 1'b1 : !(fetch_word_ok && bp_taken));
  assign ireq_valid_o = (ifq_demand || ifq_ahead) && !ifq_pend_q && !fencei_block;
  assign ireq_addr_o = need_held ? {mmu_if_pa[63:12], pc_q[11:3] + 9'd1, 3'b000}
                                 : mmu_if_pa;

  // Parcel assembly and decompression.
  logic [15:0] parcel16;
  logic        parcel_long, rvc_illegal, straddle_enter;
  logic [31:0] fetch_instr, rvc_expanded;
  logic        fetch_rvc;
  logic [63:0] fetch_tval;
  assign parcel16 = pc_q[1] ? fetch_word[31:16]
                            : fetch_word[15:0];
  assign parcel_long = (parcel16[1:0] == 2'b11);
  // The second parcel of an instruction in the upper half of a word
  // is at hand: in the same doubleword, or first in slot 1 (same
  // page), with the PMP allowing that whole doubleword.
  logic        split_ok;
  logic [15:0] split_hi;
  assign split_ok = pc_q[2]
      ? ((FPGA_TIMING ? fb_v_q[1][0] : fb_v[1][0]) && same_page && fp_known[1] && fp_ok[1])
      : ((FPGA_TIMING ? fb_v_q[0][1] : fb_v[0][1]) && fp_known[0] && fp_ok[0]);
  assign split_hi = pc_q[2]
      ? (FPGA_TIMING ? fb_q[1][15:0] : fb_d[1][15:0])
      : (FPGA_TIMING ? fb_q[0][47:32] : fb_d[0][47:32]);
  assign straddle_enter = !straddle_q && parcel_long && pc_q[1] &&
                          !split_ok && !fetch_fault && !fetch_stall;
  slop_rvc u_rvc (
      .in_i      (parcel16),
      .out_o     (rvc_expanded),
      .illegal_o (rvc_illegal)
  );
  always_comb begin
    if (straddle_q) begin
      fetch_instr = {fetch_word[15:0], straddle_lo_q};
      fetch_rvc = 1'b0;
    end else if (!parcel_long) begin
      fetch_instr = rvc_illegal ? 32'b0 : rvc_expanded;
      fetch_rvc = 1'b1;
    end else begin
      fetch_instr = pc_q[1] ? {split_hi, parcel16} : fetch_word;
      fetch_rvc = 1'b0;
    end
  end
  assign fetch_tval = straddle_q ? straddle_va_q : pc_q;

  // Branch prediction (#57), on the instruction IF is about to hand to
  // ID: a conditional branch by a table of 64 two-bit counters, a JAL
  // always, both to the target in the instruction itself, and a
  // return (JALR through x1/x5) by a 4-entry return stack. EX checks
  // every prediction (flush), so the state here is only a hint and
  // needs no invalidation. Other JALRs are not predicted.
  localparam int unsigned RAS = 4;
  logic [1:0]  bht_q [64];
  logic [63:0] ras_q [RAS];
  logic [1:0]  ras_sp_q, ras_arch_q;    // next free entry: IF's, EX's
  /* verilator lint_off UNUSEDSIGNAL */
  logic        bp_jal, bp_br, bp_jalr, bp_link_rd, bp_link_rs1;
  logic        bp_call, bp_ret;
  logic [63:0] bp_seq, bp_target, bp_imm;
  /* verilator lint_on UNUSEDSIGNAL */
  logic [5:0]  bp_idx;
  assign bp_idx = pc_q[6:1];
  assign bp_seq = pc_q + (fetch_rvc ? 64'd2 : 64'd4);

  logic        bp_jal_ref, bp_br_ref, bp_jalr_ref, bp_lrd_ref, bp_lrs1_ref;
  logic        bp_call_ref, bp_ret_ref, bp_taken_ref;
  logic [63:0] bp_imm_ref, bp_target_ref;
  assign bp_jal_ref  = (fetch_instr[6:0] == 7'b1101111);
  assign bp_br_ref   = (fetch_instr[6:0] == 7'b1100011) && (fetch_instr[14:13] != 2'b01);
  assign bp_jalr_ref = (fetch_instr[6:0] == 7'b1100111) && (fetch_instr[14:12] == 3'b000);
  assign bp_lrd_ref  = (fetch_instr[11:7] == 5'd1) || (fetch_instr[11:7] == 5'd5);
  assign bp_lrs1_ref = (fetch_instr[19:15] == 5'd1) || (fetch_instr[19:15] == 5'd5);
  assign bp_call_ref = (bp_jal_ref || bp_jalr_ref) && bp_lrd_ref;
  assign bp_ret_ref  = bp_jalr_ref && bp_lrs1_ref && !bp_lrd_ref;
  assign bp_taken_ref = !fetch_fault &&
                        (bp_jal_ref || (bp_br_ref && bht_q[bp_idx][1]) || bp_ret_ref);
  assign bp_imm_ref = bp_jal_ref ?
      {{43{fetch_instr[31]}}, fetch_instr[31], fetch_instr[19:12], fetch_instr[20],
       fetch_instr[30:21], 1'b0} :
      {{51{fetch_instr[31]}}, fetch_instr[31], fetch_instr[7], fetch_instr[30:25],
       fetch_instr[11:8], 1'b0};
  assign bp_target_ref = bp_ret_ref ? ras_q[ras_sp_q - 2'd1] : (pc_q + bp_imm_ref);

  if (FPGA_TIMING) begin : g_bp_fast
    // Predecode compressed & 32-bit control-flow directly from the raw
    // parcel / word, bypassing u_rvc decompression on pc_q -> pc_d.
    logic [31:0] w32;
    logic        is_rvc, c_j, c_br, c_jr, c_jalr;
    logic        w_jal, w_br, w_jalr, w_lrd, w_lrs1;
    logic [63:0] c_j_imm, c_b_imm, w_j_imm, w_b_imm;
    assign is_rvc  = !straddle_q && !parcel_long;
    assign w32     = straddle_q ? {fetch_word[15:0], straddle_lo_q}
                                : (pc_q[1] ? {split_hi, parcel16} : fetch_word);
    assign c_j     = (parcel16[1:0] == 2'b01) && (parcel16[15:13] == 3'b101);
    assign c_br    = (parcel16[1:0] == 2'b01) && (parcel16[15:14] == 2'b11);
    assign c_jr    = (parcel16[1:0] == 2'b10) && (parcel16[15:12] == 4'b1000) &&
                     (parcel16[6:2] == 5'd0)  && (parcel16[11:7] != 5'd0);
    assign c_jalr  = (parcel16[1:0] == 2'b10) && (parcel16[15:12] == 4'b1001) &&
                     (parcel16[6:2] == 5'd0)  && (parcel16[11:7] != 5'd0);
    assign c_j_imm = {{52{parcel16[12]}}, parcel16[12], parcel16[8], parcel16[10:9],
                      parcel16[6], parcel16[7], parcel16[2], parcel16[11],
                      parcel16[5:3], 1'b0};
    assign c_b_imm = {{55{parcel16[12]}}, parcel16[12], parcel16[6:5], parcel16[2],
                      parcel16[11:10], parcel16[4:3], 1'b0};
    assign w_jal   = (w32[6:0] == 7'b1101111);
    assign w_br    = (w32[6:0] == 7'b1100011) && (w32[14:13] != 2'b01);
    assign w_jalr  = (w32[6:0] == 7'b1100111) && (w32[14:12] == 3'b000);
    assign w_lrd   = (w32[11:7] == 5'd1) || (w32[11:7] == 5'd5);
    assign w_lrs1  = (w32[19:15] == 5'd1) || (w32[19:15] == 5'd5);
    assign w_j_imm = {{43{w32[31]}}, w32[31], w32[19:12], w32[20], w32[30:21], 1'b0};
    assign w_b_imm = {{51{w32[31]}}, w32[31], w32[7], w32[30:25], w32[11:8], 1'b0};

    assign bp_jal      = is_rvc ? c_j    : w_jal;
    assign bp_br       = is_rvc ? c_br   : w_br;
    assign bp_jalr     = is_rvc ? (c_jr || c_jalr) : w_jalr;
    assign bp_link_rd  = is_rvc ? c_jalr : w_lrd;
    assign bp_link_rs1 = is_rvc ? ((parcel16[11:7] == 5'd1) || (parcel16[11:7] == 5'd5))
                                : w_lrs1;
    assign bp_call     = (bp_jal || bp_jalr) && bp_link_rd;
    assign bp_ret      = bp_jalr && bp_link_rs1 && !bp_link_rd;
    assign bp_taken    = !fetch_fault && (bp_jal || (bp_br && bht_q[bp_idx][1]) || bp_ret);
    assign bp_imm      = is_rvc ? (c_j ? c_j_imm : c_b_imm)
                                : (w_jal ? w_j_imm : w_b_imm);
    assign bp_target   = bp_ret ? ras_q[ras_sp_q - 2'd1] : (pc_q + bp_imm);
`ifdef SYNTHESIS
    /* verilator lint_off UNUSEDSIGNAL */
    wire unused_bp_ref = bp_taken_ref ^ bp_call_ref ^ bp_ret_ref ^ (^bp_target_ref);
    /* verilator lint_on UNUSEDSIGNAL */
`else
    logic bp_chk_live_q;
    always_ff @(posedge clk_i or negedge rst_ni) begin
      if (!rst_ni) begin
        bp_chk_live_q <= 1'b0;
      end else begin
        bp_chk_live_q <= 1'b1;
        if (bp_chk_live_q && if_consume && !straddle_enter && !fetch_fault &&
            (!is_rvc || !rvc_illegal)) begin
          if ((bp_taken != bp_taken_ref) || (bp_call != bp_call_ref) ||
              (bp_ret != bp_ret_ref) || (bp_taken && (bp_target != bp_target_ref)))
            $error("slop_core: g_bp_fast disagrees with u_rvc prediction at pc=%h", pc_q);
        end
      end
    end
`endif
  end else begin : g_bp_orig
    assign bp_jal      = bp_jal_ref;
    assign bp_br       = bp_br_ref;
    assign bp_jalr     = bp_jalr_ref;
    assign bp_link_rd  = bp_lrd_ref;
    assign bp_link_rs1 = bp_lrs1_ref;
    assign bp_call     = bp_call_ref;
    assign bp_ret      = bp_ret_ref;
    assign bp_taken    = bp_taken_ref;
    assign bp_imm      = bp_imm_ref;
    assign bp_target   = bp_target_ref;
  end

  // IF/ID register
  logic        ifid_valid_q;
  logic [63:0] ifid_pc_q;
  logic [31:0] ifid_instr_q;
  logic        ifid_exc_q;      // fetch fault (access or page)
  logic [63:0] ifid_cause_q;
  logic        ifid_rvc_q;      // instruction was a 16-bit parcel
  logic [15:0] ifid_parcel_q;   // raw parcel (illegal tval)
  logic [63:0] ifid_tval_q;     // fetch-fault address
  logic [63:0] ifid_gpa_q;      // faulting GPA (guest faults)
  logic        ifid_pred_q;     // predicted taken
  logic [63:0] ifid_ptgt_q;     // to here

  // ------------------------------------------------------------
  // ID stage
  // ------------------------------------------------------------
  slop_pkg::ctrl_t id_ctrl;
  logic [63:0] id_imm;
  logic [4:0]  id_rs1, id_rs2, id_rd;
  logic [63:0] rf_rs1, rf_rs2;
  logic [63:0] id_rs1_val, id_rs2_val;
  logic        id_exc;
  logic [63:0] id_cause, id_tval, id_gpa;
  logic        irq_inject;

  slop_decoder u_decoder (
      .instr_i (ifid_instr_q),
      .ctrl_o  (id_ctrl),
      .imm_o   (id_imm),
      .rs1_o   (id_rs1),
      .rs2_o   (id_rs2),
      .rd_o    (id_rd)
  );

  always_comb begin
    id_gpa = 64'd0;
    if (ifid_exc_q) begin
      id_exc = ifid_valid_q;
      id_cause = ifid_cause_q;          // 1 access / 12 page / 20 guest
      id_tval = ifid_tval_q;
      id_gpa = ifid_gpa_q;
    end else if (id_ctrl.ecall) begin
      id_exc = ifid_valid_q;
      id_cause = (priv == 2'b11) ? 64'd11 :
                 (priv == 2'b01) ? (virt ? 64'd10 : 64'd9) : 64'd8;
      id_tval = 64'd0;
    end else if (id_ctrl.ebreak) begin
      id_exc = ifid_valid_q;
      id_cause = CAUSE_BREAKPOINT;
      id_tval = ifid_pc_q;
    end else if (!id_ctrl.valid) begin
      id_exc = ifid_valid_q;
      id_cause = CAUSE_ILLEGAL_INSTR;
      id_tval = ifid_rvc_q ? {48'd0, ifid_parcel_q}
                           : {32'd0, ifid_instr_q};
    end else begin
      id_exc = 1'b0;
      id_cause = 64'd0;
      id_tval = 64'd0;
    end
  end

  // irq_valid reads the registered CSR state. Behind a write of a
  // privileged CSR the ID instruction waits (csr_stall), so it is
  // judged by the state after that write: an interrupt the write
  // disabled is not taken (#81), and one it enabled is taken before
  // the next instruction, which could disable it again.
  assign irq_inject = irq_valid && ifid_valid_q && !stall && !flush &&
                      !freeze && !mem_stall && !ex_hold;

  // Which sources the ID instruction reads (load-use interlock).
  logic [6:0] id_opcode;
  logic       id_uses_rs1, id_uses_rs2;
  assign id_opcode = ifid_instr_q[6:0];
  assign id_uses_rs1 = (id_opcode != 7'b0110111) &&
                       (id_opcode != 7'b0010111) &&
                       (id_opcode != 7'b1101111);
  assign id_uses_rs2 = (id_opcode == 7'b0110011) ||
                       (id_opcode == 7'b0111011) ||
                       (id_opcode == 7'b0100011) ||
                       (id_opcode == 7'b1100011) ||
                       (id_opcode == 7'b0101111) ||  // AMO/SC source
                       (id_ctrl.hlv && id_ctrl.mem_write) ||  // HSV data
                       (id_ctrl.vec &&
                        (id_ctrl.bext_op == VLS_STRIDED)) ||  // stride
                       (id_ctrl.vset && (id_ctrl.fpu_aux == 2'd2));  // vsetvl vtype
                       // (LR's rs2 field is x0; the rd!=0 guard covers it)

  // ID/EX register
  logic        idex_valid_q;
  logic [63:0] idex_pc_q;
  slop_pkg::ctrl_t idex_ctrl_q;
  logic [63:0] idex_imm_q;
  logic [31:0] idex_instr_q;  // for illegal-instruction tval in EX
  logic [63:0] idex_rs1_q, idex_rs2_q;
  logic [63:0] idex_frs1_q, idex_frs2_q, idex_frs3_q;
  logic [4:0]  idex_rs1_addr_q, idex_rs2_addr_q, idex_rd_q;
  logic [4:0]  idex_rs3_addr_q;
  logic        idex_exc_q;
  logic [63:0] idex_cause_q, idex_tval_q, idex_gpa_q;
  logic        idex_rvc_q;
  logic        idex_pred_q;
  logic [63:0] idex_ptgt_q;
  logic [63:0] idex_link_q;
  logic        idex_fwd_m1_q, idex_fwd_w1_q, idex_fwd_m2_q, idex_fwd_w2_q;
  logic        idex_ffwd_m1_q, idex_ffwd_w1_q;
  logic        idex_ffwd_m2_q, idex_ffwd_w2_q;
  logic        idex_ffwd_m3_q, idex_ffwd_w3_q;
  logic        idex_csr_wr_intent_q, idex_csr_fctx_q, idex_fencei_q;
  logic        id_csr_wr_intent, id_csr_fctx, id_fencei;
  logic [63:0] ifid_link;
  assign ifid_link        = ifid_pc_q + (ifid_rvc_q ? 64'd2 : 64'd4);
  assign id_csr_wr_intent = (id_ctrl.funct3[1:0] == 2'b01) || (id_rs1 != 5'd0);
  assign id_csr_fctx      = (id_imm[11:0] == 12'h180) || (id_imm[11:0] == 12'h280) ||
                            (id_imm[11:0] == 12'h680) || (id_imm[11:7] == 5'b00111);
  assign id_fencei        = !ifid_exc_q && !ifid_rvc_q &&
                            (ifid_instr_q[6:0] == 7'b0001111) &&
                            (ifid_instr_q[14:12] == 3'b001);

  // FP sources of the ID instruction (from the decoder ctrl).
  logic [4:0] id_rs3;
  assign id_rs3 = ifid_instr_q[31:27];
  // One cycle behind a write of a privileged CSR (address bits 9:8
  // are its privilege level; user CSRs cannot change an interrupt).
  assign csr_stall = ifid_valid_q && ex_csr_write && (idex_imm_q[9:8] != 2'b00) &&
                     !csr_fetch_ctx;
  logic fast_uses_rs2, fast_fp_rs1, fast_fp_rs2, fast_fp_rs3, lu_stall_orig;
  assign fast_uses_rs2 = (id_opcode == 7'b0110011) ||  // OP
                         (id_opcode == 7'b0111011) ||  // OP-32
                         (id_opcode == 7'b0100011) ||  // STORE
                         (id_opcode == 7'b1100011) ||  // BRANCH
                         (id_opcode == 7'b0101111) ||  // AMO/SC
                         ((id_opcode == 7'b1110011) && (ifid_instr_q[14:12] == 3'b100)) ||  // HLV/HSV
                         (((id_opcode == 7'b0000111) || (id_opcode == 7'b0100111)) &&
                          (ifid_instr_q[27:26] == 2'b10)) ||  // strided VLS
                         ((id_opcode == 7'b1010111) && (ifid_instr_q[14:12] == 3'b111) &&
                          (ifid_instr_q[31:30] == 2'b10));    // vsetvl
  assign fast_fp_rs3   = (id_opcode[6:4] == 3'b100) && (id_opcode[1:0] == 2'b11);  // MADD..NMADD
  assign fast_fp_rs1   = (id_opcode == 7'b1010011) ||  // OP-FP
                         fast_fp_rs3 ||
                         ((id_opcode == 7'b1010111) && (ifid_instr_q[14:12] == 3'b101));  // OPFVF
  assign fast_fp_rs2   = (id_opcode == 7'b1010011) ||  // OP-FP
                         fast_fp_rs3 ||
                         ((id_opcode == 7'b0100111) && (ifid_instr_q[14:13] == 2'b01));   // FSW/FSD
  assign stall = lu_stall || csr_stall;
  assign lu_stall_orig = idex_valid_q && idex_ctrl_q.mem_read &&
                 !idex_exc_q && ifid_valid_q && !ifid_exc_q &&
                 ((!idex_ctrl_q.fp_rd && (idex_rd_q != 5'd0) &&
                   ((id_uses_rs1 && (idex_rd_q == id_rs1)) ||
                    (id_uses_rs2 && (idex_rd_q == id_rs2)))) ||
                  (idex_ctrl_q.fp_rd &&
                   ((id_ctrl.fp_rs1 && (idex_rd_q == id_rs1)) ||
                    (id_ctrl.fp_rs2 && (idex_rd_q == id_rs2)) ||
                    (id_ctrl.fp_op && id_ctrl.fpu_op >= 5'd12 &&
                     id_ctrl.fpu_op <= 5'd15 &&
                     (idex_rd_q == id_rs3)))));
  assign lu_stall = FPGA_TIMING
      ? (idex_valid_q && idex_ctrl_q.mem_read &&
         !idex_exc_q && ifid_valid_q && !ifid_exc_q &&
         ((!idex_ctrl_q.fp_rd && (idex_rd_q != 5'd0) &&
           ((id_uses_rs1 && (idex_rd_q == id_rs1)) ||
            (fast_uses_rs2 && (idex_rd_q == id_rs2)))) ||
          (idex_ctrl_q.fp_rd &&
           ((fast_fp_rs1 && (idex_rd_q == id_rs1)) ||
            (fast_fp_rs2 && (idex_rd_q == id_rs2)) ||
            (fast_fp_rs3 && (idex_rd_q == id_rs3))))))
      : lu_stall_orig;
`ifdef SYNTHESIS
  /* verilator lint_off UNUSEDSIGNAL */
  wire unused_lu_orig = lu_stall_orig;
  /* verilator lint_on UNUSEDSIGNAL */
`endif

  // ------------------------------------------------------------
  // EX stage
  // ------------------------------------------------------------
  logic [63:0] ex_rs1, ex_rs2;
  logic [63:0] alu_a, alu_b, alu_result, muldiv_result;
  logic [63:0] ex_result;
  logic        branch_taken;
  logic        ex_misalign, ex_illegal, fp_illegal;
  logic        ex_exc, ex_gva;
  logic [63:0] ex_cause, ex_tval, ex_gpa;
  logic        ex_ret, ex_serialize;

  // EX/MEM register
  logic        exmem_valid_q;
  logic [63:0] exmem_pc_q;
  /* verilator lint_off UNUSEDSIGNAL */
  slop_pkg::ctrl_t exmem_ctrl_q;
  /* verilator lint_on UNUSEDSIGNAL */
  logic [63:0] exmem_result_q;
  logic [63:0] exmem_addr_q;
  logic [63:0] exmem_store_data_q;
  logic          exmem_vm_q;        // vector mask-enable bit
  logic [4:0]    exmem_vs2_q;       // index group register (indexed LS)
  logic [63:0]   exmem_vec_stride_q; // stride scalar (strided LS)
  logic [2:0]    exmem_vec_nf_q;    // nf field (whole-register LS)
  logic [2:0]    exmem_vls_eew_q;
  logic          exmem_mem_op_q, exmem_vls_op_q, exmem_vls_idx_q, exmem_vls_nidx_q;
  logic          exmem_mem_sz8_q, exmem_vls_whole8_q;
  logic [4:0]  exmem_rd_q;
  logic        exmem_exc_q, exmem_gva_q;
  logic [63:0] exmem_cause_q, exmem_tval_q, exmem_gpa_q;

  // MEM/WB register
  logic        memwb_valid_q;
  logic [63:0] memwb_pc_q;
  logic [63:0] memwb_result_q;
  logic [4:0]  memwb_rd_q;
  logic        memwb_reg_write_q;
  logic        memwb_fp_write_q;
  logic        memwb_exc_q, memwb_gva_q;
  logic [63:0] memwb_cause_q, memwb_tval_q, memwb_gpa_q;

  logic        wb_write;
  // A vector arithmetic op holds EX (front stages frozen,
  // bubbles into EX/MEM) from the cycle it reaches EX until
  // the element-serial vector unit reports done; see the
  // vector datapath section below (vec_ex_stall is
  // forward-declared at the top of the module).
  assign wb_write = memwb_valid_q && memwb_reg_write_q && !memwb_exc_q;
  logic        wb_fp_write;
  assign wb_fp_write = memwb_valid_q && memwb_fp_write_q &&
                       !memwb_exc_q;
  assign trap_fire = memwb_valid_q && memwb_exc_q;
  assign trap_take = trap_fire && !trap_halt_i;
  assign freeze = trap_fire && trap_halt_i;
  assign trap_o = trap_fire;
  assign trap_cause_o = memwb_cause_q;
  assign trap_pc_o = memwb_pc_q;

  slop_regfile u_regfile (
      .clk_i     (clk_i),
      .we_i      (wb_write && !freeze),
      .waddr_i   (memwb_rd_q),
      .wdata_i   (memwb_result_q),
      .raddr_a_i (id_rs1),
      .rdata_a_o (rf_rs1),
      .raddr_b_i (id_rs2),
      .rdata_b_o (rf_rs2)
  );

  logic [63:0] frf_rs1, frf_rs2, frf_rs3;
  logic [63:0] id_frs1_val, id_frs2_val, id_frs3_val;
  slop_fpregfile u_fpregfile (
      .clk_i     (clk_i),
      .we_i      (wb_fp_write && !freeze),
      .waddr_i   (memwb_rd_q),
      .wdata_i   (memwb_result_q),
      .raddr1_i  (id_rs1),
      .raddr2_i  (id_rs2),
      .raddr3_i  (id_rs3),
      .rdata1_o  (frf_rs1),
      .rdata2_o  (frf_rs2),
      .rdata3_o  (frf_rs3)
  );
  assign id_frs1_val = (wb_fp_write && (memwb_rd_q == id_rs1))
                       ? memwb_result_q : frf_rs1;
  assign id_frs2_val = (wb_fp_write && (memwb_rd_q == id_rs2))
                       ? memwb_result_q : frf_rs2;
  assign id_frs3_val = (wb_fp_write && (memwb_rd_q == id_rs3))
                       ? memwb_result_q : frf_rs3;

  logic [63:0] ex_frs1, ex_frs2, ex_frs3;
  always_comb begin
    ex_frs1 = (idex_ffwd_m1_q && !exmem_exc_q) ? exmem_result_q :
              (idex_ffwd_w1_q && !memwb_exc_q) ? memwb_result_q : idex_frs1_q;
    ex_frs2 = (idex_ffwd_m2_q && !exmem_exc_q) ? exmem_result_q :
              (idex_ffwd_w2_q && !memwb_exc_q) ? memwb_result_q : idex_frs2_q;
    ex_frs3 = (idex_ffwd_m3_q && !exmem_exc_q) ? exmem_result_q :
              (idex_ffwd_w3_q && !memwb_exc_q) ? memwb_result_q : idex_frs3_q;
  end

  assign id_rs1_val = (wb_write && (memwb_rd_q != 5'd0) &&
                       (memwb_rd_q == id_rs1)) ? memwb_result_q : rf_rs1;
  assign id_rs2_val = (wb_write && (memwb_rd_q != 5'd0) &&
                       (memwb_rd_q == id_rs2)) ? memwb_result_q : rf_rs2;

`ifndef SYNTHESIS
  logic [63:0] ref_rs1, ref_rs2, ref_frs1, ref_frs2, ref_frs3;
  always_comb begin
    if (exmem_valid_q && exmem_ctrl_q.reg_write && !exmem_ctrl_q.mem_read &&
        !exmem_exc_q && (exmem_rd_q != 5'd0) && (exmem_rd_q == idex_rs1_addr_q))
      ref_rs1 = exmem_result_q;
    else if (wb_write && (memwb_rd_q != 5'd0) && (memwb_rd_q == idex_rs1_addr_q))
      ref_rs1 = memwb_result_q;
    else
      ref_rs1 = idex_rs1_q;

    if (exmem_valid_q && exmem_ctrl_q.reg_write && !exmem_ctrl_q.mem_read &&
        !exmem_exc_q && (exmem_rd_q != 5'd0) && (exmem_rd_q == idex_rs2_addr_q))
      ref_rs2 = exmem_result_q;
    else if (wb_write && (memwb_rd_q != 5'd0) && (memwb_rd_q == idex_rs2_addr_q))
      ref_rs2 = memwb_result_q;
    else
      ref_rs2 = idex_rs2_q;

    if (exmem_valid_q && exmem_ctrl_q.fp_rd && !exmem_ctrl_q.mem_read &&
        !exmem_exc_q && (exmem_rd_q == idex_rs1_addr_q))
      ref_frs1 = exmem_result_q;
    else if (wb_fp_write && (memwb_rd_q == idex_rs1_addr_q))
      ref_frs1 = memwb_result_q;
    else
      ref_frs1 = idex_frs1_q;

    if (exmem_valid_q && exmem_ctrl_q.fp_rd && !exmem_ctrl_q.mem_read &&
        !exmem_exc_q && (exmem_rd_q == idex_rs2_addr_q))
      ref_frs2 = exmem_result_q;
    else if (wb_fp_write && (memwb_rd_q == idex_rs2_addr_q))
      ref_frs2 = memwb_result_q;
    else
      ref_frs2 = idex_frs2_q;

    if (exmem_valid_q && exmem_ctrl_q.fp_rd && !exmem_ctrl_q.mem_read &&
        !exmem_exc_q && (exmem_rd_q == idex_rs3_addr_q))
      ref_frs3 = exmem_result_q;
    else if (wb_fp_write && (memwb_rd_q == idex_rs3_addr_q))
      ref_frs3 = memwb_result_q;
    else
      ref_frs3 = idex_frs3_q;
  end
`endif

  always_comb begin
    ex_rs1 = (idex_fwd_m1_q && !exmem_exc_q) ? exmem_result_q :
             (idex_fwd_w1_q && !memwb_exc_q) ? memwb_result_q : idex_rs1_q;
    ex_rs2 = (idex_fwd_m2_q && !exmem_exc_q) ? exmem_result_q :
             (idex_fwd_w2_q && !memwb_exc_q) ? memwb_result_q : idex_rs2_q;
  end

  assign alu_a = idex_ctrl_q.alu_a_pc ? idex_pc_q : ex_rs1;
  assign alu_b = idex_ctrl_q.alu_src_imm ? idex_imm_q : ex_rs2;

  slop_alu u_alu (
      .op_i      (idex_ctrl_q.alu_op),
      .word_op_i (idex_ctrl_q.word_op),
      .a_i       (alu_a),
      .b_i       (alu_b),
      .result_o  (alu_result)
  );

  logic [2:0]  csr_frm;
  logic [1:0]  csr_fs;
  logic [63:0] fpu_result;
  logic [4:0]  fpu_flags;
  logic [2:0]  fpu_rm;
  assign fpu_rm = (idex_ctrl_q.funct3 == 3'b111) ? csr_frm
                                                 : idex_ctrl_q.funct3;
  // ---- EX-stage multi-cycle units (generic handshake) ----
  // A unit with req && !done holds EX (ex_mc_busy): IF/ID/EX
  // keep their contents, a bubble enters EX/MEM, and older
  // instructions in MEM/WB drain normally. The result is
  // consumed (ack) on the cycle EX advances; a trap squashes
  // the unit (kill). See docs/CORE.md "EX-stage multi-cycle
  // units". A new unit adds its req && !done term to
  // ex_mc_busy and uses the same ack/kill.
  // M unit (slop_muldiv_mc): MUL* 3 EX cycles, DIV*/REM*
  // 2 (x/0, overflow) or 3..35 (operand-dependent).
  // FPGA_TIMING (#53): the requests drop ex_illegal. For an FP op it
  // equals fp_illegal and for an M op it is 0 (the CSR, system,
  // vector, FP and M decode classes are disjoint), but the netlist
  // form also carries the CSR checks and, through them, MEM's
  // exception/stall verdict into the FPU and M unit.
  logic bext_req, bext_done_q;
  logic [63:0] bext_raw;
  assign bext_req = FPGA_TIMING && idex_valid_q && idex_ctrl_q.bext && !idex_exc_q;
  assign fpu_req = idex_valid_q && idex_ctrl_q.fp_op && !idex_exc_q &&
                   !fp_illegal;
  assign muldiv_req = idex_valid_q && idex_ctrl_q.muldiv && !idex_exc_q;
  assign ex_mc_busy = (fpu_req && !fpu_done) ||
                      (muldiv_req && !muldiv_done) ||
                      (bext_req && !bext_done_q);
  // EX holds for a busy multi-cycle unit or the vector unit.
  // The vector unit keeps its own start/ack handshake. It and
  // a scalar FP op only ever serve the instruction in EX
  // (vector and FP-scalar decodes are disjoint), so the FPU is
  // free for the vector unit's FP sub-steps while it is busy
  // (asserted in simulation after vec_commit).
  // minstret counts in WB. A CSR access to it (or to mcountinhibit)
  // waits in EX until every older instruction has been counted.
  assign ex_ir_wait = idex_valid_q && idex_ctrl_q.csr && !idex_exc_q &&
                      ((idex_imm_q[11:0] == 12'hB02) || (idex_imm_q[11:0] == 12'hC02) ||
                       (idex_imm_q[11:0] == 12'h320)) &&
                      (exmem_valid_q || memwb_valid_q);
  logic ex_fence_wait, ex_csr_wait, ex_needs_res, ex_res_done_q, ex_res_hold;
  assign ex_fence_wait = FPGA_TIMING && idex_valid_q &&
                         (idex_ctrl_q.sfence || idex_ctrl_q.hfence) &&
                         !idex_exc_q && (exmem_valid_q || memwb_valid_q);
  assign ex_csr_wait   = FPGA_TIMING && idex_valid_q && idex_ctrl_q.csr &&
                         idex_csr_wr_intent_q && !idex_exc_q && exmem_valid_q;
  assign ex_needs_res  = FPGA_TIMING && idex_valid_q && !idex_exc_q &&
                         (idex_ctrl_q.branch || idex_ctrl_q.jal || idex_ctrl_q.jalr ||
                          idex_ctrl_q.mret   || idex_ctrl_q.sret || idex_ctrl_q.sfence ||
                          idex_ctrl_q.hfence || idex_fencei_q ||
                          (idex_ctrl_q.csr && idex_csr_wr_intent_q && idex_csr_fctx_q));
  assign ex_res_hold   = ex_needs_res && !ex_res_done_q;
  assign ex_hold       = vec_ex_stall || ex_mc_busy || ex_ir_wait ||
                         ex_fence_wait || ex_csr_wait || ex_res_hold;
  // EX contents move to EX/MEM this cycle.
  assign ex_advance = !trap_take && !freeze && !mem_stall && !ex_hold;

  // The vector unit runs its FP element sub-steps on this FPU
  // (vfpu_*): while the unit is busy the FPU serves only it
  // (no scalar FP op can be in EX then), and the vector unit
  // takes each result the cycle it completes.
  logic        vfpu_req, vfpu_fmt_d;
  logic [4:0]  vfpu_op;
  logic [2:0]  vfpu_rm;
  logic [63:0] vfpu_a, vfpu_b, vfpu_c;
  logic [1:0]  vfpu_aux;
  logic        vec_busy;
  slop_fpu #(.FPGA_TIMING(FPGA_TIMING)) u_fpu (
      .clk_i     (clk_i),
      .rst_ni    (rst_ni),
      .req_i     (vec_busy ? vfpu_req : fpu_req),
      .ack_i     (vec_busy || ex_advance),
      .kill_i    (trap_take),
      .done_o    (fpu_done),
      .op_i      (vec_busy ? vfpu_op : idex_ctrl_q.fpu_op),
      .fmt_d_i   (vec_busy ? vfpu_fmt_d : idex_ctrl_q.fmt_d),
      .rm_i      (vec_busy ? vfpu_rm : fpu_rm),
      .a_i       (vec_busy ? vfpu_a :
                  (idex_ctrl_q.fp_rs1 ? ex_frs1 : ex_rs1)),
      .b_i       (vec_busy ? vfpu_b : ex_frs2),
      .c_i       (vec_busy ? vfpu_c : ex_frs3),
      .aux_i     (vec_busy ? vfpu_aux : idex_ctrl_q.fpu_aux),
      .result_o  (fpu_result),
      .flags_o   (fpu_flags)
  );
  // FP instructions need FS != Off; dynamic rounding mode must
  // name a real mode (static bad rms are illegal at decode).
  assign fp_illegal = (idex_ctrl_q.fp && (csr_fs == 2'b00)) ||
                      (idex_ctrl_q.fp_rm &&
                       (idex_ctrl_q.funct3 == 3'b111) &&
                       (csr_frm > 3'd4));
  logic csr_fflags_we, fp_dirty_ex, fp_dirty_mem, fp_dirty;
  // !mem_exc on every EX-committed side effect: an older
  // instruction already carrying an exception in MEM must take
  // its trap before this instruction writes architectural state
  // (OpenSBI's mtvec restore right after a trapping CSR probe
  // otherwise beats the in-flight trap to the vector).
  // fpu_done: flags commit once, on the cycle the FP op leaves EX.
  assign csr_fflags_we = idex_valid_q && idex_ctrl_q.fp_op &&
                         !idex_exc_q && !ex_illegal && !trap_fire &&
                         !mem_exc && !mem_stall && fpu_done;
  assign fp_dirty_ex = (csr_fflags_we &&
                        (idex_ctrl_q.fp_rd || (fpu_flags != 5'd0))) ||
                       vec_fflags_we;
  assign fp_dirty_mem = exmem_valid_q && exmem_ctrl_q.fp_rd &&
                        exmem_ctrl_q.mem_read && !exmem_exc_q &&
                        !mem_exc && !mem_stall;
  assign fp_dirty = fp_dirty_ex || fp_dirty_mem;
  // The same load seen without the end-of-MEM verdict (registered
  // state only): a CSR op in EX commits only when the load leaves MEM
  // without a trap, and re-reads until then (#82).
  logic fp_load_pend;
  assign fp_load_pend = exmem_valid_q && exmem_ctrl_q.fp_rd &&
                        exmem_ctrl_q.mem_read && !exmem_exc_q;

  // Vector datapath: arithmetic/permutation/mask ops run in
  // the element-serial vector unit (slop_vec) while the
  // instruction holds EX. The unit starts only once every
  // older instruction is known not to trap (the same !mem_exc
  // / !mem_stall / !trap_fire gating as CSR writes) and no
  // vector load/store is in MEM, so its element-by-element
  // VRF writes are precise; front stages freeze and EX/MEM
  // takes bubbles until done, then the op leaves EX and its
  // CSR side effects (vxsat, fflags, vstart := 0, VS dirty)
  // commit in that cycle. Interrupts wait for the op to end
  // (they are injected in ID, which is frozen meanwhile).
  logic [1:0]    csr_vec_vs;
  /* verilator lint_off UNUSEDSIGNAL */  // vtype[62:8] read zero
  logic [63:0]   csr_vtype;
  /* verilator lint_on UNUSEDSIGNAL */
  logic [63:0]   csr_vl, csr_vstart, csr_vset_vl;
  logic [63:0]   vec_scalar;
  logic          vec_illegal, vec_illegal_raw, vec_align_bad;
  logic          vec_leg_req, vec_leg_done_q, vec_ill_q;
  logic          ex_vstart0_op;  // illegal when vstart != 0
  logic [2:0]    vec_wlmul;
  logic [63:0]   vset_avl, vset_vtype_raw, vec_vlmax;
  logic [1:0]    csr_vxrm;
  logic          vset_en, vec_sat;
  logic [4:0]    vec_fflags;
  logic          vec_unit_op, vec_done, vec_start, vec_commit;
  logic          vls_is;  // MEM holds a vector load/store
  assign vec_leg_req = FPGA_TIMING && idex_valid_q && !idex_exc_q &&
                       idex_ctrl_q.vec && !idex_ctrl_q.vset;
  if (FPGA_TIMING) begin : g_vec_leg
    always_ff @(posedge clk_i or negedge rst_ni) begin
      if (!rst_ni) begin
        vec_leg_done_q <= 1'b0;
        vec_ill_q      <= 1'b0;
      end else if (trap_take || !vec_leg_req || (vec_leg_done_q && ex_advance)) begin
        vec_leg_done_q <= 1'b0;
      end else if (!vec_leg_done_q && !vls_is) begin
        vec_leg_done_q <= 1'b1;
        vec_ill_q      <= vec_illegal_raw;
      end
    end
  end else begin : g_vec_leg_off
    assign vec_leg_done_q = 1'b1;
    assign vec_ill_q      = 1'b0;
  end
  // EX holds an instruction the vector unit executes.
  assign vec_unit_op = idex_valid_q && idex_ctrl_q.vec &&
                       !idex_ctrl_q.vset &&
                       !idex_ctrl_q.mem_read && !idex_ctrl_q.mem_write &&
                       !idex_exc_q && (!FPGA_TIMING || vec_leg_done_q) &&
                       !vec_illegal;
  assign vec_start = vec_unit_op && !vec_busy && !trap_fire &&
                     !mem_exc && !mem_stall && !vls_is;
  assign vec_ex_stall = (vec_leg_req && !vec_leg_done_q) ||
                        (vec_unit_op && !vec_done) ||
                        (idex_valid_q && !idex_exc_q && vls_is &&
                         (idex_ctrl_q.csr || idex_ctrl_q.vset ||
                          (!FPGA_TIMING && idex_ctrl_q.vec && ex_vstart0_op)));
  assign vec_commit = vec_unit_op && vec_done && !trap_fire &&
                      !mem_exc && !mem_stall;
`ifndef SYNTHESIS
  // The FPU, the M unit and the vector unit are never in
  // flight together: each serves only the instruction in EX
  // (fp_op, muldiv and vec decodes are disjoint) and returns to
  // idle when that instruction leaves EX or is killed.
  logic vec_busy_q;
  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) vec_busy_q <= 1'b0;
    else         vec_busy_q <= vec_busy;
  end
  // Checks are armed by the first reset edge: before reset the
  // state is arbitrary (e.g. under +verilator+rand+reset+2).
  logic chk_armed;
  initial chk_armed = 1'b0;
  always @(posedge clk_i or negedge rst_ni) if (!rst_ni) chk_armed <= 1'b1;
  always_ff @(posedge clk_i) if (chk_armed) begin
    if (vec_busy && fpu_req)
      $error("slop_core: FPU request while the vector unit is busy");
    if (fpu_req && vec_unit_op)
      $error("slop_core: FP and vector op in EX together");
    if (vec_busy && muldiv_req)
      $error("slop_core: M-unit request while the vector unit is busy");
    if (muldiv_req && (vec_unit_op || fpu_req))
      $error("slop_core: M-unit op in EX together with an FP/vector op");
    // Unit state (hierarchical, simulation only): a non-idle
    // unit means an operation is in flight or its result held.
    // The vector unit drives the FPU only while busy.
    if (!u_fpu.fpu_is_idle && muldiv_req)
      $error("slop_core: FPU in flight with the M unit");
    if (vfpu_req && !vec_busy)
      $error("slop_core: vector FPU request while the unit is idle");
    // The FPU is shared: a vector op starts only on an idle FPU,
    // the vector unit always takes its results (never HOLD), and
    // hands the FPU back idle when it finishes.
    if (vec_start && !u_fpu.fpu_is_idle)
      $error("slop_core: vector op starts with the FPU busy");
    if (vec_busy && u_fpu.fpu_is_hold)
      $error("slop_core: FPU parked in HOLD while the vector unit is busy");
    if (vec_busy_q && !vec_busy && !u_fpu.fpu_is_idle)
      $error("slop_core: vector unit finished with the FPU not idle");
    if (idex_valid_q && !idex_exc_q &&
        ((ex_rs1 != ref_rs1) || (ex_rs2 != ref_rs2) ||
         (ex_frs1 != ref_frs1) || (ex_frs2 != ref_frs2) || (ex_frs3 != ref_frs3)))
      $error("slop_core: registered EX forwarding disagrees with combinational ref");
    if (lu_stall_orig && id_ctrl.valid && !lu_stall)
      $error("slop_core: fast lu_stall missed a true load-use hazard");
  end
  // The multi-cycle M unit's state exists only with COMB = 0 (the
  // legacy single-cycle mode has none). S_IDLE is encoding 0 (the
  // enum item itself is not referenced: Verilator 5.020 fails on a
  // hierarchical enum-item reference inside a generate block).
  if (MuldivComb == 0) begin : g_md_inflight_chk
    always_ff @(posedge clk_i) begin
      if (chk_armed && (|u_muldiv.g_mc.state_q) &&
          (fpu_req || vec_busy || !u_fpu.fpu_is_idle))
        $error("slop_core: M unit in flight with the FPU/vector unit");
    end
  end
  // FPGA_TIMING (#53) step 1: the FP/M requests equal main's form,
  // and a CSR op whose read-only check saw the write intent without
  // csr_we leaves EX only ahead of an older trap (an exception in
  // MEM), which flushes it the next cycle.
  if (FPGA_TIMING) begin : g_fpga_req_chk
    logic csr_intent_only_q;
    always_ff @(posedge clk_i or negedge rst_ni) begin
      if (!rst_ni) csr_intent_only_q <= 1'b0;
      else csr_intent_only_q <= ex_advance && idex_valid_q &&
                                idex_ctrl_q.csr && !idex_exc_q &&
                                csr_wr_intent && !csr_we;
    end
    always_ff @(posedge clk_i) begin
      if (chk_armed &&
          ((fpu_req != (idex_valid_q && idex_ctrl_q.fp_op && !idex_exc_q &&
                        !ex_illegal)) ||
           (muldiv_req != (idex_valid_q && idex_ctrl_q.muldiv &&
                           !idex_exc_q && !ex_illegal))))
        $error("slop_core: FP/M request differs from the ex_illegal form");
      if (chk_armed && csr_intent_only_q && !trap_fire)
        $error("slop_core: CSR op left EX on its write intent without a trap");
    end
  end
`endif
  // FP vector ops accrue fflags and dirty FS on commit.
  assign vec_fflags_we = vec_commit &&
      (idex_ctrl_q.bext_op >= VOP_FBIN) &&
      (idex_ctrl_q.bext_op <= VOP_FMVFS);
  // VLMAX for the execution unit (same formula as the CSR
  // vset logic): group bits / SEW.
  always_comb begin
    logic [63:0] group_bits;
    unique case (csr_vtype[2:0])
      3'd1: group_bits = 64'd1024;
      3'd2: group_bits = 64'd2048;
      3'd3: group_bits = 64'd4096;
      3'd5: group_bits = 64'd64;
      3'd6: group_bits = 64'd128;
      3'd7: group_bits = 64'd256;
      default: group_bits = 64'd512;
    endcase
    vec_vlmax = group_bits >> (csr_vtype[5:3] + 3'd3);
  end
  // Per-class group geometry for legality and write width.
  // vmv.s.x / vmv.x.s / vcpop / vfirst touch one register or
  // a scalar, so group rules do not apply; vmv<nr>r.v copies
  // whole registers independent of vtype (legal even with
  // vill set) and is handled by its own alignment rule.
  logic ex_is_wide, ex_is_narrow, ex_is_mask_dest;
  logic signed [3:0] ex_lmul_log2, ex_vd_log2, ex_vs2_log2, ex_vs1_log2;
  assign ex_is_wide =
      ((idex_ctrl_q.bext_op >= VOP_WADD) &&
       (idex_ctrl_q.bext_op <= VOP_WMACCUS)) ||
      (idex_ctrl_q.bext_op == VOP_FBINW) ||
      (idex_ctrl_q.bext_op == VOP_FMACCW) ||
      ((idex_ctrl_q.bext_op == VOP_FCVT) &&
       (idex_imm_q[4:0] >= 5'd8) && (idex_imm_q[4:0] < 5'd16));
  assign ex_is_narrow =
      ((idex_ctrl_q.bext_op >= VOP_NSRL) &&
       (idex_ctrl_q.bext_op <= VOP_NCLIPU)) ||
      ((idex_ctrl_q.bext_op == VOP_FCVT) &&
       (idex_imm_q[4:0] >= 5'd16));
  assign ex_is_mask_dest = (idex_ctrl_q.bext_op == VOP_MADC) ||
      (idex_ctrl_q.bext_op == VOP_MSBC) ||
      ((idex_ctrl_q.bext_op >= VOP_CMPEQ) &&
       (idex_ctrl_q.bext_op <= VOP_CMPGT)) ||
      (idex_ctrl_q.bext_op == VOP_MLOG) ||
      (idex_ctrl_q.bext_op == VOP_MSBIT) ||
      (idex_ctrl_q.bext_op == VOP_FCMP);
  always_comb begin
    logic signed [3:0] mvr_log2;
    unique case (csr_vtype[2:0])
      3'd5: ex_lmul_log2 = -4'sd3;
      3'd6: ex_lmul_log2 = -4'sd2;
      3'd7: ex_lmul_log2 = -4'sd1;
      default: ex_lmul_log2 = 4'(signed'({1'b0, csr_vtype[2:0]}));
    endcase
    mvr_log2 = (idex_instr_q[19:15] == 5'd1) ? 4'sd1 :
               (idex_instr_q[19:15] == 5'd3) ? 4'sd2 :
               (idex_instr_q[19:15] == 5'd7) ? 4'sd3 : 4'sd0;
    if (idex_ctrl_q.bext_op == VOP_MVR) begin
      ex_vd_log2 = mvr_log2;
      ex_vs2_log2 = mvr_log2;
    end else if (ex_is_wide) begin
      ex_vd_log2 = ex_lmul_log2 + 4'sd1;
      ex_vs2_log2 = ((idex_ctrl_q.bext_op == VOP_WADDW) ||
                     (idex_ctrl_q.bext_op == VOP_WADDUW) ||
                     (idex_ctrl_q.bext_op == VOP_WSUBW) ||
                     (idex_ctrl_q.bext_op == VOP_WSUBUW) ||
                     ((idex_ctrl_q.bext_op == VOP_FBINW) &&
                      idex_imm_q[7]))
                    ? (ex_lmul_log2 + 4'sd1) : ex_lmul_log2;
    end else if (ex_is_narrow) begin
      ex_vd_log2 = ex_lmul_log2;
      ex_vs2_log2 = ex_lmul_log2 + 4'sd1;
    end else if (ex_is_mask_dest ||
                 (idex_ctrl_q.bext_op == VOP_RED) ||
                 (idex_ctrl_q.bext_op == VOP_WRED) ||
                 (idex_ctrl_q.bext_op == VOP_FRED) ||
                 (idex_ctrl_q.bext_op == VOP_FWRED)) begin
      ex_vd_log2 = -4'sd3;  // single register: no constraint
      // Mask-register sources (logicals, vmsbf family) are
      // single registers; data sources use the full group.
      ex_vs2_log2 = ((idex_ctrl_q.bext_op == VOP_MLOG) ||
                     (idex_ctrl_q.bext_op == VOP_MSBIT))
                    ? -4'sd3 : ex_lmul_log2;
    end else if (idex_ctrl_q.bext_op == VOP_IOTA) begin
      ex_vd_log2 = ex_lmul_log2;
      ex_vs2_log2 = -4'sd3;  // vs2 is a mask register
    end else if (idex_ctrl_q.bext_op == VOP_EXT) begin
      ex_vd_log2 = ex_lmul_log2;
      // imm[2:1]: 01=/8, 10=/4, 11=/2
      ex_vs2_log2 = ex_lmul_log2 -
                    (4'sd4 - 4'(signed'({2'b00, idex_imm_q[2:1]})));
    end else begin
      ex_vd_log2 = ex_lmul_log2;
      ex_vs2_log2 = ex_lmul_log2;
    end
    ex_vs1_log2 = (idex_ctrl_q.bext_op == VOP_GATHEREI16)
        ? (ex_lmul_log2 + 4'sd1 -
           4'(signed'({1'b0, csr_vtype[5:3]})))
        : ex_lmul_log2;
  end
  // RVV vector-scalar FP operand: with SEW=32 an f register that
  // does not hold a NaN-boxed single is read as the canonical NaN
  // (RVV 1.0 sec. 13 / "NaN boxing"), for every .vf form, including
  // the moves, merges and slides that bypass the FPU (vfmv.v.f,
  // vfmv.s.f, vfmerge.vfm, vfslide1up/down.vf).
  logic [63:0] vec_frs1;
  assign vec_frs1 = ((csr_vtype[5:3] == 3'd2) &&
                     (ex_frs1[63:32] != 32'hffff_ffff))
                    ? 64'hffff_ffff_7fc0_0000 : ex_frs1;
  // Register-number bits inside a group of 2^log2n registers
  // (none for a single register or a fractional group).
  function automatic logic [4:0] grp_mask(input logic signed [3:0] log2n);
    grp_mask = (log2n == 4'sd1) ? 5'b00001 :
               (log2n == 4'sd2) ? 5'b00011 :
               (log2n >= 4'sd3) ? 5'b00111 : 5'b00000;
  endfunction
  function automatic logic align_bad(
      input logic [4:0] regno, input logic signed [3:0] log2n);
    align_bad = |(regno & grp_mask(log2n));
  endfunction
  // viota.m: vs2 inside the vd group breaks the overlap rule
  // (RVV 1.0 sec. 15.8 / 5.2: reserved); trapped, as Spike does.
  // vd is LMUL-aligned here (else illegal anyway), so vs2 is in
  // the group iff it equals vd above the in-group bits.
  logic ex_iota_overlap;
  assign ex_iota_overlap = (idex_ctrl_q.bext_op == VOP_IOTA) &&
      (((idex_instr_q[24:20] ^ idex_rd_q) & ~grp_mask(ex_lmul_log2)) == 5'd0);
  // Instructions that raise illegal-instruction when vstart != 0
  // (RVV 1.0): reductions (sec. 14), vcpop.m, vfirst.m, vmsbf.m,
  // vmsif.m, vmsof.m (15.2-15.6), viota.m (15.8), vcompress.vm
  // (16.5). Held in EX while a vector load/store is in MEM (see
  // vec_ex_stall) so the check sees the vstart it leaves behind.
  assign ex_vstart0_op = (idex_ctrl_q.bext_op == VOP_RED) ||
      (idex_ctrl_q.bext_op == VOP_WRED) ||
      (idex_ctrl_q.bext_op == VOP_FRED) ||
      (idex_ctrl_q.bext_op == VOP_FWRED) ||
      (idex_ctrl_q.bext_op == VOP_CPOP) ||
      (idex_ctrl_q.bext_op == VOP_FIRST) ||
      (idex_ctrl_q.bext_op == VOP_MSBIT) ||
      (idex_ctrl_q.bext_op == VOP_IOTA) ||
      (idex_ctrl_q.bext_op == VOP_COMPRESS);
  assign vec_align_bad =
      (idex_ctrl_q.bext_op != VOP_MVSX) &&
      (idex_ctrl_q.bext_op != VOP_MVXS) &&
      (idex_ctrl_q.bext_op != VOP_FMVFS) &&
      (idex_ctrl_q.bext_op != VOP_CPOP) &&
      (idex_ctrl_q.bext_op != VOP_FIRST) &&
      !(idex_ctrl_q.mem_read || idex_ctrl_q.mem_write) &&
      (align_bad(idex_rd_q, ex_vd_log2) ||
       // vs2/vs1 group fields (vs1 only in VV form; the vs2
       // slot holds a stride/index group for LS, excluded)
       align_bad(idex_instr_q[24:20], ex_vs2_log2) ||
       ((idex_ctrl_q.fpu_aux == VFORM_VV) &&
        (idex_ctrl_q.bext_op != VOP_RED) &&
        (idex_ctrl_q.bext_op != VOP_WRED) &&
        (idex_ctrl_q.bext_op != VOP_FRED) &&
        (idex_ctrl_q.bext_op != VOP_FWRED) &&
        (idex_ctrl_q.bext_op != VOP_EXT) &&
        (idex_ctrl_q.bext_op != VOP_MSBIT) &&
        (idex_ctrl_q.bext_op != VOP_MLOG) &&
        (idex_ctrl_q.bext_op != VOP_COMPRESS) &&
        (idex_ctrl_q.bext_op != VOP_IOTA) &&
        // FCVT/FUNARY carry a sub-op in the vs1 field, not
        // a register group.
        (idex_ctrl_q.bext_op != VOP_FCVT) &&
        (idex_ctrl_q.bext_op != VOP_FUNARY) &&
        (idex_ctrl_q.bext_op != VOP_ID) &&
        (idex_ctrl_q.bext_op != VOP_MVR) &&
        align_bad(idex_instr_q[19:15], ex_vs1_log2)) ||
       // Masked destination may not overlap the v0 register,
       // except mask-register destinations (compares and
       // friends), which may write v0 under its own mask.
       (idex_ctrl_q.vec_rd && !idex_instr_q[25] &&
        !ex_is_mask_dest &&
        // Reductions write a single element and may target
        // v0 under a mask.
        (idex_ctrl_q.bext_op != VOP_RED) &&
        (idex_ctrl_q.bext_op != VOP_WRED) &&
        (idex_ctrl_q.bext_op != VOP_FRED) &&
        (idex_ctrl_q.bext_op != VOP_FWRED) &&
        (idex_ctrl_q.bext_op != VOP_ADC) &&
        (idex_ctrl_q.bext_op != VOP_SBC) &&
        (idex_ctrl_q.bext_op != VOP_MERGE) &&
        (idex_ctrl_q.bext_op != VOP_MADC) &&
        (idex_ctrl_q.bext_op != VOP_MSBC) &&
        (idex_rd_q < (5'd1 << ((ex_vd_log2 < 0) ? 3'd0
                                                : ex_vd_log2[2:0])))));
  // Widening needs SEW < ELEN and LMUL < 8; narrowing needs
  // 2*LMUL <= 8; extends need SEW >= 8*ratio.
  logic ex_vec_bad;
  assign ex_vec_bad =
      (ex_is_wide && ((csr_vtype[5:3] == 3'd3) ||
                      (ex_lmul_log2 == 4'sd3))) ||
      // Widening reductions: 2*SEW dest, any LMUL.
      (((idex_ctrl_q.bext_op == VOP_WRED) ||
        (idex_ctrl_q.bext_op == VOP_FWRED)) &&
       (csr_vtype[5:3] == 3'd3)) ||
      (ex_is_narrow && ((csr_vtype[5:3] == 3'd3) ||
                        (ex_lmul_log2 == 4'sd3))) ||
      ((idex_ctrl_q.bext_op == VOP_EXT) &&
       (4'(signed'({1'b0, csr_vtype[5:3]})) <
        (4'sd4 - 4'(signed'({2'b00, idex_imm_q[2:1]})))));
  // FP vector legality (stage 9): FS must be enabled, SEW
  // must name a supported FP width (32/64; no Zvfh/Zvfhmin),
  // and rounding forms need a legal dynamic frm. FPU op codes
  // ride in imm[4:0]: ADD/SUB/MUL/DIV are 0..3. At SEW=16 the
  // int16 <-> f32 conversions are defined by Zve32f/Zve64d
  // (their FP operand is EEW=32): vfwcvt.f.xu.v / f.x.v (sub-op
  // 10/11) and vfncvt.xu.f.w / x.f.w / rtz.xu.f.w / rtz.x.f.w
  // (16/17/22/23).
  logic ex_fp_vec, ex_fp_rounds, ex_fp_bad, ex_fp_cvt16;
  assign ex_fp_cvt16 = (csr_vtype[5:3] == 3'd1) &&
      (idex_ctrl_q.bext_op == VOP_FCVT) &&
      ((idex_imm_q[4:1] == 4'b0101) ||
       (idex_imm_q[4:1] == 4'b1000) ||
       (idex_imm_q[4:1] == 4'b1011));
  assign ex_fp_vec =
      ((idex_ctrl_q.bext_op >= VOP_FBIN) &&
       (idex_ctrl_q.bext_op <= VOP_FMVFS)) ||
      (idex_ctrl_q.vec && idex_ctrl_q.fp_rs1 &&
       !idex_ctrl_q.mem_read && !idex_ctrl_q.mem_write);
  assign ex_fp_rounds =
      (((idex_ctrl_q.bext_op == VOP_FBIN) ||
        (idex_ctrl_q.bext_op == VOP_FBINW)) &&
       (idex_imm_q[4:0] <= 5'd3)) ||
      (idex_ctrl_q.bext_op == VOP_FMACC) ||
      (idex_ctrl_q.bext_op == VOP_FMACCW) ||
      ((idex_ctrl_q.bext_op == VOP_FUNARY) &&
       (idex_imm_q[1:0] != 2'd1)) ||
      (((idex_ctrl_q.bext_op == VOP_FRED) ||
        (idex_ctrl_q.bext_op == VOP_FWRED)) &&
       (idex_imm_q[1:0] < 2'd2)) ||
      ((idex_ctrl_q.bext_op == VOP_FCVT) &&
       (idex_imm_q[2:0] < 3'd6));
  assign ex_fp_bad = ex_fp_vec &&
      ((csr_fs == 2'b00) || ((csr_vtype[5:3] < 3'd2) && !ex_fp_cvt16) ||
       (ex_fp_rounds && (csr_frm > 3'd4)));
  // vmv<nr>r.v register count (log2) for the vector unit.
  assign vec_wlmul = (idex_instr_q[19:15] == 5'd1) ? 3'd1 :
                     (idex_instr_q[19:15] == 5'd3) ? 3'd2 :
                     (idex_instr_q[19:15] == 5'd7) ? 3'd3 : 3'd0;
  // Vector LS legality in EX, by class (bext_op = VLS_*):
  // data EMUL in [1/8, 8] with group alignment; masked loads
  // may not overwrite v0. For indexed forms funct3 is the
  // index EEW and the data EEW is SEW; whole-register forms
  // align to the register count and must be unmasked.
  logic [2:0] ex_eew_code;
  logic signed [3:0] ex_emul_log2, ex_idx_emul_log2;
  logic ex_vls_bad;
  assign ex_eew_code = (idex_ctrl_q.funct3 == 3'b000) ? 3'd0 :
                       (idex_ctrl_q.funct3 == 3'b101) ? 3'd1 :
                       (idex_ctrl_q.funct3 == 3'b110) ? 3'd2 : 3'd3;
  always_comb begin
    ex_emul_log2 = (idex_ctrl_q.bext_op == VLS_INDEXED)
        ? ex_lmul_log2
        : (4'(signed'({1'b0, ex_eew_code})) -
           4'(signed'({1'b0, csr_vtype[5:3]})) + ex_lmul_log2);
    ex_idx_emul_log2 = 4'(signed'({1'b0, ex_eew_code})) -
                       4'(signed'({1'b0, csr_vtype[5:3]})) +
                       ex_lmul_log2;
  end
  always_comb begin
    logic signed [3:0] whole_log2;
    logic [2:0]        seg_emul_sh, idx_emul_sh;
    logic [6:0]        seg_span, idx_span, vd_end, vs2_end;
    logic              idx_seg_ovl;
    whole_log2  = (idex_instr_q[31:29] == 3'd1) ? 4'sd1 :
                  (idex_instr_q[31:29] == 3'd3) ? 4'sd2 :
                  (idex_instr_q[31:29] == 3'd7) ? 4'sd3 : 4'sd0;
    seg_emul_sh = (ex_emul_log2 < 0) ? 3'd0 : ex_emul_log2[2:0];
    idx_emul_sh = (ex_idx_emul_log2 < 0) ? 3'd0 : ex_idx_emul_log2[2:0];
    seg_span    = ({3'b0, idex_instr_q[31:29]} + 7'd1) << seg_emul_sh;
    idx_span    = 7'd1 << idx_emul_sh;
    vd_end      = {2'b0, idex_rd_q} + seg_span;
    vs2_end     = {2'b0, idex_instr_q[24:20]} + idx_span;
    idx_seg_ovl = ({2'b0, idex_rd_q} < vs2_end) &&
                  ({2'b0, idex_instr_q[24:20]} < vd_end);
    if (idex_ctrl_q.bext_op == VLS_MASK) begin
      ex_vls_bad = !idex_instr_q[25];  // vlm/vsm are unmasked-only
    end else if (idex_ctrl_q.bext_op == VLS_WHOLE) begin
      ex_vls_bad = !idex_instr_q[25] ||
                   align_bad(idex_rd_q, whole_log2);
    end else begin
      ex_vls_bad = (ex_emul_log2 > 4'sd3) ||
          (ex_emul_log2 < -4'sd3) ||
          // Segment span NFIELDS*EMUL must not exceed 8 regs or wrap v31->v0.
          ((idex_instr_q[31:29] != 3'd0) &&
           ((seg_span > 7'd8) || (vd_end > 7'd32))) ||
          align_bad(idex_rd_q, ex_emul_log2) ||
          ((idex_ctrl_q.bext_op == VLS_INDEXED) &&
           ((ex_idx_emul_log2 > 4'sd3) ||
            (ex_idx_emul_log2 < -4'sd3) ||
            align_bad(idex_instr_q[24:20], ex_idx_emul_log2) ||
            (idex_ctrl_q.mem_read && (idex_instr_q[31:29] != 3'd0) && idx_seg_ovl))) ||
          (idex_ctrl_q.mem_read && !idex_instr_q[25] &&
           (idex_rd_q < (5'd1 << seg_emul_sh)));
    end
  end
  assign vec_illegal_raw = idex_ctrl_q.vec &&
      ((csr_vec_vs == 2'b00) ||
       // vmv<nr>r.v and whole-register transfers are legal
       // even with vill set.
       (!idex_ctrl_q.vset && csr_vtype[63] &&
        (idex_ctrl_q.bext_op != VOP_MVR) &&
        (idex_ctrl_q.bext_op != VLS_WHOLE)) ||
       (!idex_ctrl_q.vset && vec_align_bad) ||
       (!idex_ctrl_q.vset && ex_vec_bad) ||
       (!idex_ctrl_q.vset && ex_fp_bad) ||
       (!idex_ctrl_q.vset && ex_iota_overlap) ||
       (!idex_ctrl_q.vset && ex_vstart0_op && (csr_vstart != 64'd0)) ||
       ((idex_ctrl_q.mem_read || idex_ctrl_q.mem_write) && ex_vls_bad));
  assign vec_illegal = FPGA_TIMING
      ? (idex_ctrl_q.vset ? (idex_ctrl_q.vec && (csr_vec_vs == 2'b00))
                          : (idex_ctrl_q.vec && vec_ill_q))
      : vec_illegal_raw;
  assign vset_avl = (idex_ctrl_q.fpu_aux == 2'd1)
      ? {59'd0, idex_instr_q[19:15]} : ex_rs1;
  assign vset_vtype_raw = (idex_ctrl_q.fpu_aux == 2'd0)
      ? {53'd0, idex_instr_q[30:20]} :
      (idex_ctrl_q.fpu_aux == 2'd1)
      ? {54'd0, idex_instr_q[29:20]} : ex_rs2;
  assign vset_en = idex_valid_q && idex_ctrl_q.vset && !idex_exc_q &&
                   !vec_illegal && !trap_fire && !mem_exc && !mem_stall &&
                   !vec_ex_stall;

  // Banked VRF: three synchronous-read word ports and one
  // byte-masked write port, owned by the MEM vector LS
  // sequencer while a vector load/store is in MEM and by the
  // vector unit otherwise (the unit never runs then).
  logic          vrf_re_a, vrf_re_b, vrf_re_c, vrf_we;
  logic [7:0]    vrf_ra_a, vrf_ra_b, vrf_ra_c, vrf_wa, vrf_wbe;
  logic [63:0]   vrf_rd_a, vrf_rd_b, vrf_rd_c, vrf_wd;
  logic [511:0]  vec_v0;
  logic          vu_re_a, vu_re_b, vu_re_c, vu_we;
  logic          vu_ld_a, vu_ld_b, vu_ld_c;
  logic [7:0]    vu_ra_a, vu_ra_b, vu_ra_c, vu_wa, vu_wbe;
  logic [63:0]   vu_wd;
  logic          vls_re_a, vls_re_c, vls_vrf_we;
  logic [7:0]    vls_ra_a, vls_ra_c, vls_vrf_wa, vls_vrf_wbe;
  logic [63:0]   vls_vrf_wd;
  assign vrf_re_a = vls_is ? vls_re_a : vu_re_a;
  assign vrf_ra_a = vls_is ? vls_ra_a : vu_ra_a;
  assign vrf_re_b = vls_is ? 1'b0 : vu_re_b;
  assign vrf_ra_b = vu_ra_b;
  assign vrf_re_c = vls_is ? vls_re_c : vu_re_c;
  assign vrf_ra_c = vls_is ? vls_ra_c : vu_ra_c;
  assign vrf_we = vls_is ? vls_vrf_we : vu_we;
  assign vrf_wa = vls_is ? vls_vrf_wa : vu_wa;
  assign vrf_wbe = vls_is ? vls_vrf_wbe : vu_wbe;
  assign vrf_wd = vls_is ? vls_vrf_wd : vu_wd;
  // VRF output-register loads (VRF_OREG): the LS sequencer never
  // stalls a word in flight (it waits in VLS_RW), so it loads every
  // cycle; the vector unit drives its own.

  slop_vregfile u_vregfile (
      .clk_i     (clk_i),
      .re_a_i    (vrf_re_a),
      .raddr_a_i (vrf_ra_a),
      .rdata_a_o (vrf_rd_a),
      .re_b_i    (vrf_re_b),
      .raddr_b_i (vrf_ra_b),
      .rdata_b_o (vrf_rd_b),
      .re_c_i    (vrf_re_c),
      .raddr_c_i (vrf_ra_c),
      .rdata_c_o (vrf_rd_c),
      .ld_a_i    (vls_is || vu_ld_a),
      .ld_b_i    (vls_is || vu_ld_b),
      .ld_c_i    (vls_is || vu_ld_c),
      .v0_o      (vec_v0),
      .we_i      (vrf_we),
      .waddr_i   (vrf_wa),
      .wbe_i     (vrf_wbe),
      .wdata_i   (vrf_wd)
  );

  slop_vec u_vec (
      .clk_i     (clk_i),
      .rst_ni    (rst_ni),
      .kill_i    (trap_take),
      .start_i   (vec_start),
      .ack_i     (!freeze && !mem_stall),
      .op_i      (idex_ctrl_q.bext_op),
      .form_i    (idex_ctrl_q.fpu_aux),
      .sew_i     (csr_vtype[5:3]),
      .vl_i      (csr_vl),
      .vstart_i  (csr_vstart),
      .vlmax_i   (vec_vlmax),
      .vta_i     (csr_vtype[6]),
      .vma_i     (csr_vtype[7]),
      .vm_i      (idex_instr_q[25]),
      .vs2_i     (idex_instr_q[24:20]),
      .vs1_i     (idex_instr_q[19:15]),
      .vd_i      (idex_rd_q),
      .nreg_i    (4'd1 << vec_wlmul),
      // FP vector .vf forms read the scalar from the FP
      // register file (NaN-box checked, vec_frs1); integer
      // .vx forms use the GPR value.
      .scalar_i  (idex_ctrl_q.fp_rs1 ? vec_frs1 : ex_rs1),
      .imm_i     (idex_imm_q),
      .vxrm_i    (csr_vxrm),
      .frm_i     (csr_frm),
      .ld_a_o    (vu_ld_a),
      .ld_b_o    (vu_ld_b),
      .ld_c_o    (vu_ld_c),
      .re_a_o    (vu_re_a),
      .raddr_a_o (vu_ra_a),
      .rdata_a_i (vrf_rd_a),
      .re_b_o    (vu_re_b),
      .raddr_b_o (vu_ra_b),
      .rdata_b_i (vrf_rd_b),
      .re_c_o    (vu_re_c),
      .raddr_c_o (vu_ra_c),
      .rdata_c_i (vrf_rd_c),
      .v0_i      (vec_v0),
      .we_o      (vu_we),
      .waddr_o   (vu_wa),
      .wbe_o     (vu_wbe),
      .wdata_o   (vu_wd),
      .busy_o    (vec_busy),
      .done_o    (vec_done),
      .scalar_o  (vec_scalar),
      .sat_o     (vec_sat),
      .fflags_o  (vec_fflags),
      .fpu_req_o    (vfpu_req),
      .fpu_op_o     (vfpu_op),
      .fpu_fmt_d_o  (vfpu_fmt_d),
      .fpu_rm_o     (vfpu_rm),
      .fpu_a_o      (vfpu_a),
      .fpu_b_o      (vfpu_b),
      .fpu_c_o      (vfpu_c),
      .fpu_aux_o    (vfpu_aux),
      .fpu_done_i   (fpu_done),
      .fpu_result_i (fpu_result),
      .fpu_flags_i  (fpu_flags)
  );

  logic [63:0] bext_result, bext_a_in, bext_b_in;
  if (FPGA_TIMING) begin : g_bext_mc
    logic [1:0]  bext_st_q;
    logic [63:0] bext_a_q, bext_b_q, bext_res_q;
    always_ff @(posedge clk_i or negedge rst_ni) begin
      if (!rst_ni) begin
        bext_st_q <= 2'd0;
      end else if (trap_take || !bext_req || ((bext_st_q == 2'd3) && ex_advance)) begin
        bext_st_q <= 2'd0;
      end else if (bext_st_q != 2'd3) begin
        bext_st_q <= bext_st_q + 2'd1;
      end
    end
    always_ff @(posedge clk_i) begin
      if (bext_st_q == 2'd0) begin
        bext_a_q <= ex_rs1;
        bext_b_q <= idex_ctrl_q.alu_src_imm ? idex_imm_q : ex_rs2;
      end
      if (bext_st_q == 2'd2) begin
        bext_res_q <= bext_raw;
      end
    end
    assign bext_a_in   = bext_a_q;
    assign bext_b_in   = bext_b_q;
    assign bext_done_q = (bext_st_q == 2'd3);
    assign bext_result = bext_res_q;
  end else begin : g_bext_comb
    assign bext_a_in   = ex_rs1;
    assign bext_b_in   = idex_ctrl_q.alu_src_imm ? idex_imm_q : ex_rs2;
    assign bext_done_q = 1'b0;
    assign bext_result = bext_raw;
  end
  slop_bext #(.PIPELINED(FPGA_TIMING)) u_bext (
      .clk_i     (clk_i),
      .op_i      (idex_ctrl_q.bext_op[5:0]),
      .a_i       (bext_a_in),
      .b_i       (bext_b_in),
      .result_o  (bext_raw)
  );

  // Multi-cycle M unit on the generic EX handshake (see
  // ex_mc_busy above); operands are sampled when it accepts.
  slop_muldiv_mc #(.COMB(MuldivComb)) u_muldiv (
      .clk_i     (clk_i),
      .rst_ni    (rst_ni),
      .req_i     (muldiv_req),
      .ack_i     (ex_advance),
      .kill_i    (trap_take),
      .funct3_i  (idex_ctrl_q.funct3),
      .word_op_i (idex_ctrl_q.word_op),
      .a_i       (ex_rs1),
      .b_i       (ex_rs2),
      .done_o    (muldiv_done),
      .result_o  (muldiv_result)
  );

  // CSR execution in EX.
  assign csr_addr = idex_imm_q[11:0];
  assign csr_src = idex_ctrl_q.csr_imm ? {59'd0, idex_rs1_addr_q} : ex_rs1;
  always_comb begin
    unique case (idex_ctrl_q.funct3[1:0])
      2'b01:   csr_wdata = csr_src;                       // CSRRW(I)
      2'b10:   csr_wdata = csr_rmw_rdata | csr_src;       // CSRRS(I)
      default: csr_wdata = csr_rmw_rdata & ~csr_src;      // CSRRC(I)
    endcase
  end
  // !mem_stall: a CSR write must not commit while an older
  // instruction is parked in MEM (it could still page-fault).
  assign csr_wr_intent = FPGA_TIMING ? idex_csr_wr_intent_q
                                     : ((idex_ctrl_q.funct3[1:0] == 2'b01) ||
                                        (idex_rs1_addr_q != 5'd0));
  // Under FPGA_TIMING, ex_csr_wait drains exmem_valid_q before csr_we,
  // so mem_stall and mem_exc are guaranteed 0 when csr_we asserts.
  assign csr_we = idex_valid_q && idex_ctrl_q.csr && !idex_exc_q &&
                  !trap_fire && !ex_hold && csr_wr_intent &&
                  (FPGA_TIMING ? !exmem_valid_q : (!mem_exc && !mem_stall));
  assign ex_csr_write = idex_valid_q && idex_ctrl_q.csr && !idex_exc_q &&
                        csr_wr_intent;
  assign sfence_fire = idex_valid_q &&
                       (idex_ctrl_q.sfence || idex_ctrl_q.hfence) &&
                       !idex_exc_q && !sys_illegal && !ex_res_hold &&
                       (FPGA_TIMING ? !(exmem_valid_q || memwb_valid_q) : !mem_stall);
  assign sys_op = idex_ctrl_q.mret   ? 3'd1 :
                  idex_ctrl_q.sret   ? 3'd2 :
                  idex_ctrl_q.wfi    ? 3'd3 :
                  idex_ctrl_q.sfence ? 3'd4 :
                  idex_ctrl_q.hfence ? (idex_ctrl_q.hfence_gvma ? 3'd6 : 3'd5) :
                  idex_ctrl_q.hlv    ? 3'd7 : 3'd0;
  assign ex_ret = idex_valid_q && (idex_ctrl_q.mret || idex_ctrl_q.sret) &&
                  !idex_exc_q && !sys_illegal;
  logic ex_fencei;
  assign ex_fencei = idex_valid_q && !idex_exc_q &&
                     (FPGA_TIMING ? idex_fencei_q
                                  : (!idex_rvc_q &&
                                     (idex_instr_q[6:0] == 7'b0001111) &&
                                     (idex_instr_q[14:12] == 3'b001)));
  assign csr_fetch_ctx = FPGA_TIMING ? idex_csr_fctx_q
                                     : ((idex_imm_q[11:0] == 12'h180) ||
                                        (idex_imm_q[11:0] == 12'h280) ||
                                        (idex_imm_q[11:0] == 12'h680) ||
                                        (idex_imm_q[11:7] == 5'b00111));
  // SFENCE/HFENCE, FENCE.I, xRET, and translation/PMP CSR writes
  // serialize: redirect to the next instruction and flush IF/ID.
  assign ex_serialize = ex_ret || ex_fencei ||
                        (ex_csr_write && csr_fetch_ctx && !csr_illegal) ||
                        (idex_valid_q &&
                         (idex_ctrl_q.sfence || idex_ctrl_q.hfence) &&
                         !idex_exc_q && !sys_illegal);
  assign ex_illegal = (idex_ctrl_q.csr ? csr_illegal :
                      ((idex_ctrl_q.mret || idex_ctrl_q.sret ||
                        idex_ctrl_q.wfi || idex_ctrl_q.sfence ||
                        idex_ctrl_q.hfence || idex_ctrl_q.hlv) && sys_illegal)) ||
                      fp_illegal || vec_illegal;

  always_comb begin
    if (idex_ctrl_q.jal || idex_ctrl_q.jalr) ex_result = idex_link_q;
    else if (idex_ctrl_q.vset)               ex_result = csr_vset_vl;
    else if (idex_ctrl_q.vec)                ex_result = vec_scalar;
    else if (idex_ctrl_q.csr)                ex_result = csr_rdata;
    else if (idex_ctrl_q.muldiv)             ex_result = muldiv_result;
    else if (idex_ctrl_q.fp_op)              ex_result = fpu_result;
    else if (idex_ctrl_q.bext)               ex_result = bext_result;
    else                                     ex_result = alu_result;
  end

  logic branch_taken_raw;
  always_comb begin
    unique case (idex_ctrl_q.funct3)
      3'b000:  branch_taken_raw = (ex_rs1 == ex_rs2);
      3'b001:  branch_taken_raw = (ex_rs1 != ex_rs2);
      3'b100:  branch_taken_raw = ($signed(ex_rs1) < $signed(ex_rs2));
      3'b101:  branch_taken_raw = ($signed(ex_rs1) >= $signed(ex_rs2));
      3'b110:  branch_taken_raw = (ex_rs1 < ex_rs2);
      3'b111:  branch_taken_raw = (ex_rs1 >= ex_rs2);
      default: branch_taken_raw = 1'b0;
    endcase
  end

  logic        jump_misalign, ex_taken, ex_mispredict;
  logic [63:0] jalr_target, redirect_pc_raw;
  assign jalr_target   = (ex_rs1 + idex_imm_q) & ~64'd1;
  assign ex_taken      = idex_ctrl_q.jal || idex_ctrl_q.jalr ||
                         (idex_ctrl_q.branch && branch_taken_raw);
  assign ex_mispredict = (ex_taken != idex_pred_q) ||
                         (idex_ctrl_q.jalr && (jalr_target != idex_ptgt_q));
  always_comb begin
    if (ex_ret)                  redirect_pc_raw = xret_pc;
    else if (idex_ctrl_q.sfence || idex_ctrl_q.hfence || ex_fencei || idex_ctrl_q.csr)
                                 redirect_pc_raw = idex_link_q;
    else if (idex_ctrl_q.jalr)   redirect_pc_raw = jalr_target;
    else if (idex_ctrl_q.branch && !branch_taken_raw)
                                 redirect_pc_raw = idex_link_q;
    else                         redirect_pc_raw = idex_pc_q + idex_imm_q;
  end

  if (FPGA_TIMING) begin : g_ex_res_mc
    logic        ex_br_taken_q, ex_flush_q;
    logic [63:0] ex_redir_pc_q;
    always_ff @(posedge clk_i or negedge rst_ni) begin
      if (!rst_ni) begin
        ex_res_done_q <= 1'b0;
      end else if (trap_take || !ex_needs_res || (ex_res_done_q && ex_advance)) begin
        ex_res_done_q <= 1'b0;
      end else if (!freeze && !mem_stall && !ex_ir_wait && !ex_fence_wait && !ex_csr_wait) begin
        ex_res_done_q <= 1'b1;
      end
    end
    always_ff @(posedge clk_i) begin
      if (!ex_res_done_q && !freeze && !mem_stall && !ex_ir_wait && !ex_fence_wait && !ex_csr_wait) begin
        ex_br_taken_q <= branch_taken_raw;
        ex_redir_pc_q <= redirect_pc_raw;
        ex_flush_q    <= !ex_illegal && (ex_mispredict || ex_serialize);
      end
    end
    // With IALIGN=16, branch/JAL immediates are even and JALR clears bit 0.
    assign jump_misalign = 1'b0;
    assign branch_taken  = ex_br_taken_q;
    assign redirect_pc   = ex_redir_pc_q;
    assign flush         = ex_res_done_q && ex_flush_q && !ex_hold;
  end else begin : g_ex_res_comb
    assign ex_res_done_q = 1'b0;
    assign branch_taken  = branch_taken_raw;
    assign redirect_pc   = redirect_pc_raw;
    assign jump_misalign = idex_valid_q && !idex_exc_q && !ex_illegal &&
        (idex_ctrl_q.jal || idex_ctrl_q.jalr ||
         (idex_ctrl_q.branch && branch_taken)) && redirect_pc[0];
    assign flush         = idex_valid_q && !idex_exc_q && !ex_illegal && !ex_hold &&
                           !jump_misalign && (ex_mispredict || ex_serialize);
  end

  logic [2:0] ex_agu_low3;
  assign ex_agu_low3 = ex_rs1[2:0] + idex_imm_q[2:0];
  always_comb begin
    ex_misalign = 1'b0;
    // Vector LS alignment is checked per element in MEM
    // (masked-off and vl=0 forms access nothing).
    if ((idex_ctrl_q.mem_read || idex_ctrl_q.mem_write) &&
        !idex_ctrl_q.vec) begin
      unique case (idex_ctrl_q.funct3[1:0])
        2'b01:   ex_misalign = ex_agu_low3[0];
        2'b10:   ex_misalign = |ex_agu_low3[1:0];
        2'b11:   ex_misalign = |ex_agu_low3[2:0];
        default: ex_misalign = 1'b0;
      endcase
    end
  end

  always_comb begin
    ex_gpa = idex_gpa_q;
    ex_gva = 1'b0;
    if (idex_exc_q) begin
      ex_exc = idex_valid_q;
      ex_cause = idex_cause_q;
      ex_tval = idex_tval_q;
    end else if (ex_illegal) begin
      ex_gpa = 64'd0;
      ex_exc = idex_valid_q;
      ex_cause = csr_virt_inst ? 64'd22 : CAUSE_ILLEGAL_INSTR;
      ex_tval = {32'd0, idex_instr_q};
    end else if (jump_misalign) begin
      ex_exc = 1'b1;
      ex_cause = 64'd0;  // instruction address misaligned
      ex_tval = redirect_pc;
    end else if (ex_misalign) begin
      ex_exc = idex_valid_q;
      ex_gva = idex_valid_q && idex_ctrl_q.hlv;
      ex_cause = idex_ctrl_q.mem_write ? CAUSE_STORE_MISALIGN
                                       : CAUSE_LOAD_MISALIGN;
      ex_tval = alu_result;
    end else begin
      ex_exc = 1'b0;
      ex_cause = 64'd0;
      ex_tval = 64'd0;
    end
  end

  // ------------------------------------------------------------
  // MEM stage
  // ------------------------------------------------------------
  logic [63:0] load_data;
  logic [63:0] mem_result;
  logic        data_access, data_xlate, mem_uses_port;
  logic        mem_pmp_fault, mem_trans_fault;
  logic        mem_gva;
  logic [63:0] mem_cause, mem_tval, mem_gpa;
  // Effective data-translation context in MEM. HLV/HSV run
  // as VS/VU (hstatus.SPVP) under vsatp + hgatp regardless of
  // the executing mode; MPRV does not affect them.
  logic [1:0]  eff_priv_mem;
  logic        eff_virt_mem;
  logic [63:0] d_satp_mux;
  logic        mmu_sum, mmu_mxr;
  assign eff_priv_mem = exmem_ctrl_q.hlv
      ? (csr_spvp ? 2'b01 : 2'b00) : eff_priv_data;
  assign eff_virt_mem = exmem_ctrl_q.hlv ? 1'b1 : dvirt;
  assign d_satp_mux = exmem_ctrl_q.hlv ? csr_vsatp : csr_satp;
  assign mmu_sum = exmem_ctrl_q.hlv ? csr_vs_sum : csr_sum;
  assign mmu_mxr = exmem_ctrl_q.hlv
      ? (csr_vs_mxr || csr_hs_mxr) : csr_mxr;

  // ---- Vector load/store sequencer (MEM) ----
  // All classes (unit-stride, strided, indexed, segment,
  // whole-register, mask, fault-only-first) step one element
  // (one field of a segment) at a time through the existing
  // MMU/PMP/data-port path, with no register-group snapshots:
  // index and store-data elements are read from the VRF word
  // ports in an RD cycle, the access happens in an ACC cycle
  // (held across translation misses), and each completed
  // load element is written straight back to the VRF with
  // byte enables. Segment loads buffer the fields of one
  // element and write them out after the last field, so a
  // fault never leaves a partial segment. Element addresses
  // advance by accumulation (no address multiplier); the
  // loop always starts at element 0 and skips elements below
  // vstart (and masked-off elements) at one cycle each,
  // without an access. On a fault the elements before it
  // are committed and vstart is set to the faulting index
  // (resumable traps); fault-only-first loads instead trim
  // vl and do not trap unless element 0 itself faults
  // (RVV 1.0 7.7). Whole-register transfers iterate bytes;
  // their vstart (in encoded-EEW elements) is scaled to
  // bytes on entry and back to elements on a fault.
  // VLS_RW (VRF_OREG only): the cycle between an element's VRF
  // read in VLS_RD and its use in VLS_ACC (two-cycle VRF reads).
  localparam logic [2:0] VLS_RD = 3'd0, VLS_ACC = 3'd1, VLS_WO = 3'd2,
                         VLS_RW = 3'd3, VLS_IDX = 3'd4, VLS_END = 3'd5;
  logic        vls_done, vls_elem_done;
  logic        vls_whole, vls_strided, vls_indexed, vls_ff, vls_maskls;
  logic        vls_started_q;
  logic [2:0]  vls_ph_q, vls_ph;
  logic [9:0]  vls_i_q, vls_i, vls_vl10, vls_vl10_q, vls_start10, vls_start10_q;
  logic [2:0]  vls_f_q, vls_f;
  logic [63:0] vls_ea_q, vls_ea, vls_fva_q, vls_fva, vls_idx_va_q;
  logic [63:0] vls_cur, vls_index, vls_sdata, vls_step;
  logic [63:0] vls_vl_eff, vls_start_eff;
  logic        vls_vm_eff, vls_misalign, vls_ff_trim;
  logic        vls_in_range, vls_act, vls_last_field;
  logic [2:0]  vls_eew_code, vls_idx_eew;
  logic [63:0] vls_seg_q [8];
  assign vls_is = exmem_valid_q && !exmem_exc_q && exmem_vls_op_q;
  assign vls_whole = exmem_ctrl_q.bext_op == VLS_WHOLE;
  assign vls_strided = exmem_ctrl_q.bext_op == VLS_STRIDED;
  assign vls_indexed = exmem_ctrl_q.bext_op == VLS_INDEXED;
  assign vls_ff = exmem_ctrl_q.bext_op == VLS_FF;
  assign vls_maskls = exmem_ctrl_q.bext_op == VLS_MASK;
  assign vls_idx_eew = (exmem_ctrl_q.funct3 == 3'b000) ? 3'd0 :
                       (exmem_ctrl_q.funct3 == 3'b101) ? 3'd1 :
                       (exmem_ctrl_q.funct3 == 3'b110) ? 3'd2 : 3'd3;
  // Data EEW: bytes for whole-register, SEW for indexed.
  assign vls_eew_code = exmem_vls_eew_q;
  assign vls_vl_eff = vls_whole
      ? {54'd0, ({1'b0, exmem_vec_nf_q} + 4'd1), 6'd0}
      : vls_maskls ? ((csr_vl + 64'd7) >> 3) : csr_vl;
  // Whole-register transfers iterate bytes; vstart counts
  // elements of the encoded EEW, so it is scaled to bytes.
  assign vls_start_eff = !vls_whole ? csr_vstart :
      (csr_vstart >= 64'd512) ? 64'd512 : (csr_vstart << vls_idx_eew);
  assign vls_vm_eff = (vls_whole || vls_maskls) ? 1'b1 : exmem_vm_q;
  assign vls_vl10 = (vls_vl_eff > 64'd512) ? 10'd512 : vls_vl_eff[9:0];
  assign vls_start10 = (vls_start_eff > 64'd512) ? 10'd512
                                                 : vls_start_eff[9:0];
  // Effective sequencer state (initial values before the
  // first cycle of an instruction).
  assign vls_ph = vls_started_q ? vls_ph_q : VLS_RD;
  assign vls_i = vls_started_q ? vls_i_q : 10'd0;
  assign vls_f = vls_started_q ? vls_f_q : 3'd0;
  assign vls_ea = vls_started_q ? vls_ea_q : exmem_addr_q;
  assign vls_fva = vls_started_q ? vls_fva_q : exmem_addr_q;
  assign vls_cur = {54'd0, vls_i};
  logic [63:0] ex_vl_next, ex_vls_vl_eff, ex_vstart_next, ex_vls_start_eff;
  logic [9:0]  ex_vls_vl10, ex_vls_start10;
  logic [2:0]  ex_vls_idx_eew, ex_vls_eew_code;
  assign ex_vls_idx_eew = (idex_ctrl_q.funct3 == 3'b000) ? 3'd0 :
                          (idex_ctrl_q.funct3 == 3'b101) ? 3'd1 :
                          (idex_ctrl_q.funct3 == 3'b110) ? 3'd2 : 3'd3;
  assign ex_vls_eew_code = (idex_ctrl_q.bext_op == VLS_WHOLE) ? 3'd0 :
                           (idex_ctrl_q.bext_op == VLS_INDEXED) ? csr_vtype[5:3] :
                           ex_vls_idx_eew;
  // Under FPGA_TIMING, g_vec_leg holds younger vector ops behind vls_is,
  // so vls_ff_trim is always 0 when a VLS op advances to EX/MEM.
  assign ex_vl_next = (!FPGA_TIMING && vls_ff_trim && !trap_fire) ? vls_cur : csr_vl;
  assign ex_vls_vl_eff = (idex_ctrl_q.bext_op == VLS_WHOLE)
      ? {54'd0, ({1'b0, idex_instr_q[31:29]} + 4'd1), 6'd0}
      : (idex_ctrl_q.bext_op == VLS_MASK) ? ((ex_vl_next + 64'd7) >> 3) : ex_vl_next;
  assign ex_vls_vl10 = (ex_vls_vl_eff > 64'd512) ? 10'd512 : ex_vls_vl_eff[9:0];
  assign ex_vstart_next = vls_is ? 64'd0 : csr_vstart;
  assign ex_vls_start_eff = (idex_ctrl_q.bext_op != VLS_WHOLE) ? ex_vstart_next :
      (ex_vstart_next >= 64'd512) ? 64'd512 : (ex_vstart_next << ex_vls_idx_eew);
  assign ex_vls_start10 = (ex_vls_start_eff > 64'd512) ? 10'd512 : ex_vls_start_eff[9:0];
`ifndef SYNTHESIS
  /* verilator lint_off UNUSEDSIGNAL */
  wire unused_vls_vl10 = ^vls_vl10 ^ (^vls_start10);
  /* verilator lint_on UNUSEDSIGNAL */
  a_vls_vl10: assert property (@(posedge clk_i) disable iff (!chk_armed)
      vls_is |-> (vls_vl10_q == vls_vl10))
    else $error("slop_core: registered vls_vl10_q disagrees with vls_vl10");
  a_vls_start10: assert property (@(posedge clk_i) disable iff (!chk_armed)
      (vls_is && !trap_fire) |-> (vls_start10_q == vls_start10))
    else $error("slop_core: registered vls_start10_q disagrees with vls_start10");
`else
  /* verilator lint_off UNUSEDSIGNAL */
  wire unused_vls_vl10 = ^vls_vl10 ^ (^vls_start10);
  /* verilator lint_on UNUSEDSIGNAL */
`endif
  assign vls_in_range = vls_i < vls_vl10_q;
  assign vls_act = vls_in_range && (vls_i >= vls_start10_q) &&
                   (vls_vm_eff || vec_v0[vls_i[8:0]]);
  // Segments (nf>0, non-whole classes) iterate fields inside
  // each element; field f of element i lives in memory right
  // after field f-1 and in the register file at register
  // vd + f*EMUL, element i at EEW.
  logic        vls_seg;
  logic [3:0]  vls_nfields, vls_field_stride;
  logic signed [3:0] vls_emul_log2;
  assign vls_seg = !vls_whole && (exmem_vec_nf_q != 3'd0);
  assign vls_nfields = vls_seg
      ? ({1'b0, exmem_vec_nf_q} + 4'd1) : 4'd1;
  // EMUL for the destination group: (EEW/SEW)*LMUL.
  always_comb begin
    logic signed [3:0] lmul_log2;
    unique case (csr_vtype[2:0])
      3'd5: lmul_log2 = -4'sd3;
      3'd6: lmul_log2 = -4'sd2;
      3'd7: lmul_log2 = -4'sd1;
      default: lmul_log2 = 4'(signed'({1'b0, csr_vtype[2:0]}));
    endcase
    vls_emul_log2 = vls_maskls ? 4'sd0
        : (4'(signed'({1'b0, vls_eew_code})) -
           4'(signed'({1'b0, csr_vtype[5:3]})) + lmul_log2);
  end
  assign vls_field_stride =
      4'd1 << ((vls_emul_log2 < 0) ? 3'd0 : vls_emul_log2[2:0]);
  assign vls_last_field = ({1'b0, vls_f} == (vls_nfields - 4'd1));
  // VRF word addressing (element idx at width code w in the
  // group at register r; groups wrap mod 32 registers).
  /* verilator lint_off UNUSEDSIGNAL */
  function automatic logic [7:0] vls_el_addr(
      input logic [4:0] r, input logic [9:0] idx, input logic [2:0] w);
    logic [12:0] bo;
    bo = 13'(idx) << w;
    vls_el_addr = {r, 3'b000} + bo[10:3];
  endfunction
  function automatic logic [2:0] vls_el_off(
      input logic [9:0] idx, input logic [2:0] w);
    logic [12:0] bo;
    bo = 13'(idx) << w;
    vls_el_off = bo[2:0];
  endfunction
  /* verilator lint_on UNUSEDSIGNAL */
  function automatic logic [63:0] vls_ones(input logic [2:0] w);
    unique case (w)
      3'd0: vls_ones = 64'h0000_0000_0000_00ff;
      3'd1: vls_ones = 64'h0000_0000_0000_ffff;
      3'd2: vls_ones = 64'h0000_0000_ffff_ffff;
      default: vls_ones = 64'hffff_ffff_ffff_ffff;
    endcase
  endfunction
  logic [4:0] vls_freg;
  assign vls_freg = exmem_rd_q + 5'({1'b0, vls_f} * vls_field_stride);
  assign vls_re_a = vls_is && (vls_ph == VLS_RD) && vls_act && vls_indexed;
  assign vls_ra_a = vls_el_addr(exmem_vs2_q, vls_i, vls_idx_eew);
  assign vls_re_c = vls_is && (vls_ph == VLS_RD) && vls_act &&
                    exmem_ctrl_q.mem_write;
  assign vls_ra_c = vls_el_addr(vls_freg, vls_i, vls_eew_code);
  assign vls_index = (vrf_rd_a >> {vls_el_off(vls_i, vls_idx_eew), 3'b000}) &
                     vls_ones(vls_idx_eew);
  assign vls_sdata = (vrf_rd_c >> {vls_el_off(vls_i, vls_eew_code), 3'b000}) &
                     vls_ones(vls_eew_code);
  assign vls_step = vls_strided ? exmem_vec_stride_q
                                : ({60'd0, vls_nfields} << vls_eew_code);
  // Registered element+field VA: vls_fva_q tracks vls_ea + (vls_f << eew)
  // for non-indexed VLS, and vls_idx_va_q latches exmem_addr_q + vls_index
  // + (vls_f << eew) in VLS_RW so mem_va / dl_va is a pure flop mux.
  logic [63:0] mem_va;
  logic        vls_acc;
  assign vls_acc = vls_is && (vls_ph == VLS_ACC);
  assign mem_va = exmem_vls_idx_q ? vls_idx_va_q :
                  exmem_vls_nidx_q ? vls_fva : exmem_addr_q;
  assign vls_misalign = vls_acc &&
      (((vls_eew_code == 3'd1) && mem_va[0]) ||
       ((vls_eew_code == 3'd2) && |mem_va[1:0]) ||
       ((vls_eew_code == 3'd3) && |mem_va[2:0]));
  assign vls_elem_done = vls_acc && !vls_misalign &&
                         mmu_d_ok && !mem_pmp_wait && pmp_allow_data &&
                         !(|mmu_d_pa[63:56]) && mem_port_done;
  // Fault-only-first: a fault after at least one completed
  // element trims vl to the faulting index, no trap.
  logic        vls_fault_raw, vls_ff_trim_raw, vls_done_raw, vls_fault_comb;
  logic        vls_fault;
  /* verilator lint_off UNUSEDSIGNAL */
  logic        vls_done_q, vls_fault_q, vls_trim_q;
  logic [63:0] vls_fcause_q, vls_ftval_q, vls_fgpa_q;
  /* verilator lint_on UNUSEDSIGNAL */
  assign vls_fault_raw   = vls_is && (vls_ph != VLS_END) &&
                           (mem_trans_fault || mem_pmp_fault || vls_misalign);
  assign vls_ff_trim_raw = vls_ff && vls_fault_raw && (vls_cur != 64'd0);
  assign vls_done_raw    = vls_is && (vls_ph != VLS_END) &&
                           (vls_ff_trim_raw || ((vls_ph == VLS_RD) && !vls_in_range));
  assign vls_fault_comb  = vls_fault_raw && !vls_ff_trim_raw;
  assign vls_ff_trim     = FPGA_TIMING ? (vls_is && (vls_ph == VLS_END) && vls_trim_q)
                                       : vls_ff_trim_raw;
  assign vls_done        = FPGA_TIMING ? (vls_is && (vls_ph == VLS_END) && vls_done_q)
                                       : vls_done_raw;
  assign vls_fault       = FPGA_TIMING ? (vls_is && (vls_ph == VLS_END) && vls_fault_q)
                                       : vls_fault_comb;
  // Load data write-back: one element per completed access,
  // or the buffered fields of a segment in the write-out
  // phase. Never while an older instruction traps.
  logic [63:0] vls_ld_el;
  assign vls_ld_el = load_shifted & vls_ones(vls_eew_code);
  always_comb begin
    logic [63:0] wd;
    vls_vrf_we = 1'b0;
    wd = FPGA_TIMING ? vls_seg_q[vls_f] : vls_ld_el;
    if (vls_is && exmem_ctrl_q.mem_read && !trap_fire) begin
      if (vls_ph == VLS_WO) begin
        vls_vrf_we = 1'b1;
        wd = vls_seg_q[vls_f];
      end else if (!FPGA_TIMING && vls_elem_done && !vls_seg) begin
        vls_vrf_we = 1'b1;
      end
    end
    vls_vrf_wa = vls_el_addr(vls_freg, vls_i, vls_eew_code);
    vls_vrf_wbe = ((vls_eew_code == 3'd0) ? 8'h01 :
                   (vls_eew_code == 3'd1) ? 8'h03 :
                   (vls_eew_code == 3'd2) ? 8'h0f : 8'hff)
                  << vls_el_off(vls_i, vls_eew_code);
    vls_vrf_wd = wd << {vls_el_off(vls_i, vls_eew_code), 3'b000};
  end

  // The sequence ends with the instruction leaving MEM. FPGA_TIMING
  // (#53): an element can be held in ACC while its translation is
  // looked up (mmu_d_* registered); a fault or trim seen then ends the
  // sequence only once the translation resolves and MEM moves on
  // (main's sequencer would restart at element 0 meanwhile).
  // Off: main's condition as written (same netlist as main).
  logic vls_clear;
  if (FPGA_TIMING) begin : g_vls_end
    assign vls_clear = !vls_is || ((vls_ph == VLS_END) && !freeze && !mem_stall) || trap_fire;
  end else begin : g_vls_end_off
    assign vls_clear = !vls_is || vls_done || vls_fault || trap_fire;
  end
  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      vls_started_q <= 1'b0;
      vls_ph_q <= VLS_RD;
      vls_f_q <= 3'd0;
      vls_i_q <= 10'd0;
      vls_ea_q <= 64'd0;
      vls_fva_q <= 64'd0;
      vls_idx_va_q <= 64'd0;
      vls_done_q <= 1'b0;
      vls_fault_q <= 1'b0;
      vls_trim_q <= 1'b0;
    end else if (vls_clear) begin
      vls_started_q <= 1'b0;
      vls_ph_q <= VLS_RD;
      vls_f_q <= 3'd0;
      vls_done_q <= 1'b0;
      vls_fault_q <= 1'b0;
      vls_trim_q <= 1'b0;
    end else if (FPGA_TIMING && (vls_ph != VLS_END) && (vls_done_raw || vls_fault_comb)) begin
      vls_started_q <= 1'b1;
      vls_ph_q      <= VLS_END;
      vls_f_q       <= vls_f;
      vls_i_q       <= vls_i;
      vls_ea_q      <= vls_ea;
      vls_fva_q     <= vls_fva;
      vls_done_q    <= vls_done_raw;
      vls_fault_q   <= vls_fault_comb;
      vls_trim_q    <= vls_ff_trim_raw;
    end else begin
      vls_started_q <= 1'b1;
      vls_ph_q <= vls_ph;
      vls_f_q <= vls_f;
      vls_i_q <= vls_i;
      vls_ea_q <= vls_ea;
      vls_fva_q <= vls_fva;
      unique case (vls_ph)
        VLS_RD: begin
          if (vls_act) begin
            vls_ph_q <= (VRF_OREG && (vls_re_a || vls_re_c)) ? VLS_RW :
                        vls_indexed ? VLS_IDX : VLS_ACC;
          end else begin
            vls_i_q <= vls_i + 10'd1;          // skip element
            vls_ea_q <= vls_ea + vls_step;
            vls_fva_q <= vls_ea + vls_step;
          end
        end
        VLS_ACC: begin
          if (vls_elem_done) begin
            if (!vls_last_field) begin
              vls_f_q <= vls_f + 3'd1;
              vls_fva_q <= vls_fva + (64'd1 << vls_eew_code);
              vls_ph_q <= VLS_RD;
            end else if ((FPGA_TIMING || vls_seg) && exmem_ctrl_q.mem_read) begin
              vls_f_q <= 3'd0;
              vls_fva_q <= vls_ea + vls_step;
              vls_ph_q <= VLS_WO;
            end else begin
              vls_f_q <= 3'd0;
              vls_ph_q <= VLS_RD;
              vls_i_q <= vls_i + 10'd1;
              vls_ea_q <= vls_ea + vls_step;
              vls_fva_q <= vls_ea + vls_step;
            end
          end
        end
        VLS_RW: begin
          vls_ph_q <= vls_indexed ? VLS_IDX : VLS_ACC;
        end
        VLS_IDX: begin
          vls_ph_q <= VLS_ACC;
          vls_idx_va_q <= exmem_addr_q + vls_index + ({61'd0, vls_f} << vls_eew_code);
        end
        VLS_END: begin
          vls_ph_q <= VLS_END;
        end
        default: begin  // VLS_WO
          if (!vls_last_field) begin
            vls_f_q <= vls_f + 3'd1;
          end else begin
            vls_f_q <= 3'd0;
            vls_ph_q <= VLS_RD;
            vls_i_q <= vls_i + 10'd1;
            vls_ea_q <= vls_ea + vls_step;
            vls_fva_q <= vls_ea + vls_step;
          end
        end
      endcase
    end
  end
  // Segment / FPGA load buffer (no reset needed: written before read).
  always_ff @(posedge clk_i) begin
    if (vls_elem_done && (FPGA_TIMING || vls_seg) && exmem_ctrl_q.mem_read) begin
      vls_seg_q[vls_f] <= vls_ld_el;
    end
    if (FPGA_TIMING && vls_is && (vls_ph != VLS_END) && vls_fault_comb) begin
      vls_ftval_q <= mem_va;
      vls_fgpa_q  <= (!vls_misalign && mem_trans_fault) ? mmu_d_fault_gpa : 64'd0;
      if (vls_misalign) begin
        vls_fcause_q <= exmem_ctrl_q.mem_write ? 64'd6 : 64'd4;
      end else if (mem_trans_fault) begin
        vls_fcause_q <= exmem_ctrl_q.mem_write
            ? (mmu_d_fault_guest ? 64'd23 : mmu_d_fault_page ? 64'd15 : 64'd7)
            : (mmu_d_fault_guest ? 64'd21 : mmu_d_fault_page ? 64'd13 : 64'd5);
      end else begin
        vls_fcause_q <= exmem_ctrl_q.mem_write ? 64'd7 : 64'd5;
      end
    end
  end

  // A translation miss parks the access in MEM (pipeline hold);
  // a translation fault or a PMP denial on the PA excepts it.
  assign data_access = exmem_valid_q && !exmem_exc_q && exmem_mem_op_q &&
                       (!vls_is || vls_acc);
  // Accesses that need their translation. A misaligned vector element
  // traps without it (misaligned ranks above page and access faults):
  // it neither waits for a walk (the off sequencer would restart at
  // element 0 meanwhile and never get there, #79) nor starts one, whose
  // A/D update would mark a page for a store never performed (#80).
  assign data_xlate = data_access && !vls_misalign;
  assign mem_trans_fault = data_access && mmu_d_fault;
  // PMP denial, or a physical address outside the 56-bit map.
  assign mem_pmp_fault = data_access && mmu_d_ok &&
                         ((|mmu_d_pa[63:56]) || (!mem_pmp_wait && !pmp_allow_data));
  assign mem_uses_port = data_access && mmu_d_ok && !mem_pmp_wait &&
                         !mem_pmp_fault && !vls_misalign;

  // ---- Data-port controller ----
  // One request in flight, owned by MEM or by the page-table
  // walker (dq_walk_q). MEM has priority; the walker only gets
  // the port while MEM does not need it, except for an A/D
  // update (walk_lock: from the leaf PTE read to its write-back
  // the walker keeps the port, so an older store to that PTE
  // cannot land in between and be overwritten). A MEM access issues
  // only when no older instruction is trapping (trap_fire) so it
  // always completes; a walker request abandoned by an MMU
  // flush/abort, or by the MMU itself (walk_abandon: a data miss
  // preempting a fetch walk, a G-stage GPA-width fault), is marked
  // stale (dq_drop_q) and its response is swallowed. AMOs are a
  // LOAD (value saved in amo_rdata_q) then a STORE of the combined
  // value; the port stays MEM's between the two. A failing SC
  // performs no access. FENCE.I issues a CLEAN (D$ write-back) and
  // invalidates the I$ on its response.
  logic        dq_pend_q, dq_walk_q, dq_drop_q;
  logic        amo_wr_q, amo_calc_q;        // AMO read phase done; calc/write next
  logic [63:0] amo_rdata_q, amo_wdata_q, amo_comb_val;
  logic        walk_rsp_raw, walk_rsp_q;
  logic [63:0] walk_rdata_q;
  logic        exmem_fencei_q;
  logic        mem_fencei, mem_needs_port, mem_issue, mem_rsp;
  logic        mem_write_phase, walk_issue, walk_skip, walk_rsp;
  logic        sc_success;
  assign mem_fencei = exmem_valid_q && !exmem_exc_q && exmem_fencei_q;
  assign mem_needs_port = (mem_uses_port &&
                           !(exmem_ctrl_q.sc && !sc_success)) ||
                          mem_fencei;
  assign mem_write_phase = exmem_ctrl_q.mem_write &&
                           (!exmem_ctrl_q.amo || amo_wr_q);
  assign mem_issue = mem_needs_port && !amo_calc_q && !walk_rsp_q &&
                     !walk_lock && !dq_pend_q && !trap_fire && !freeze;
  assign mem_rsp = drsp_valid_i && dq_pend_q && !dq_walk_q;
  // The final (or only) phase of MEM's access responds.
  assign mem_port_done = mem_rsp && (!exmem_ctrl_q.amo || amo_wr_q);
  logic mem_port_sel;
  if (FPGA_TIMING) begin : g_port_sel
    assign mem_port_sel = ((data_access && mmu_d_ok) || mem_fencei) &&
                          !walk_lock;
  end else begin : g_port_sel_off
    assign mem_port_sel = mem_issue;
  end
  assign walk_issue = walk_req && !walk_pmp_wait && !walk_rsp_q && pmp_allow_walk &&
                      !dq_pend_q && (!mem_needs_port || walk_lock) &&
                      !trap_fire && !freeze && !(FPGA_TIMING && mem_port_sel);
  assign walk_skip = walk_req && !walk_pmp_wait && !walk_rsp_q && !pmp_allow_walk &&
                     !dq_pend_q && (!mem_needs_port || walk_lock) &&
                     !trap_fire && !freeze;
  assign walk_rsp_raw = drsp_valid_i && dq_pend_q && dq_walk_q && !dq_drop_q;
  assign walk_rsp = FPGA_TIMING
      ? (walk_rsp_q && !(sfence_fire || trap_take || walk_abandon))
      : walk_rsp_raw;
  assign walk_grant = walk_skip || walk_rsp;
  assign dreq_valid_o = mem_issue || walk_issue;
  assign fencei_block = mem_fencei;
  assign icache_inval_o = mem_fencei && mem_rsp;

  // MEM stalls on a translation miss, on its own port access
  // until the final response, and while a vector LS sequences.
  assign mem_stall = (data_xlate && !mmu_d_ok && !mmu_d_fault) ||
                     mem_pmp_wait ||
                     (mem_needs_port && !vls_is && !mem_port_done) ||
                     (vls_is && !vls_done && !vls_fault);

  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      dq_pend_q <= 1'b0;
      dq_walk_q <= 1'b0;
      dq_drop_q <= 1'b0;
      amo_wr_q <= 1'b0;
      amo_calc_q <= 1'b0;
      amo_rdata_q <= 64'd0;
      amo_wdata_q <= 64'd0;
      walk_rsp_q <= 1'b0;
      walk_rdata_q <= 64'd0;
    end else begin
      if (FPGA_TIMING) begin
        if (walk_rsp_raw && !(sfence_fire || trap_take || walk_abandon)) begin
          walk_rsp_q <= 1'b1;
          walk_rdata_q <= drsp_rdata_i;
        end else begin
          walk_rsp_q <= 1'b0;
        end
      end
      if (drsp_valid_i) begin
        dq_pend_q <= 1'b0;
        dq_drop_q <= 1'b0;
      end
      if (dreq_valid_o && dreq_ready_i) begin
        dq_pend_q <= 1'b1;
        dq_walk_q <= !mem_issue;
        dq_drop_q <= 1'b0;
      end
      if ((sfence_fire || trap_take || walk_abandon) &&
          ((dq_pend_q && dq_walk_q && !drsp_valid_i) ||
           (walk_issue && dreq_ready_i))) begin
        dq_drop_q <= 1'b1;
      end
      if (amo_calc_q) begin
        amo_calc_q <= 1'b0;
        amo_wr_q <= 1'b1;
        amo_wdata_q <= amo_comb_val;
      end else if (mem_rsp && exmem_ctrl_q.amo && !amo_wr_q) begin
        if (FPGA_TIMING) amo_calc_q <= 1'b1;
        else             amo_wr_q <= 1'b1;
        amo_rdata_q <= drsp_rdata_i;
      end else if (mem_port_done) begin
        amo_wr_q <= 1'b0;
      end
    end
  end

  // A MEM access in flight is never abandoned: nothing older can
  // trap while it waits (WB is frozen behind mem_stall).
`ifndef SYNTHESIS
  // Low until reset: pre-reset state is arbitrary under
  // +verilator+rand+reset+2. A plain always, not always_ff, so the
  // initial block may also write it (IEEE 1800 9.2.2.4: an
  // always_ff variable has no other writer; a declaration
  // initialiser trips Verilator's PROCASSINIT instead).
  logic chk_live_q;
  initial chk_live_q = 1'b0;
  always @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) chk_live_q <= 1'b0;
    else chk_live_q <= 1'b1;
  end
  a_mem_kept: assert property (@(posedge clk_i) disable iff (!chk_live_q)
      (dq_pend_q && !dq_walk_q) |-> (!trap_take && mem_needs_port))
    else $error("core: MEM data access abandoned in flight");
  a_port_sel: assert property (@(posedge clk_i) disable iff (!chk_live_q)
      dreq_valid_o |-> (mem_port_sel == mem_issue))
    else $error("core: data-port payload owner differs from the issuing side");
  a_drsp: assert property (@(posedge clk_i) disable iff (!chk_live_q)
      drsp_valid_i |-> dq_pend_q)
    else $error("core: data response with no request");
  a_irsp: assert property (@(posedge clk_i) disable iff (!chk_live_q)
      irsp_valid_i |-> ifq_pend_q)
    else $error("core: fetch response with no request");
  // The walker takes only the response to its own request: when a
  // response reaches it (walk_rsp) it still presents the PTE
  // address and kind it issued. A walk that takes the read of a
  // walk it replaced (issue #73) fails here.
  /* verilator coverage_off */
  logic [63:0] chk_walk_addr_q;
  logic        chk_walk_we_q;
  always_ff @(posedge clk_i) begin
    if (walk_issue && dreq_ready_i) begin
      chk_walk_addr_q <= walk_addr;
      chk_walk_we_q <= walk_we;
    end
  end
  /* verilator coverage_on */
  a_walk_rsp: assert property (@(posedge clk_i) disable iff (!chk_live_q)
      walk_rsp |-> ((walk_addr == chk_walk_addr_q) &&
                    (walk_we == chk_walk_we_q)))
    else $error("core: walker took the response to another walk's request");
  // Stronger, at every cycle: a walker request still live on the
  // port (in flight, not dropped) belongs to the walk the walker
  // is doing now. A walk that moves off its PTE without arming
  // dq_drop_q fails here at once, whether or not a later walk
  // takes the response.
  a_walk_live: assert property (@(posedge clk_i) disable iff (!chk_live_q)
      (dq_pend_q && dq_walk_q && !dq_drop_q) |->
      (walk_req && (walk_addr == chk_walk_addr_q) &&
       (walk_we == chk_walk_we_q)))
    else $error("core: walker left a live PTE request without dropping it");
  // The A/D lock never splits an AMO's read and write.
  a_walk_lock_amo: assert property (@(posedge clk_i) disable iff (!chk_live_q)
      walk_lock |-> !(amo_wr_q || amo_calc_q))
    else $error("core: walker A/D lock inside an AMO");
`endif

  logic [63:0] mem_rdata;  // (load_shifted is forward-declared)
  logic        res_valid_q;
  logic [63:0] res_pa_q;
  logic        res_is_d_q;  // reserved access size: 1 = 8B, 0 = 4B
  assign mem_rdata = (amo_wr_q || amo_calc_q) ? amo_rdata_q : drsp_rdata_i;
  assign load_shifted = mem_rdata >> {mem_va[2:0], 3'b000};

  // AMO read-modify-write in MEM: the write phase combines the
  // value saved from the read phase with rs2.
  logic [63:0] eff_store_data, amo_old;
  // AMO never executes on VLS: use exmem_addr_q[2:0] directly under
  // FPGA_TIMING so vls_idx_va_q never feeds the AMO read-modify-write ALU.
  assign amo_old = amo_rdata_q >> {(FPGA_TIMING ? exmem_addr_q[2:0] : mem_va[2:0]), 3'b000};
  always_comb begin
    logic [31:0] a32, b32, r32;
    logic [63:0] r64;
    a32 = amo_old[31:0];
    b32 = exmem_store_data_q[31:0];
    unique case (exmem_ctrl_q.amo_op)
      5'b00000: begin  // AMOADD
        r32 = a32 + b32;
        r64 = amo_old + exmem_store_data_q;
      end
      5'b00100: begin  // AMOXOR
        r32 = a32 ^ b32;
        r64 = amo_old ^ exmem_store_data_q;
      end
      5'b01000: begin  // AMOOR
        r32 = a32 | b32;
        r64 = amo_old | exmem_store_data_q;
      end
      5'b01100: begin  // AMOAND
        r32 = a32 & b32;
        r64 = amo_old & exmem_store_data_q;
      end
      5'b10000: begin  // AMOMIN
        r32 = ($signed(a32) < $signed(b32)) ? a32 : b32;
        r64 = ($signed(amo_old) < $signed(exmem_store_data_q))
              ? amo_old : exmem_store_data_q;
      end
      5'b10100: begin  // AMOMAX
        r32 = ($signed(a32) > $signed(b32)) ? a32 : b32;
        r64 = ($signed(amo_old) > $signed(exmem_store_data_q))
              ? amo_old : exmem_store_data_q;
      end
      5'b11000: begin  // AMOMINU
        r32 = (a32 < b32) ? a32 : b32;
        r64 = (amo_old < exmem_store_data_q)
              ? amo_old : exmem_store_data_q;
      end
      5'b11100: begin  // AMOMAXU
        r32 = (a32 > b32) ? a32 : b32;
        r64 = (amo_old > exmem_store_data_q)
              ? amo_old : exmem_store_data_q;
      end
      default: begin  // AMOSWAP
        r32 = b32;
        r64 = exmem_store_data_q;
      end
    endcase
    amo_comb_val = (exmem_ctrl_q.funct3 == 3'b010) ? {32'd0, r32} : r64;
    eff_store_data = exmem_ctrl_q.amo
        ? (FPGA_TIMING ? amo_wdata_q : amo_comb_val)
        : exmem_store_data_q;
    if (vls_is) begin
      // Vector store element read from the VRF in RD.
      eff_store_data = vls_sdata;
    end
  end
  // "Reserve exactly enough to cover the access": an SC
  // succeeds iff its whole access lies within the LR's range.
  assign sc_success = res_valid_q && (res_pa_q == mmu_d_pa) &&
                      (res_is_d_q || (exmem_ctrl_q.funct3 == 3'b010));

  // Size of the MEM access (0: 1 byte .. 3: 8 bytes): the vector
  // element width or the scalar funct3; also the PMP check width.
  logic [1:0] mem_size_code;
  assign mem_size_code = vls_is ? vls_eew_code[1:0] : exmem_ctrl_q.funct3[1:0];
  // PMP checks both words of an 8-byte access. Whole-register loads
  // with EEW=64 move bytes but their elements are 8-byte accesses: the
  // first byte of each element (base 8-byte aligned) is checked as the
  // whole element, so a split element faults there (tval = element
  // address, vstart = its index), as on Spike and Sail. A misaligned
  // base keeps per-byte checks (a misaligned element may be split).
  // FPGA_TIMING (#53): the element's byte offset comes from mmu_d_pa
  // (mt_q, flops) instead of mem_va (the vls_addr adder), so the PMP
  // check still starts from flops. The page offset is the same in the
  // VA and the PA, and the PMP verdict is only used with mmu_d_ok, when
  // mt_q is MEM's own translation (g_dreg's check).
  logic pmp_wide_data, pmp_el_off0;
  if (FPGA_TIMING) begin : g_pmp_wide
    assign pmp_el_off0 = (mmu_d_pa[2:0] == 3'd0);
`ifndef SYNTHESIS
    always_ff @(posedge clk_i) begin
      if (chk_armed && data_access && mmu_d_ok && (mmu_d_pa[2:0] != mem_va[2:0]))
        $error("slop_core: registered PA byte offset differs from MEM's VA");
    end
`endif
  end else begin : g_pmp_wide_off
    assign pmp_el_off0 = (mem_va[2:0] == 3'd0);
  end
  assign pmp_wide_data = exmem_mem_sz8_q ||
                         (vls_is && exmem_vls_whole8_q && pmp_el_off0);

  // Data-port request payload. be names the accessed lanes for
  // loads too (an uncached I/O load sees its exact width).
  always_comb begin
    logic [7:0]  be;
    logic [63:0] wdata;
    unique case (mem_size_code)
      2'b00: begin
        be = 8'h01 << mem_va[2:0];
        wdata = {8{eff_store_data[7:0]}};
      end
      2'b01: begin
        be = 8'h03 << {mem_va[2:1], 1'b0};
        wdata = {4{eff_store_data[15:0]}};
      end
      2'b10: begin
        be = 8'h0F << {mem_va[2], 2'b00};
        wdata = {2{eff_store_data[31:0]}};
      end
      default: begin
        be = 8'hFF;
        wdata = eff_store_data;
      end
    endcase
    if (!mem_port_sel) begin
      // PTE read, or A/D writeback of the leaf PTE.
      dreq_addr_o = walk_addr;
      dreq_op_o = walk_we ? DOP_STORE : DOP_LOAD;
      dreq_be_o = 8'hFF;
      dreq_wdata_o = walk_wdata;
    end else if (mem_fencei) begin
      dreq_addr_o = 64'd0;
      dreq_op_o = DOP_CLEAN;
      dreq_be_o = 8'h00;
      dreq_wdata_o = 64'd0;
    end else begin
      dreq_addr_o = mmu_d_pa;
      dreq_op_o = mem_write_phase ? DOP_STORE : DOP_LOAD;
      dreq_be_o = be;
      dreq_wdata_o = wdata;
    end
  end

  always_comb begin
    unique case (exmem_ctrl_q.funct3)
      3'b000:  load_data = {{56{load_shifted[7]}}, load_shifted[7:0]};
      3'b001:  load_data = {{48{load_shifted[15]}}, load_shifted[15:0]};
      3'b010:  load_data = {{32{load_shifted[31]}}, load_shifted[31:0]};
      3'b011:  load_data = load_shifted;
      3'b100:  load_data = {56'd0, load_shifted[7:0]};
      3'b101:  load_data = {48'd0, load_shifted[15:0]};
      3'b110:  load_data = {32'd0, load_shifted[31:0]};
      default: load_data = 64'd0;
    endcase
  end

  assign mem_result = exmem_ctrl_q.sc ? (sc_success ? 64'd0 : 64'd1)
                    : exmem_ctrl_q.mem_read ?
                        ((exmem_ctrl_q.fp_rd && !exmem_ctrl_q.fmt_d) ?
                            {32'hFFFF_FFFF, load_shifted[31:0]} :
                            load_data)
                    : exmem_result_q;

  // LR/SC reservation (physical address + access size). Set
  // by a completing LR; cleared by any SC attempt, by a
  // store/AMO overlapping the reserved bytes, and on traps.
  logic        mem_completes;
  logic [63:0] store_end, res_end;
  assign mem_completes = data_access && !mem_stall && !mem_exc && !freeze;
  assign store_end = mmu_d_pa + (64'd1 << exmem_ctrl_q.funct3[1:0]);
  assign res_end = res_pa_q + (res_is_d_q ? 64'd8 : 64'd4);
  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      res_valid_q <= 1'b0;
      res_pa_q <= 64'd0;
      res_is_d_q <= 1'b0;
    end else if (trap_take) begin
      res_valid_q <= 1'b0;
    end else if (mem_completes) begin
      if (exmem_ctrl_q.lr) begin
        res_valid_q <= 1'b1;
        res_pa_q <= mmu_d_pa;
        res_is_d_q <= (exmem_ctrl_q.funct3 == 3'b011);
      end else if (exmem_ctrl_q.sc) begin
        res_valid_q <= 1'b0;
      end else if (exmem_ctrl_q.mem_write && res_valid_q &&
                   (mmu_d_pa < res_end) && (res_pa_q < store_end)) begin
        res_valid_q <= 1'b0;
      end
    end
  end
  logic vls_can_trim;
  assign vls_can_trim = vls_is && vls_ff && (vls_i != 10'd0);
  assign mem_exc = (exmem_valid_q && exmem_exc_q) ||
                   (FPGA_TIMING
                    ? (vls_is ? vls_fault : (!exmem_exc_q && (mem_trans_fault || mem_pmp_fault)))
                    : (!exmem_exc_q && !vls_can_trim &&
                       (vls_misalign || mem_trans_fault || mem_pmp_fault)));
  always_comb begin
    if (exmem_exc_q) begin
      mem_gva = exmem_gva_q;
      mem_cause = exmem_cause_q;
      mem_tval = exmem_tval_q;
      mem_gpa = exmem_gpa_q;
    end else if (FPGA_TIMING && vls_is) begin
      mem_gva   = 1'b0;
      mem_cause = vls_fault ? vls_fcause_q : 64'd0;
      mem_tval  = vls_fault ? vls_ftval_q  : 64'd0;
      mem_gpa   = vls_fault ? vls_fgpa_q   : 64'd0;
    end else if (vls_misalign && !vls_can_trim) begin
      mem_gva = 1'b0;
      mem_cause = exmem_ctrl_q.mem_write ? 64'd6 : 64'd4;
      mem_tval = mem_va;
      mem_gpa = 64'd0;
    end else if (mem_trans_fault && !vls_can_trim) begin
      mem_gva = exmem_ctrl_q.hlv;
      mem_cause = exmem_ctrl_q.mem_write
          ? (mmu_d_fault_guest ? 64'd23 :
             mmu_d_fault_page ? 64'd15 : 64'd7)
          : (mmu_d_fault_guest ? 64'd21 :
             mmu_d_fault_page ? 64'd13 : 64'd5);
      mem_tval = mem_va;  // faulting VA (element addr for VLS)
      mem_gpa = mmu_d_fault_gpa;
    end else if (mem_pmp_fault && !vls_can_trim) begin
      mem_gva = exmem_ctrl_q.hlv;
      mem_cause = exmem_ctrl_q.mem_write ? 64'd7 : 64'd5;
      mem_tval = mem_va;
      mem_gpa = 64'd0;
    end else begin
      mem_gva = 1'b0;
      mem_cause = 64'd0;
      mem_tval = 64'd0;
      mem_gpa = 64'd0;
    end
  end

  // ------------------------------------------------------------
  // CSR / privileged unit
  // ------------------------------------------------------------
  logic        csr_adue_dis, csr_vs_adue_dis, csr_if_ctx_chg;
  logic [63:0] pmp_sh_addr;
  logic [1:0]  pmp_sh_acc, pmp_sh_priv;
  logic        pmp_sh_wide, pmp_sh_allow, pmp_sh_unif;
  slop_csr #(
      .FPGA_TIMING (FPGA_TIMING),
      .LOCAL_RMW   (1'b1),
      .ONE_PMP_PORT(FPGA_TIMING)
  ) u_csr (
      .clk_i         (clk_i),
      .rst_ni        (rst_ni),
      .addr_i        (csr_addr),
      .rdata_o       (csr_rdata),
      .rmw_rdata_o   (csr_rmw_rdata),
      .illegal_o     (csr_illegal),
      .wr_en_i       (csr_we),  // module itself suppresses illegal writes
      .wr_intent_i   (csr_wr_intent),
      .csr_op_i      (idex_ctrl_q.funct3[1:0]),
      .raw_src_i     (csr_src),
      .frm_o         (csr_frm),
      .fs_o          (csr_fs),
      .fflags_we_i   (csr_fflags_we || vec_fflags_we),
      .fflags_i      (vec_fflags_we ? vec_fflags : fpu_flags),
      .fp_dirty_i    (fp_dirty),
      .fp_load_pend_i(fp_load_pend),
      .vec_vs_o      (csr_vec_vs),
      .vtype_o       (csr_vtype),
      .vl_o          (csr_vl),
      .vstart_o      (csr_vstart),
      .vset_vl_o     (csr_vset_vl),
      .vset_en_i     (vset_en),
      .vset_avl_i    (vset_avl),
      .vset_vtype_i  (vset_vtype_raw),
      .vset_keep_vl_i(idex_ctrl_q.vset &&
                      (idex_ctrl_q.fpu_aux != 2'd1) &&
                      (idex_rd_q == 5'd0) &&
                      (idex_rs1_addr_q == 5'd0)),
      .vset_vlmax_i  (idex_ctrl_q.vset &&
                      (idex_ctrl_q.fpu_aux != 2'd1) &&
                      (idex_rd_q != 5'd0) &&
                      (idex_rs1_addr_q == 5'd0)),
      .vec_dirty_i   ((vec_commit && (idex_ctrl_q.vec_rd ||
                                     vec_sat ||
                                     (csr_vstart != 64'd0))) ||
                      (vls_is && !trap_fire &&
                       ((exmem_ctrl_q.mem_read && (vls_done || vls_fault)) ||
                        (vls_fault && (vls_cur != 64'd0)) ||
                        ((vls_done || vls_fault) && (csr_vstart != 64'd0))))),
      // Every vector instruction resets vstart when it
      // completes; a faulting vector load/store sets it to
      // the faulting element index.
      .vstart_we_i   (vec_commit ||
                      (vls_is && !trap_fire && (vls_done || vls_fault))),
      .vstart_wdata_i(!vls_fault ? 64'd0 :
                      vls_whole ? (vls_cur >> vls_idx_eew) : vls_cur),
      .vl_we_i       (vls_ff_trim && !trap_fire),
      .vl_wdata_i    (vls_cur),
      .vxrm_o        (csr_vxrm),
      .vxsat_set_i   (vec_sat && vec_commit),
      .wdata_i       (csr_wdata),
      .sys_illegal_o (sys_illegal),
      .sys_op_i      (sys_op),
      .ret_en_i      (ex_ret && !ex_hold && !trap_fire && !mem_exc && !mem_stall),
      .trap_take_i   (trap_take),
      .trap_cause_i  (memwb_cause_q),
      .trap_pc_i     (memwb_pc_q),
      .trap_tval_i   (memwb_tval_q),
      .trap_gpa_i    (memwb_gpa_q),
      .trap_gva_i    (memwb_gva_q),
      .trap_tinst_i  (64'd0),  // zero is a legal htinst/mtinst value
      .trap_target_o (trap_target),
      .trap_priv_o   (trap_priv_unused),
      .irq_valid_o   (irq_valid),
      .irq_cause_o   (irq_cause),
      .irq_m_timer_i (irq_m_timer_i),
      .irq_m_soft_i  (irq_m_soft_i),
      .irq_m_ext_i   (irq_m_ext_i),
      .irq_s_timer_i (irq_s_timer_i),
      .irq_s_ext_i   (irq_s_ext_i),
      .priv_o        (priv),
      .virt_o        (virt),
      .dvirt_o       (dvirt),
      .virt_inst_o   (csr_virt_inst),
      .sum_o         (csr_sum),
      .mxr_o         (csr_mxr),
      .hs_mxr_o      (csr_hs_mxr),
      .satp_o        (csr_satp),
      .fsatp_o       (csr_fsatp),
      .vsatp_o       (csr_vsatp),
      .spvp_o        (csr_spvp),
      .vs_sum_o      (csr_vs_sum),
      .vs_mxr_o      (csr_vs_mxr),
      .hgatp_o       (csr_hgatp),
      .adue_dis_o    (csr_adue_dis),
      .vs_adue_dis_o (csr_vs_adue_dis),
      .if_ctx_chg_o  (csr_if_ctx_chg),
      .mstatus_o     (csr_mstatus),
      .xret_pc_o     (xret_pc),
      .retire_i      (memwb_valid_q && !memwb_exc_q && !mem_stall),
      .pmp_addr_a_i  (mmu_if_pa),
      .pmp_acc_a_i   (2'd2),
      .pmp_priv_a_i  (priv),
      .pmp_allow_a_o (pmp_raw_fetch),
      .pmp_addr_d_i  ({fpa_q, 3'b000}),
      .pmp_allow_d_o (pmp_raw_fpa),
      .pmp_addr_b_i  (mmu_d_pa),
      .pmp_acc_b_i   (exmem_ctrl_q.hlvx ? 2'd3 :
                      exmem_ctrl_q.mem_write ? 2'd1 : 2'd0),
      .pmp_priv_b_i  (eff_priv_mem),
      .pmp_wide_b_i  (pmp_wide_data),
      .pmp_allow_b_o (pmp_raw_data),
      .pmp_addr_c_i  (walk_addr),
      .pmp_acc_c_i   (walk_acc),
      .pmp_priv_c_i  (2'b01),  // implicit PTE accesses check as S
      .pmp_wide_c_i  (1'b1),   // 8-byte PTE read / A/D write-back
      .pmp_allow_c_o (pmp_raw_walk),
      .pmp_unif_a_o   (pmp_unif_a),
      .pmp_unif_b_o   (pmp_unif_b),
      .pmp_unif_c_o   (pmp_unif_c),
      .pmp_sh_addr_i  (pmp_sh_addr),
      .pmp_sh_acc_i   (pmp_sh_acc),
      .pmp_sh_priv_i  (pmp_sh_priv),
      .pmp_sh_wide_i  (pmp_sh_wide),
      .pmp_sh_allow_o (pmp_sh_allow),
      .pmp_sh_unif_o  (pmp_sh_unif)
  );

  if (FPGA_TIMING) begin : g_pmp_cache
    /* verilator lint_off UNUSEDSIGNAL */
    wire unused_pmp_multi = pmp_unif_a ^ pmp_unif_b ^ pmp_unif_c ^
                            pmp_raw_fetch ^ pmp_raw_fpa ^ pmp_raw_data ^ pmp_raw_walk;
    /* verilator lint_on UNUSEDSIGNAL */
    logic        csr_pmp_wr;
    logic [1:0]  pmp_acc_b;
    logic        ipmp_v_q, ipmp_res_v_q, ipmp_res_ok_q, ipmp_res_hit;
    logic        ipmp_hit_a, ipmp_hit_d;
    logic [43:0] ipmp_ppn_q;
    logic [1:0]  ipmp_priv_q, ipmp_res_priv_q;
    logic [55:2] ipmp_res_pa_q;
    logic        fpa_res_v_q, fpa_res_ok_q, fpa_res_hit;
    logic [52:0] fpa_res_pa_q;
    logic [1:0]  fpa_res_priv_q;
    logic        dpmp_v_q, dpmp_res_v_q, dpmp_res_ok_q, dpmp_res_hit, dpmp_hit;
    logic [43:0] dpmp_ppn_q;
    logic [1:0]  dpmp_priv_q, dpmp_acc_q;
    logic [55:0] dpmp_res_pa_q;
    logic [1:0]  dpmp_res_priv_q, dpmp_res_acc_q;
    logic        dpmp_res_wide_q;
    logic        wpmp_v_q, wpmp_res_v_q, wpmp_res_ok_q, wpmp_res_hit, wpmp_hit;
    logic [43:0] wpmp_ppn_q;
    logic [1:0]  wpmp_acc_q;
    logic [55:0] wpmp_res_pa_q;
    logic [1:0]  wpmp_res_acc_q;

    // Two-cycle PMP miss engine matching u_csr's two-stage g_sh_pmp_s1:
    // st=0 latches winning request, st=1 registers Stage-1 vectors in u_csr,
    // st=2 commits Stage-2 priority/uniformity verdict.
    logic [1:0]  pmp_req_st_q;
    logic        pmp_req_wide_q;
    logic [1:0]  pmp_req_port_q, pmp_req_acc_q, pmp_req_priv_q;
    logic [63:0] pmp_req_addr_q;

    assign pmp_sh_addr = pmp_req_addr_q;
    assign pmp_sh_acc  = pmp_req_acc_q;
    assign pmp_sh_priv = pmp_req_priv_q;
    assign pmp_sh_wide = pmp_req_wide_q;

    assign csr_pmp_wr = csr_we && (csr_addr >= 12'h3A0) && (csr_addr <= 12'h3BF);
    assign pmp_acc_b  = exmem_ctrl_q.hlvx ? 2'd3 : exmem_ctrl_q.mem_write ? 2'd1 : 2'd0;

    assign ipmp_hit_a      = ipmp_v_q && (mmu_if_pa[55:12] == ipmp_ppn_q) && (priv == ipmp_priv_q);
    assign ipmp_res_hit    = ipmp_res_v_q && (mmu_if_pa[55:2] == ipmp_res_pa_q) &&
                             (priv == ipmp_res_priv_q);
    assign pmp_allow_fetch = ipmp_hit_a ? 1'b1 : ipmp_res_ok_q;
    assign if_pmp_wait     = !boot_hold && mmu_if_ok && !(|mmu_if_pa[63:56]) &&
                             !ipmp_hit_a && !ipmp_res_hit;

    assign ipmp_hit_d   = ipmp_v_q && (fpa_q[52:9] == ipmp_ppn_q) && (priv == ipmp_priv_q);
    assign fpa_res_hit  = fpa_res_v_q && (fpa_q[52:0] == fpa_res_pa_q) &&
                          (priv == fpa_res_priv_q);
    assign fpa_allow    = ipmp_hit_d ? 1'b1 : fpa_res_ok_q;
    assign fpa_pmp_wait = fpa_v_q && !ipmp_hit_d && !fpa_res_hit;

    assign dpmp_hit       = dpmp_v_q && (mmu_d_pa[55:12] == dpmp_ppn_q) &&
                            (eff_priv_mem == dpmp_priv_q) && (pmp_acc_b == dpmp_acc_q);
    assign dpmp_res_hit   = dpmp_res_v_q && (mmu_d_pa[55:0] == dpmp_res_pa_q) &&
                            (eff_priv_mem == dpmp_res_priv_q) &&
                            (pmp_acc_b == dpmp_res_acc_q) &&
                            (pmp_wide_data == dpmp_res_wide_q);
    assign pmp_allow_data = dpmp_hit ? 1'b1 : dpmp_res_ok_q;
    assign mem_pmp_wait   = data_access && mmu_d_ok && !vls_misalign &&
                            !(|mmu_d_pa[63:56]) && !dpmp_hit && !dpmp_res_hit;

    assign wpmp_hit       = wpmp_v_q && (walk_addr[55:12] == wpmp_ppn_q) &&
                            (walk_acc == wpmp_acc_q);
    assign wpmp_res_hit   = wpmp_res_v_q && (walk_addr[55:0] == wpmp_res_pa_q) &&
                            (walk_acc == wpmp_res_acc_q);
    assign pmp_allow_walk = wpmp_hit ? 1'b1 : wpmp_res_ok_q;
    assign walk_pmp_wait  = walk_req && !wpmp_hit && !wpmp_res_hit;

    logic ipmp_commit, fpa_commit, dpmp_commit, wpmp_commit;
    assign dpmp_commit = !csr_pmp_wr && (pmp_req_st_q == 2'd2) && (pmp_req_port_q == 2'd0);
    assign wpmp_commit = !csr_pmp_wr && (pmp_req_st_q == 2'd2) && (pmp_req_port_q == 2'd1);
    assign ipmp_commit = !csr_pmp_wr && (pmp_req_st_q == 2'd2) && (pmp_req_port_q == 2'd2);
    assign fpa_commit  = !csr_pmp_wr && (pmp_req_st_q == 2'd2) && (pmp_req_port_q == 2'd3);

    always_ff @(posedge clk_i or negedge rst_ni) begin
      if (!rst_ni) begin
        pmp_req_st_q <= 2'd0;
        ipmp_v_q <= 1'b0; ipmp_res_v_q <= 1'b0; ipmp_res_ok_q <= 1'b0;
        fpa_res_v_q <= 1'b0; fpa_res_ok_q <= 1'b0;
        dpmp_v_q <= 1'b0; dpmp_res_v_q <= 1'b0; dpmp_res_ok_q <= 1'b0;
        wpmp_v_q <= 1'b0; wpmp_res_v_q <= 1'b0; wpmp_res_ok_q <= 1'b0;
      end else if (csr_pmp_wr) begin
        pmp_req_st_q <= 2'd0;
        ipmp_v_q <= 1'b0; ipmp_res_v_q <= 1'b0; fpa_res_v_q <= 1'b0;
        dpmp_v_q <= 1'b0; dpmp_res_v_q <= 1'b0;
        wpmp_v_q <= 1'b0; wpmp_res_v_q <= 1'b0;
      end else begin
        if (pmp_req_st_q == 2'd2) begin
          pmp_req_st_q <= 2'd0;
        end else if (pmp_req_st_q == 2'd1) begin
          pmp_req_st_q <= 2'd2;
        end else if (mem_pmp_wait || walk_pmp_wait || if_pmp_wait || fpa_pmp_wait) begin
          pmp_req_st_q <= 2'd1;
        end

        if (ipmp_commit) begin
          ipmp_res_v_q  <= !if_redirect;
          ipmp_res_ok_q <= pmp_sh_allow;
          ipmp_v_q      <= pmp_sh_allow && pmp_sh_unif;
        end else if (if_consume || if_redirect || !mmu_if_ok) begin
          ipmp_res_v_q <= 1'b0;
        end

        if (fpa_commit) begin
          fpa_res_v_q  <= !fb_kill;
          fpa_res_ok_q <= pmp_sh_allow;
        end else if (fb_kill || !fpa_v_q || !fpa_pmp_wait) begin
          fpa_res_v_q <= 1'b0;
        end

        if (dpmp_commit) begin
          dpmp_res_v_q  <= !trap_fire;
          dpmp_res_ok_q <= pmp_sh_allow;
          dpmp_v_q      <= pmp_sh_allow && pmp_sh_unif;
        end else if (!mem_stall || vls_elem_done || trap_fire || !mmu_d_ok) begin
          dpmp_res_v_q <= 1'b0;
        end

        if (wpmp_commit) begin
          wpmp_res_v_q  <= !(walk_abandon || sfence_fire || trap_take);
          wpmp_res_ok_q <= pmp_sh_allow;
          wpmp_v_q      <= pmp_sh_allow && pmp_sh_unif;
        end else if (walk_grant || walk_abandon || sfence_fire || trap_take || !walk_req) begin
          wpmp_res_v_q <= 1'b0;
        end
      end
    end

    // Un-reset PMP request & cache payload registers: all cache tags
    // load directly from pmp_req_*_q (the exact inputs evaluated by
    // pmp_sh_*), making tag/verdict updates 100% atomic.
    always_ff @(posedge clk_i) begin
      if (pmp_req_st_q == 2'd0) begin
        if (mem_pmp_wait) begin
          pmp_req_port_q <= 2'd0;
          pmp_req_addr_q <= mmu_d_pa;
          pmp_req_acc_q  <= pmp_acc_b;
          pmp_req_priv_q <= eff_priv_mem;
          pmp_req_wide_q <= pmp_wide_data;
        end else if (walk_pmp_wait) begin
          pmp_req_port_q <= 2'd1;
          pmp_req_addr_q <= walk_addr;
          pmp_req_acc_q  <= walk_acc;
          pmp_req_priv_q <= 2'b01;
          pmp_req_wide_q <= 1'b1;
        end else if (if_pmp_wait) begin
          pmp_req_port_q <= 2'd2;
          pmp_req_addr_q <= mmu_if_pa;
          pmp_req_acc_q  <= 2'd2;
          pmp_req_priv_q <= priv;
          pmp_req_wide_q <= 1'b0;
        end else if (fpa_pmp_wait) begin
          pmp_req_port_q <= 2'd3;
          pmp_req_addr_q <= {fpa_q, 3'b000};
          pmp_req_acc_q  <= 2'd2;
          pmp_req_priv_q <= priv;
          pmp_req_wide_q <= 1'b1;
        end
      end
      if (ipmp_commit) begin
        ipmp_ppn_q      <= pmp_req_addr_q[55:12];
        ipmp_priv_q     <= pmp_req_priv_q;
        ipmp_res_pa_q   <= pmp_req_addr_q[55:2];
        ipmp_res_priv_q <= pmp_req_priv_q;
      end
      if (fpa_commit) begin
        fpa_res_pa_q   <= pmp_req_addr_q[55:3];
        fpa_res_priv_q <= pmp_req_priv_q;
      end
      if (dpmp_commit) begin
        dpmp_ppn_q      <= pmp_req_addr_q[55:12];
        dpmp_priv_q     <= pmp_req_priv_q;
        dpmp_acc_q      <= pmp_req_acc_q;
        dpmp_res_pa_q   <= pmp_req_addr_q[55:0];
        dpmp_res_priv_q <= pmp_req_priv_q;
        dpmp_res_acc_q  <= pmp_req_acc_q;
        dpmp_res_wide_q <= pmp_req_wide_q;
      end
      if (wpmp_commit) begin
        wpmp_ppn_q     <= pmp_req_addr_q[55:12];
        wpmp_acc_q     <= pmp_req_acc_q;
        wpmp_res_pa_q  <= pmp_req_addr_q[55:0];
        wpmp_res_acc_q <= pmp_req_acc_q;
      end
    end
`ifndef SYNTHESIS
    always_ff @(posedge clk_i) if (chk_armed) begin
      if (!boot_hold && mmu_if_ok && !(|mmu_if_pa[63:56]) && !if_pmp_wait &&
          (pmp_allow_fetch != pmp_raw_fetch))
        $error("slop_core: cached fetch PMP disagrees with pmp_raw_fetch");
      if (fpa_v_q && !fpa_pmp_wait && (fpa_allow != pmp_raw_fpa))
        $error("slop_core: cached prefetch PMP disagrees with pmp_raw_fpa");
      if (data_access && mmu_d_ok && !vls_misalign && !(|mmu_d_pa[63:56]) &&
          !mem_pmp_wait && (pmp_allow_data != pmp_raw_data))
        $error("slop_core: cached data PMP disagrees with pmp_raw_data");
      if (walk_req && !walk_pmp_wait && (pmp_allow_walk != pmp_raw_walk))
        $error("slop_core: cached walk PMP disagrees with pmp_raw_walk");
    end
`endif
  end else begin : g_pmp_comb
    /* verilator lint_off UNUSEDSIGNAL */
    wire unused_pmp_unif = pmp_unif_a ^ pmp_unif_b ^ pmp_unif_c ^
                           pmp_sh_allow ^ pmp_sh_unif;
    /* verilator lint_on UNUSEDSIGNAL */
    assign pmp_sh_addr = 64'd0;
    assign pmp_sh_acc  = 2'd0;
    assign pmp_sh_priv = 2'd0;
    assign pmp_sh_wide = 1'b0;
    assign pmp_allow_fetch = pmp_raw_fetch;
    assign fpa_allow       = pmp_raw_fpa;
    assign pmp_allow_data  = pmp_raw_data;
    assign pmp_allow_walk  = pmp_raw_walk;
    assign if_pmp_wait     = 1'b0;
    assign fpa_pmp_wait    = 1'b0;
    assign mem_pmp_wait    = 1'b0;
    assign walk_pmp_wait   = 1'b0;
  end

  // ------------------------------------------------------------
  // MMU (Sv39 + Svnapot TLB and walker)
  // ------------------------------------------------------------
  // FPGA_TIMING (#53) step 5: registered data translation. The MMU's
  // D outputs (mmu_d_*) are its register of a lookup on the dl_* port,
  // so MEM's PMP check, request and exception logic start from flops.
  // The port serves, by a select from flops only:
  // - MEM, while its access waits for a usable translation (miss,
  //   walk in progress, or a capture invalidated by a TLB update):
  //   the register reloads with MEM's own lookup every cycle (replay;
  //   +1 cycle per data walk);
  // - MEM, for a vector load/store element about to be accessed (RD
  //   with elements left, RW): the element address comes from flops,
  //   so non-indexed elements cost no cycle. An indexed element's
  //   address needs the index read, so its RD/RW capture is not
  //   valid and ACC replays once (+1 cycle per active element);
  // - otherwise EX: its address from a dedicated adder (equal to
  //   alu_result for every memory op) in EX's translation context,
  //   captured on the EX->MEM edge. Context is unchanged until MEM
  //   is done with it: CSR writes (EX) wait for !mem_stall, xRET and
  //   SFENCE flush younger instructions, and traps flush everything.
  // A port that served MEM always holds MEM (mem_stall), so the EX
  // capture is never lost.
  logic [63:0] ex_agu_addr;
  if (FPGA_TIMING) begin : g_dl
    logic        dl_hlv;
`ifdef SYNTHESIS
    (* keep = "true" *) logic [63:0] ex_rs1_agu;
`else
    logic [63:0] ex_rs1_agu;
`endif
    logic [63:0] agu;
    assign ex_rs1_agu  = (idex_fwd_m1_q && !exmem_exc_q) ? exmem_result_q :
                         (idex_fwd_w1_q && !memwb_exc_q) ? memwb_result_q : idex_rs1_q;
    assign agu         = ex_rs1_agu + idex_imm_q;
    assign ex_agu_addr = agu;
    assign dl_mem = (data_xlate && !mmu_d_ok && !mmu_d_fault) ||
                    (vls_is && (((vls_ph == VLS_RD) && vls_in_range) ||
                                (vls_ph == VLS_RW) || (vls_ph == VLS_IDX)));
    assign dl_hlv = dl_mem ? exmem_ctrl_q.hlv : idex_ctrl_q.hlv;
    assign dl_va = dl_mem ? mem_va : agu;
    assign dl_write = dl_mem ? exmem_ctrl_q.mem_write : idex_ctrl_q.mem_write;
    assign dl_exec = dl_mem ? exmem_ctrl_q.hlvx : idex_ctrl_q.hlvx;
    assign dl_priv = dl_hlv ? (csr_spvp ? 2'b01 : 2'b00) : eff_priv_data;
    assign dl_virt = dl_hlv ? 1'b1 : dvirt;
    assign dl_satp = dl_hlv ? csr_vsatp : csr_satp;
    assign dl_sum = dl_hlv ? csr_vs_sum : csr_sum;
    assign dl_mxr = dl_hlv ? (csr_vs_mxr || csr_hs_mxr) : csr_mxr;
    assign dl_ld = dl_mem || (!trap_take && !freeze && !mem_stall);
    assign dl_vld = !(dl_mem && vls_is && vls_indexed && (vls_ph != VLS_ACC));
`ifndef SYNTHESIS
    always_ff @(posedge clk_i) begin
      if (chk_armed && idex_valid_q &&
          (idex_ctrl_q.mem_read || idex_ctrl_q.mem_write) &&
          (agu != alu_result))
        $error("slop_core: memory-op AGU differs from alu_result");
      if (chk_armed && dl_mem && !trap_take && !freeze && !mem_stall)
        $error("slop_core: MEM moved on while the D port served it");
    end
`endif
  end else begin : g_dl_off
    assign ex_agu_addr = alu_result;
    assign dl_va = 64'd0;
    assign dl_write = 1'b0;
    assign dl_exec = 1'b0;
    assign dl_priv = 2'd0;
    assign dl_virt = 1'b0;
    assign dl_satp = 64'd0;
    assign dl_sum = 1'b0;
    assign dl_mxr = 1'b0;
    assign dl_mem = 1'b0;
    assign dl_ld = 1'b0;
    assign dl_vld = 1'b0;
  end

  slop_mmu #(
      .FPGA_TIMING   (FPGA_TIMING),
      .EXT_IF_CTX_CHG(FPGA_TIMING)
  ) u_mmu (
      .clk_i            (clk_i),
      .rst_ni           (rst_ni),
      .satp_i           (csr_fsatp),
      .d_satp_i         (d_satp_mux),
      .hgatp_i          (csr_hgatp),
      .sum_i            (mmu_sum),
      .mxr_i            (mmu_mxr),
      .hs_mxr_i         (csr_hs_mxr),
      .flush_i          (sfence_fire),
      .abort_i          (trap_take),
      .if_va_i          (fetch_va),
      .if_priv_i        (priv),
      .if_virt_i        (virt),
      .if_pa_o          (mmu_if_pa),
      .if_ok_o          (mmu_if_ok),
      .if_fault_o       (mmu_if_fault),
      .if_fault_page_o  (mmu_if_fault_page),
      .if_fault_guest_o (mmu_if_fault_guest),
      .if_fault_gpa_o   (mmu_if_fault_gpa),
      .d_va_i           (mem_va),
      .d_write_i        (exmem_ctrl_q.mem_write),
      .d_exec_i         (exmem_ctrl_q.hlvx),
      .d_priv_i         (eff_priv_mem),
      .d_virt_i         (eff_virt_mem),
      .d_valid_i        (data_xlate),
      .d_done_i         (!freeze && !mem_stall),
      .d_pa_o           (mmu_d_pa),
      .d_ok_o           (mmu_d_ok),
      .d_fault_o        (mmu_d_fault),
      .d_fault_page_o   (mmu_d_fault_page),
      .d_fault_guest_o  (mmu_d_fault_guest),
      .d_fault_gpa_o    (mmu_d_fault_gpa),
      .dl_va_i          (dl_va),
      .dl_write_i       (dl_write),
      .dl_exec_i        (dl_exec),
      .dl_priv_i        (dl_priv),
      .dl_virt_i        (dl_virt),
      .dl_satp_i        (dl_satp),
      .dl_sum_i         (dl_sum),
      .dl_mxr_i         (dl_mxr),
      .dl_mem_i         (dl_mem),
      .dl_ld_i          (dl_ld),
      .dl_vld_i         (dl_vld),
      .walk_req_o       (walk_req),
      .walk_abandon_o   (walk_abandon),
      .walk_lock_o      (walk_lock),
      .walk_addr_o      (walk_addr),
      .walk_we_o        (walk_we),
      .walk_wdata_o     (walk_wdata),
      .walk_acc_o       (walk_acc),
      .walk_grant_i     (walk_grant),
      .walk_rdata_i     (FPGA_TIMING ? walk_rdata_q : drsp_rdata_i),
      .walk_pmp_allow_i (pmp_allow_walk),
      .adue_dis_i       (csr_adue_dis),
      .vs_adue_dis_i    (csr_vs_adue_dis),
      .if_ctx_chg_i     (csr_if_ctx_chg)
  );

  // ------------------------------------------------------------
  // PC and pipeline registers
  // ------------------------------------------------------------
  always_comb begin
    if (flush)                             pc_d = redirect_pc;
    else if (stall || freeze || fetch_stall || straddle_enter ||
             ex_hold)
                                           pc_d = pc_q;
    else if (fetch_fault)                  pc_d = pc_q + 64'd4;
    else                                   pc_d = bp_taken ? bp_target : bp_seq;
  end

  // Predictor state. The counters learn when a branch leaves EX. IF
  // pushes and pops the return stack ahead of EX; after a flush or a
  // trap its pointer restarts from EX's, which only counts calls and
  // returns that were really executed.
  logic       ex_done, ex_link_rd, ex_link_rs1, ex_call, ex_ret_jalr;
  logic       if_jump, ifq_issue, ifq_left;
  logic [1:0] ras_arch_d;
  assign ex_done = idex_valid_q && !idex_exc_q && !ex_illegal && !trap_take &&
                   !freeze && !mem_stall && !ex_hold;
  assign ex_link_rd  = (idex_rd_q == 5'd1) || (idex_rd_q == 5'd5);
  assign ex_link_rs1 = (idex_rs1_addr_q == 5'd1) || (idex_rs1_addr_q == 5'd5);
  assign ex_call = ex_done && (idex_ctrl_q.jal || idex_ctrl_q.jalr) && ex_link_rd;
  assign ex_ret_jalr = ex_done && idex_ctrl_q.jalr && ex_link_rs1 && !ex_link_rd;
  assign ras_arch_d = ras_arch_q + 2'(ex_call) - 2'(ex_ret_jalr);
  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      for (int i = 0; i < 64; i++) bht_q[i] <= 2'b01;
      for (int i = 0; i < int'(RAS); i++) ras_q[i] <= 64'd0;
      ras_sp_q <= 2'd0;
      ras_arch_q <= 2'd0;
    end else begin
      if (ex_done && idex_ctrl_q.branch) begin
        if (branch_taken) begin
          if (bht_q[idex_pc_q[6:1]] != 2'b11) bht_q[idex_pc_q[6:1]] <= bht_q[idex_pc_q[6:1]] + 2'd1;
        end else begin
          if (bht_q[idex_pc_q[6:1]] != 2'b00) bht_q[idex_pc_q[6:1]] <= bht_q[idex_pc_q[6:1]] - 2'd1;
        end
      end
      ras_arch_q <= ras_arch_d;
      if (if_redirect) begin
        ras_sp_q <= ras_arch_d;
      end else if (if_consume && !straddle_enter && !fetch_fault) begin
        if (bp_call) begin
          ras_q[ras_sp_q] <= bp_seq;
          ras_sp_q <= ras_sp_q + 2'd1;
        end else if (bp_ret) begin
          ras_sp_q <= ras_sp_q - 2'd1;
        end
      end
    end
  end

  // FENCE.I marker travelling with EX/MEM (qualified by
  // exmem_valid_q; same update condition as the EX/MEM register).
  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      exmem_fencei_q <= 1'b0;
    end else if (!trap_take && !freeze && !mem_stall) begin
      exmem_fencei_q <= ex_fencei;
    end
  end

  // Fetch-buffer bookkeeping (see fetch_word_ok above). IF
  // consumes on the same condition that loads IF/ID (or enters a
  // straddle) below; when pc_q moves into the next doubleword, slot
  // 1 becomes slot 0 (if_shift). A flush or trap empties the
  // buffer, and so does a CSR write that can change the translation
  // or the PMP (no flush follows it): the buffer holds data fetched,
  // and verdicts reached, under the old state.
  assign if_redirect = trap_take || (flush && !freeze && !mem_stall);
  assign if_consume = !trap_take && !freeze && !mem_stall && !flush &&
                      !stall && !fetch_stall && !ex_hold;
  assign if_shift = if_consume && !straddle_enter && !bp_taken &&
                    pc_q[2] && (pc_q[1] || !fetch_rvc || fetch_fault);
  // A predicted jump leaves the buffer like a flush does.
  assign if_jump = if_consume && !straddle_enter && bp_taken;
  // An uncacheable fetch may have side effects, so it is only made
  // for an instruction that will execute: it waits (slop_icache)
  // until no older instruction is left that could redirect or trap.
  assign ireq_spec_o = ifid_valid_q || idex_valid_q || exmem_valid_q || memwb_valid_q;
  assign fb_kill = if_redirect || if_jump;
  assign ifq_issue = ireq_valid_o && ireq_ready_i;
  assign ifq_left = ifq_pend_q && !irsp_valid_i;  // stays outstanding
  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      for (int s = 0; s < 2; s++) begin
        fb_v_q[s] <= 2'b00;
        fb_q[s] <= 64'd0;
      end
      fb_wide_q <= 1'b0;
      fb_wide1_q <= 1'b0;
      ifq_pend_q <= 1'b0;
      ifq_drop_q <= 1'b0;
      ifq_slot_q <= 1'b0;
      ifq_w1_q <= 1'b0;
      fpa_q <= 61'd0;
      fpa_v_q <= 1'b0;
      fpa_slot_q <= 1'b0;
      fp_known_q <= 2'b00;
      fp_ok_q <= 2'b00;
    end else begin
      // Data. Slot 1 is prefetched only behind a cacheable slot 0, or
      // fetched on demand for a straddle into the next page.
      fb_v_q[0] <= if_shift ? fb_v[1] : fb_v[0];
      fb_q[0]   <= if_shift ? fb_d[1] : fb_d[0];
      fb_v_q[1] <= if_shift ? 2'b00 : fb_v[1];
      fb_q[1]   <= fb_d[1];
      fb_wide_q <= if_shift ? (fb_wide1_q || (rsp_ok && ifq_slot_q && irsp_wide_i))
                            : (fb_wide_q || (rsp_ok && !ifq_slot_q && irsp_wide_i));
      fb_wide1_q <= !if_shift && (fb_wide1_q || (rsp_ok && ifq_slot_q && irsp_wide_i));
      // Outstanding request.
      if (irsp_valid_i) ifq_pend_q <= 1'b0;
      if (ifq_issue) begin
        ifq_pend_q <= 1'b1;
        ifq_drop_q <= 1'b0;
        ifq_slot_q <= need_held || need_slot;
        ifq_w1_q <= ireq_addr_o[2];
      end
      if (if_shift && (ifq_left || ifq_issue)) begin
        // Its slot moves down; a request for the doubleword IF just
        // left (a fetch fault was consumed over it) is stale.
        if (ifq_issue ? (need_held || need_slot) : ifq_slot_q) ifq_slot_q <= 1'b0;
        else ifq_drop_q <= 1'b1;
      end
      // PMP verdicts.
      if (fpa_pmp_wait) begin
        fpa_v_q <= !if_shift || fpa_slot_q;
        fpa_slot_q <= fpa_slot_q && !if_shift;
      end else begin
        fpa_v_q <= fpa_set && (!if_shift || fpa_slot);
        fpa_slot_q <= fpa_slot && !if_shift;
        if (fpa_set) fpa_q <= {mmu_if_pa[63:12], fpa_slot ? pc_q[11:3] + 9'd1 : pc_q[11:3]};
      end
      fp_known_q <= if_shift ? {1'b0, fp_known[1]} : fp_known;
      fp_ok_q <= if_shift ? {1'b0, fp_ok[1]} : fp_ok;
      if (fb_kill) begin
        fb_v_q[0] <= 2'b00;
        fb_v_q[1] <= 2'b00;
        fb_wide_q <= 1'b0;
        fb_wide1_q <= 1'b0;
        fpa_v_q <= 1'b0;
        fp_known_q <= 2'b00;
        if (ifq_left || ifq_issue) ifq_drop_q <= 1'b1;
      end
    end
  end

  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      pc_r <= 64'd0;
      boot_q <= 1'b1;
      ifid_valid_q <= 1'b0;
      idex_valid_q <= 1'b0;
      exmem_valid_q <= 1'b0;
      memwb_valid_q <= 1'b0;
      ifid_pc_q <= 64'd0;
      ifid_pred_q <= 1'b0;
      ifid_ptgt_q <= 64'd0;
      ifid_instr_q <= 32'd0;
      ifid_exc_q <= 1'b0;
      ifid_cause_q <= 64'd0;
      ifid_rvc_q <= 1'b0;
      ifid_parcel_q <= 16'd0;
      ifid_tval_q <= 64'd0;
      ifid_gpa_q <= 64'd0;
      straddle_q <= 1'b0;
      straddle_lo_q <= 16'd0;
      straddle_va_q <= 64'd0;
      idex_rvc_q <= 1'b0;
      idex_pc_q <= 64'd0;
      idex_pred_q <= 1'b0;
      idex_ptgt_q <= 64'd0;
      idex_link_q <= 64'd0;
      idex_fwd_m1_q <= 1'b0;
      idex_fwd_w1_q <= 1'b0;
      idex_fwd_m2_q <= 1'b0;
      idex_fwd_w2_q <= 1'b0;
      idex_ffwd_m1_q <= 1'b0;
      idex_ffwd_w1_q <= 1'b0;
      idex_ffwd_m2_q <= 1'b0;
      idex_ffwd_w2_q <= 1'b0;
      idex_ffwd_m3_q <= 1'b0;
      idex_ffwd_w3_q <= 1'b0;
      idex_csr_wr_intent_q <= 1'b0;
      idex_csr_fctx_q <= 1'b0;
      idex_fencei_q <= 1'b0;
      idex_ctrl_q <= '0;
      idex_imm_q <= 64'd0;
      idex_instr_q <= 32'd0;
      idex_rs1_q <= 64'd0;
      idex_rs2_q <= 64'd0;
      idex_rs1_addr_q <= 5'd0;
      idex_rs2_addr_q <= 5'd0;
      idex_rd_q <= 5'd0;
      idex_exc_q <= 1'b0;
      idex_cause_q <= 64'd0;
      idex_tval_q <= 64'd0;
      idex_gpa_q <= 64'd0;
      exmem_pc_q <= 64'd0;
      exmem_ctrl_q <= '0;
      exmem_result_q <= 64'd0;
      exmem_addr_q <= 64'd0;
      exmem_store_data_q <= 64'd0;
      exmem_rd_q <= 5'd0;
      exmem_exc_q <= 1'b0;
      exmem_gva_q <= 1'b0;
      exmem_cause_q <= 64'd0;
      exmem_tval_q <= 64'd0;
      exmem_gpa_q <= 64'd0;
      exmem_vls_eew_q <= 3'd0;
      exmem_mem_op_q <= 1'b0;
      exmem_vls_op_q <= 1'b0;
      exmem_vls_idx_q <= 1'b0;
      exmem_vls_nidx_q <= 1'b0;
      exmem_mem_sz8_q <= 1'b0;
      exmem_vls_whole8_q <= 1'b0;
      vls_vl10_q <= 10'd0;
      vls_start10_q <= 10'd0;
      memwb_pc_q <= 64'd0;
      memwb_result_q <= 64'd0;
      memwb_rd_q <= 5'd0;
      memwb_reg_write_q <= 1'b0;
      memwb_exc_q <= 1'b0;
      memwb_gva_q <= 1'b0;
      memwb_cause_q <= 64'd0;
      memwb_tval_q <= 64'd0;
      memwb_gpa_q <= 64'd0;
    end else if (trap_take) begin
      // Precise trap entry: redirect and empty the pipeline,
      // including any half-fetched straddled instruction.
      boot_q <= 1'b0;
      pc_r <= trap_target;
      straddle_q <= 1'b0;
      ifid_valid_q <= 1'b0;
      idex_valid_q <= 1'b0;
      exmem_valid_q <= 1'b0;
      memwb_valid_q <= 1'b0;
      ifid_exc_q <= 1'b0;
    end else if (!freeze && !mem_stall) begin
      // (mem_stall holds every pipeline register; the parked
      // MEM access retries once its translation resolves.)
      boot_q <= 1'b0;
      pc_r <= boot_hold ? boot_pc_i : pc_d;

      memwb_valid_q <= exmem_valid_q;
      memwb_pc_q <= exmem_pc_q;
      memwb_result_q <= mem_result;
      memwb_rd_q <= exmem_rd_q;
      memwb_reg_write_q <= exmem_ctrl_q.reg_write;
      memwb_fp_write_q <= exmem_ctrl_q.fp_rd;
      memwb_exc_q <= mem_exc;
      memwb_gva_q <= mem_gva;
      memwb_cause_q <= mem_cause;
      memwb_tval_q <= mem_tval;
      memwb_gpa_q <= mem_gpa;

      exmem_valid_q <= idex_valid_q && !ex_hold;
      exmem_pc_q <= idex_pc_q;
      exmem_ctrl_q <= idex_ctrl_q;
      exmem_result_q <= ex_result;
      exmem_addr_q <= ex_agu_addr;
      exmem_store_data_q <= idex_ctrl_q.fp_rs2 ? ex_frs2 : ex_rs2;
      exmem_vm_q <= idex_instr_q[25];
      exmem_vs2_q <= idex_instr_q[24:20];
      exmem_vec_stride_q <= ex_rs2;
      exmem_vec_nf_q <= idex_instr_q[31:29];
      exmem_vls_eew_q <= ex_vls_eew_code;
      exmem_mem_op_q <= (idex_ctrl_q.mem_read || idex_ctrl_q.mem_write);
      exmem_vls_op_q <= idex_ctrl_q.vec &&
                        (idex_ctrl_q.mem_read || idex_ctrl_q.mem_write);
      exmem_vls_idx_q <= idex_valid_q && !ex_hold && !ex_exc && idex_ctrl_q.vec &&
                         (idex_ctrl_q.mem_read || idex_ctrl_q.mem_write) &&
                         (idex_ctrl_q.bext_op == VLS_INDEXED);
      exmem_vls_nidx_q <= idex_valid_q && !ex_hold && !ex_exc && idex_ctrl_q.vec &&
                          (idex_ctrl_q.mem_read || idex_ctrl_q.mem_write) &&
                          (idex_ctrl_q.bext_op != VLS_INDEXED);
      exmem_mem_sz8_q <= idex_ctrl_q.vec ? (ex_vls_eew_code[1:0] == 2'b11)
                                         : (idex_ctrl_q.funct3[1:0] == 2'b11);
      exmem_vls_whole8_q <= idex_ctrl_q.vec &&
                            (idex_ctrl_q.bext_op == VLS_WHOLE) &&
                            (idex_ctrl_q.funct3 == 3'b111) &&
                            (ex_agu_low3 == 3'd0);
      vls_vl10_q <= ex_vls_vl10;
      vls_start10_q <= ex_vls_start10;
      exmem_rd_q <= idex_rd_q;
      exmem_exc_q <= ex_exc;
      exmem_gva_q <= ex_gva;
      exmem_cause_q <= ex_cause;
      exmem_tval_q <= ex_tval;
      exmem_gpa_q <= ex_gpa;

      begin
        logic       nxt_m_gpr, nxt_w_gpr, nxt_m_fpr, nxt_w_fpr;
        logic [4:0] nxt_rs1, nxt_rs2, nxt_rs3;
        nxt_m_gpr = idex_valid_q && !ex_hold && idex_ctrl_q.reg_write &&
                    !idex_ctrl_q.mem_read && (idex_rd_q != 5'd0);
        nxt_w_gpr = exmem_valid_q && exmem_ctrl_q.reg_write &&
                    (exmem_rd_q != 5'd0);
        nxt_m_fpr = idex_valid_q && !ex_hold && idex_ctrl_q.fp_rd &&
                    !idex_ctrl_q.mem_read;
        nxt_w_fpr = exmem_valid_q && exmem_ctrl_q.fp_rd;
        nxt_rs1   = ex_hold ? idex_rs1_addr_q : id_rs1;
        nxt_rs2   = ex_hold ? idex_rs2_addr_q : id_rs2;
        nxt_rs3   = ex_hold ? idex_rs3_addr_q : id_rs3;
        idex_fwd_m1_q  <= !ex_hold && nxt_m_gpr && (idex_rd_q == nxt_rs1);
        idex_fwd_w1_q  <= nxt_w_gpr && (exmem_rd_q == nxt_rs1);
        idex_fwd_m2_q  <= !ex_hold && nxt_m_gpr && (idex_rd_q == nxt_rs2);
        idex_fwd_w2_q  <= nxt_w_gpr && (exmem_rd_q == nxt_rs2);
        idex_ffwd_m1_q <= !ex_hold && nxt_m_fpr && (idex_rd_q == nxt_rs1);
        idex_ffwd_w1_q <= nxt_w_fpr && (exmem_rd_q == nxt_rs1);
        idex_ffwd_m2_q <= !ex_hold && nxt_m_fpr && (idex_rd_q == nxt_rs2);
        idex_ffwd_w2_q <= nxt_w_fpr && (exmem_rd_q == nxt_rs2);
        idex_ffwd_m3_q <= !ex_hold && nxt_m_fpr && (idex_rd_q == nxt_rs3);
        idex_ffwd_w3_q <= nxt_w_fpr && (exmem_rd_q == nxt_rs3);
      end

      if (ex_hold) begin
        // Hold the EX instruction (a vector op re-executes next
        // cycle against the updated VRF; a multi-cycle unit keeps
        // working). Refresh its source operands with this
        // cycle's forwarded values: the producers keep draining
        // through MEM/WB and would fall out of forwarding range.
        idex_rs1_q <= ex_rs1;
        idex_rs2_q <= ex_rs2;
        idex_frs1_q <= ex_frs1;
        idex_frs2_q <= ex_frs2;
        idex_frs3_q <= ex_frs3;
      end else if (stall || flush) begin
        idex_valid_q <= 1'b0;
      end else if (irq_inject) begin
        // The fetched instruction has not executed; epc will
        // point at it so it re-executes after the handler.
        idex_valid_q <= 1'b1;
        idex_pc_q <= ifid_pc_q;
        idex_link_q <= 64'd0;
        idex_ctrl_q <= '0;
        idex_imm_q <= 64'd0;
        idex_instr_q <= 32'd0;
        idex_rvc_q <= 1'b0;
        idex_pred_q <= 1'b0;
        idex_rs1_q <= 64'd0;
        idex_rs2_q <= 64'd0;
        idex_rs1_addr_q <= 5'd0;
        idex_rs2_addr_q <= 5'd0;
        idex_rd_q <= 5'd0;
        idex_csr_wr_intent_q <= 1'b0;
        idex_csr_fctx_q <= 1'b0;
        idex_fencei_q <= 1'b0;
        idex_exc_q <= 1'b1;
        idex_cause_q <= irq_cause;
        idex_tval_q <= 64'd0;
        idex_gpa_q <= 64'd0;
      end else begin
        idex_valid_q <= ifid_valid_q;
        idex_pc_q <= ifid_pc_q;
        idex_link_q <= ifid_link;
        idex_ctrl_q <= ifid_exc_q ? '0 : id_ctrl;
        idex_imm_q <= id_imm;
        idex_instr_q <= ifid_rvc_q ? {16'b0, ifid_parcel_q}
                                   : ifid_instr_q;
        idex_rvc_q <= ifid_rvc_q;
        idex_pred_q <= ifid_pred_q;
        idex_ptgt_q <= ifid_ptgt_q;
        idex_rs1_q <= id_rs1_val;
        idex_rs2_q <= id_rs2_val;
        idex_frs1_q <= id_frs1_val;
        idex_frs2_q <= id_frs2_val;
        idex_frs3_q <= id_frs3_val;
        idex_rs3_addr_q <= id_rs3;
        idex_rs1_addr_q <= id_rs1;
        idex_rs2_addr_q <= id_rs2;
        idex_rd_q <= id_rd;
        idex_csr_wr_intent_q <= !ifid_exc_q && id_csr_wr_intent;
        idex_csr_fctx_q <= !ifid_exc_q && id_csr_fctx;
        idex_fencei_q <= id_fencei;
        idex_exc_q <= id_exc;
        idex_cause_q <= id_cause;
        idex_tval_q <= id_tval;
        idex_gpa_q <= id_gpa;
      end

      if (flush) begin
        ifid_valid_q <= 1'b0;
        ifid_exc_q <= 1'b0;
        straddle_q <= 1'b0;
      end else if (!stall && !fetch_stall && !ex_hold) begin
        if (straddle_enter) begin
          // Hold the low parcel; complete it next cycle.
          ifid_valid_q <= 1'b0;
          ifid_exc_q <= 1'b0;
          straddle_q <= 1'b1;
          straddle_lo_q <= parcel16;
          straddle_va_q <= pc_q + 64'd2;
        end else begin
          ifid_valid_q <= 1'b1;
          ifid_pc_q <= pc_q;
          ifid_instr_q <= fetch_fault ? 32'd0 : fetch_instr;
          ifid_exc_q <= fetch_fault;
          ifid_cause_q <= fetch_cause;
          ifid_rvc_q <= fetch_rvc && !fetch_fault;
          ifid_pred_q <= bp_taken;
          ifid_ptgt_q <= bp_target;
          ifid_parcel_q <= parcel16;
          ifid_tval_q <= fetch_tval;
          ifid_gpa_q <= mmu_if_fault_guest ? mmu_if_fault_gpa : 64'd0;
          straddle_q <= 1'b0;
        end
      end else if (fetch_stall && !stall && !ex_hold) begin
        // Walker is resolving this PC: bubble ID until it lands.
        ifid_valid_q <= 1'b0;
        ifid_exc_q <= 1'b0;
      end
    end
  end

`ifndef SYNTHESIS
  // ------------------------------------------------------------
  // Commit trace (simulation only, issue #8)
  // ------------------------------------------------------------
  // With the plusarg +slop_trace=<file>, every retired
  // instruction and every trap taken is written to <file>, one
  // line each (the DUT side of the riscv-dv regression,
  // scripts/riscv_dv_regress.sh; format in docs/VERIFICATION.md):
  //   I <cycle> <priv> <pc> <insn> [x<n>=<v>] [f<n>=<v>]
  //     [c<csr>=<v>] [m<va>:<bytes>=<v>] [v<n>=<VLEN bits>]...
  //   E <cycle> <priv> <epc> <cause> <tval>
  // An instruction retires in WB on the minstret condition
  // (memwb_valid_q && !memwb_exc_q && !mem_stall). What MEM/WB
  // does not carry (instruction bits, privilege, and the CSR,
  // fflags, store and VRF side effects) rides along in shadow
  // registers loaded under the pipeline registers' own update
  // conditions. Nothing here feeds back into the design; without
  // the plusarg nothing is written. The block is compiled only in builds
  // with +define+SLOP_COMMIT_TRACE (core_tb, sim/Makefile): Verilator
  // aborts a $value$plusargs call in a harness that never called
  // commandArgs (e.g. fpga_ocl_tb), and non-trace builds skip elaborating
  // the 32 KiB trace shadow arrays.
`ifdef SLOP_COMMIT_TRACE
  int          tr_fd;
  initial begin
    string path;
    tr_fd = 0;
    if ($value$plusargs("slop_trace=%s", path)) begin
      tr_fd = $fopen(path, "w");
      if (tr_fd == 0) $error("slop_core: cannot open trace file %s", path);
    end
  end
  final if (tr_fd != 0) $fclose(tr_fd);

  logic [63:0] tr_cycle_q;
  always @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni)         tr_cycle_q <= 64'd0;
    else if (tr_fd != 0) tr_cycle_q <= tr_cycle_q + 64'd1;
  end

  // Shadow of the VRF: every write (vector unit or MEM
  // sequencer), byte-masked, so a retiring vector instruction
  // can log the whole registers it wrote.
  logic [63:0] tr_vrf_q [256];
  initial for (int i = 0; i < 256; i++) tr_vrf_q[i] = 64'd0;
  always @(posedge clk_i) begin
    if ((tr_fd != 0) && vrf_we) begin
      for (int b = 0; b < 8; b++) begin
        if (vrf_wbe[b]) tr_vrf_q[vrf_wa][b*8 +: 8] <= vrf_wd[b*8 +: 8];
      end
    end
  end
  // VRF rows (registers) written this cycle, by owner: the
  // vector unit serves the instruction in EX, the load/store
  // sequencer the one in MEM (never both in one cycle).
  logic [31:0] tr_vu_row, tr_vls_row;
  assign tr_vu_row = (vrf_we && !vls_is) ? (32'd1 << vrf_wa[7:3]) : 32'd0;
  assign tr_vls_row = (vrf_we && vls_is) ? (32'd1 << vrf_wa[7:3]) : 32'd0;

  // Scalar store issued by the instruction in MEM (its final,
  // write phase for an AMO; a failing SC issues none).
  logic tr_st_fire;
  assign tr_st_fire = mem_issue && dreq_ready_i && mem_write_phase &&
                      !mem_fencei && !vls_is;
  logic [4:0] tr_ff_flags;
  assign tr_ff_flags = vec_fflags_we ? vec_fflags : fpu_flags;
  // The pipeline registers advance (EX->MEM->WB) at this edge.
  logic tr_adv;
  assign tr_adv = !trap_take && !freeze && !mem_stall;

  logic [31:0] tr_x_vregs_q;  // rows the EX instruction wrote so far
  logic [31:0] tr_m_instr_q, tr_w_instr_q;
  logic        tr_m_rvc_q, tr_w_rvc_q;
  logic [1:0]  tr_m_priv_q, tr_w_priv_q;
  logic        tr_m_csr_q, tr_w_csr_q;
  logic [11:0] tr_w_csr_addr_q;
  logic [63:0] tr_w_csr_val_q;
  logic        tr_m_ff_q, tr_w_ff_q;
  logic [4:0]  tr_m_ffv_q, tr_w_ffv_q;
  logic [31:0] tr_m_vregs_q, tr_w_vregs_q;
  logic        tr_m_st_q, tr_w_st_q;
  logic [63:0] tr_m_st_addr_q, tr_w_st_addr_q;
  logic [63:0] tr_m_st_data_q, tr_w_st_data_q;
  logic [1:0]  tr_m_st_size_q, tr_w_st_size_q;
  always @(posedge clk_i) if (tr_fd != 0) begin
    if (trap_take || ex_advance) tr_x_vregs_q <= 32'd0;
    else                         tr_x_vregs_q <= tr_x_vregs_q | tr_vu_row;
    if (tr_adv) begin
      // MEM -> WB. A CSR write committed at the previous edge
      // (EX->MEM), so the CSR unit's trace read mux now shows
      // the written CSR's new value.
      tr_w_instr_q <= tr_m_instr_q;
      tr_w_rvc_q <= tr_m_rvc_q;
      tr_w_priv_q <= tr_m_priv_q;
      tr_w_csr_q <= tr_m_csr_q;
      tr_w_csr_addr_q <= u_csr.trace_waddr_q;
      tr_w_csr_val_q <= u_csr.trace_wval;
      tr_w_ff_q <= tr_m_ff_q;
      tr_w_ffv_q <= tr_m_ffv_q;
      tr_w_vregs_q <= tr_m_vregs_q | tr_vls_row;
      tr_w_st_q <= tr_m_st_q;
      tr_w_st_addr_q <= tr_m_st_addr_q;
      tr_w_st_data_q <= tr_m_st_data_q;
      tr_w_st_size_q <= tr_m_st_size_q;
      // EX -> MEM (privilege as executed: xRET changes it at
      // this very edge).
      tr_m_instr_q <= idex_instr_q;
      tr_m_rvc_q <= idex_rvc_q;
      tr_m_priv_q <= priv;
      tr_m_csr_q <= csr_we;
      tr_m_ff_q <= (csr_fflags_we || vec_fflags_we) && (tr_ff_flags != 5'd0);
      tr_m_ffv_q <= u_csr.fflags_q | tr_ff_flags;
      tr_m_vregs_q <= tr_x_vregs_q | tr_vu_row;
      tr_m_st_q <= 1'b0;
    end else begin
      // MEM holds (its access is in flight): collect its effects.
      tr_m_vregs_q <= tr_m_vregs_q | tr_vls_row;
      if (tr_st_fire) begin
        tr_m_st_q <= 1'b1;
        tr_m_st_addr_q <= mem_va;
        tr_m_st_data_q <= eff_store_data;
        tr_m_st_size_q <= exmem_ctrl_q.funct3[1:0];
      end
    end
  end

  // The rows the WB instruction wrote, captured as it enters WB
  // (with this edge's VRF write merged in). The shadow itself can
  // change before the instruction retires: a younger vector load
  // in MEM stalls retirement while it writes the VRF, possibly the
  // same registers.
  function automatic logic [63:0] tr_merge(input logic [63:0] old_w,
                                           input logic [63:0] wd,
                                           input logic [7:0] be);
    logic [63:0] w;
    w = old_w;
    for (int b = 0; b < 8; b++) if (be[b]) w[b*8 +: 8] = wd[b*8 +: 8];
    return w;
  endfunction
  logic [31:0] tr_w_rows_next;
  assign tr_w_rows_next = tr_m_vregs_q | tr_vls_row;
  // Packed: Verilator 5.020 rejects delayed assignments to an
  // unpacked array inside a for loop (BLKLOOPINIT).
  logic [255:0][63:0] tr_w_vsnap_q;
  initial for (int i = 0; i < 256; i++) tr_w_vsnap_q[i] = 64'd0;
  always @(posedge clk_i) begin
    if ((tr_fd != 0) && tr_adv && (tr_w_rows_next != 32'd0)) begin
      for (int i = 0; i < 256; i++) begin
        if (tr_w_rows_next[i / 8]) begin
          tr_w_vsnap_q[i] <= (vrf_we && (vrf_wa == 8'(i)))
                             ? tr_merge(tr_vrf_q[i], vrf_wd, vrf_wbe)
                             : tr_vrf_q[i];
        end
      end
    end
  end

  always @(posedge clk_i) begin
    if ((tr_fd != 0) && chk_live_q) begin
      if (memwb_valid_q && !memwb_exc_q && !mem_stall && !freeze) begin
        if (tr_w_rvc_q) begin
          $fwrite(tr_fd, "I %0d %0d %h %h", tr_cycle_q, tr_w_priv_q,
                  memwb_pc_q, tr_w_instr_q[15:0]);
        end else begin
          $fwrite(tr_fd, "I %0d %0d %h %h", tr_cycle_q, tr_w_priv_q,
                  memwb_pc_q, tr_w_instr_q);
        end
        if (memwb_reg_write_q && (memwb_rd_q != 5'd0))
          $fwrite(tr_fd, " x%0d=%h", memwb_rd_q, memwb_result_q);
        if (memwb_fp_write_q)
          $fwrite(tr_fd, " f%0d=%h", memwb_rd_q, memwb_result_q);
        if (tr_w_csr_q)
          $fwrite(tr_fd, " c%h=%h", tr_w_csr_addr_q, tr_w_csr_val_q);
        if (tr_w_ff_q)
          $fwrite(tr_fd, " c001=%h", {59'd0, tr_w_ffv_q});
        if (tr_w_st_q)
          $fwrite(tr_fd, " m%h:%0d=%h", tr_w_st_addr_q,
                  4'd1 << tr_w_st_size_q, tr_w_st_data_q);
        for (int r = 0; r < 32; r++) begin
          if (tr_w_vregs_q[r]) begin
            $fwrite(tr_fd, " v%0d=", r);
            for (int w = 7; w >= 0; w--) begin
              $fwrite(tr_fd, "%h", tr_w_vsnap_q[8'(r * 8 + w)]);
            end
          end
        end
        $fwrite(tr_fd, "\n");
      end
      if (trap_take) begin
        $fwrite(tr_fd, "E %0d %0d %h %h %h\n", tr_cycle_q, tr_w_priv_q,
                memwb_pc_q, memwb_cause_q, memwb_tval_q);
      end
    end
  end
`endif
`endif
endmodule
`default_nettype wire
