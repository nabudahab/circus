// One module at two widths: each width is its own module in the graph.
module stage #(parameter int W = 8) (
  input  logic         clk,
  input  logic [W-1:0] d,
  output logic [W-1:0] q
);
  always_ff @(posedge clk) q <= d;
endmodule

module params (
  input  logic        clk,
  input  logic [38:0] d,
  output logic [38:0] q_wide,
  output logic [31:0] q_a,
  output logic [31:0] q_b
);
  stage #(.W(32)) u_a (.clk, .d(d[31:0]), .q(q_a));
  stage #(.W(39)) u_wide (.clk, .d, .q(q_wide));
  stage #(.W(32)) u_b (.clk, .d(d[31:0]), .q(q_b));
endmodule
