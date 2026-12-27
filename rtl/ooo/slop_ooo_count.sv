// How many bits of v_i are set, up to 18: at_least_o[k] for k or more.
// Three LUT levels: three bits to a number, three numbers to one, two to
// the answer. Written as tables, because every adder would become a carry
// chain. MOST up to 7 keeps the last table in one LUT.
`default_nettype none
module slop_ooo_count #(
    parameter int N    = 16,
    parameter int MOST = 2
) (
    input  wire  [N-1:0]  v_i,
    output wire  [MOST:0] at_least_o
);
  localparam int W = $clog2(MOST + 1);

  // The sum of n numbers of w bits each, packed in i, but MOST at most.
  function automatic int sum(input int i, input int n, input int w);
    sum = 0;
    for (int p = 0; p < n; p++) sum += (i >> (p * w)) % (1 << w);
    if (sum > MOST) sum = MOST;
  endfunction
  function automatic logic [63:0] nine_table(input int b);
    for (int i = 0; i < 64; i++) nine_table[i] = 1'(sum(i, 3, 2) >> b);
  endfunction
  function automatic logic [2**(2*W)-1:0] all_table(input int k);
    for (int i = 0; i < 2 ** (2 * W); i++) all_table[i] = (sum(i, 2, W) >= k);
  endfunction

  logic [17:0]       v;
  logic [5:0][1:0]   three;
  logic [1:0][W-1:0] nine;
  assign v = 18'(v_i);
  for (genvar g = 0; g < 6; g++) begin : g_three
    assign three[g] = {(v[3*g] && v[3*g+1]) || (v[3*g+2] && (v[3*g] || v[3*g+1])), ^v[3*g+:3]};
  end
  for (genvar h = 0; h < 2; h++) begin : g_nine
    for (genvar b = 0; b < W; b++) begin : g_bit
      localparam logic [63:0] TABLE = nine_table(b);
      wire [5:0] at = three[3*h+:3];
      assign nine[h][b] = TABLE[at];
    end
  end
  for (genvar k = 0; k <= MOST; k++) begin : g_at_least
    localparam logic [2**(2*W)-1:0] TABLE = all_table(k);
    assign at_least_o[k] = TABLE[nine];
  end
endmodule
`default_nettype wire
