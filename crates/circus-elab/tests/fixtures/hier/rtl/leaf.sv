`include "defs.svh"

module leaf #(parameter int W = 4) (
  input  logic         clk,
  input  logic         rst,
  input  logic [W-1:0] din,
  output logic [W-1:0] dout
);
  always_ff @(posedge clk or posedge rst)
    if (rst) dout <= `LEAF_RESET;
    else     dout <= din;
endmodule
