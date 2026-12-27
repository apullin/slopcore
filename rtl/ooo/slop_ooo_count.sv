// How many bits of v_i are set (up to 18 bits): is_o[k] for exactly k,
// is_o[MOST] for MOST or more. Three LUT levels at most: three bits to a
// number, three numbers to one, two to the answer. Written as tables,
// because an adder would become a carry chain.
`default_nettype none
module slop_ooo_count #(
    parameter int N    = 16,
    parameter int MOST = 2
) (
    input  wire  [N-1:0]  v_i,
    output logic [MOST:0] is_o
);
  logic [17:0]     v;
  logic [5:0][1:0] three;
  logic [1:0][3:0] nine;
  assign v = 18'(v_i);
  always_comb begin
    for (int g = 0; g < 6; g++)
      three[g] = {(v[3*g] && v[3*g+1]) || (v[3*g] && v[3*g+2]) || (v[3*g+1] && v[3*g+2]),
                  ^v[3*g+:3]};
    nine = '0;
    for (int h = 0; h < 2; h++)
      for (int t = 0; t < 64; t++)
        if ({three[3*h+2], three[3*h+1], three[3*h]} == 6'(t))
          nine[h] = (t / 16 + t / 4 % 4 + t % 4 > MOST) ? 4'(MOST) : 4'(t / 16 + t / 4 % 4 + t % 4);
    is_o = '0;
    for (int a = 0; a <= MOST; a++)
      for (int b = 0; b <= MOST; b++)
        if ((nine[0] == 4'(a)) && (nine[1] == 4'(b))) is_o[(a + b > MOST) ? MOST : a + b] = 1'b1;
  end
endmodule
`default_nettype wire
