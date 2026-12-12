// Registers whose load Circus does not name, and a guard that follows text
// outside ASCII. viewer/test/e2e.py traces each of them over run.vcd.
module edges (
  input  logic       clk_a, clk_b,
  input  logic       en, hold,
  input  logic [3:0] a, b,
  output logic [3:0] two,
  output logic [3:0] part,
  output logic [3:0] gated,
  output logic [3:0] kept
);
  // Two clocks: either edge may have loaded it.
  always @(posedge clk_a or posedge clk_b)
    if (en) two <= a;
    else    two <= b;

  // One edge, which loads one bit.
  always @(posedge clk_a) part[0] <= 1'b1;

  // An event that Circus does not evaluate.
  always @(posedge clk_a iff en) gated <= a;

  always @(posedge clk_a)
    /* gelé, 保持 🔒 */ if (en && !hold) kept <= a;
endmodule
