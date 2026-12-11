module top #(parameter int WIDTH = 4) (
  input  logic             clk,
  input  logic             rst,
  input  logic [WIDTH-1:0] in_a,
  output logic [WIDTH-1:0] out_a,
  output logic [WIDTH-1:0] out_b
);
  mid #(.W(WIDTH)) u_m0 (.clk, .rst, .x(in_a), .y(out_a), .odd());
`ifdef SECOND_STAGE
  mid #(.W(WIDTH)) u_m1 (.clk(clk), .rst(rst), .x(out_a[WIDTH-1:0]), .y(out_b), .odd());
`else
  assign out_b = out_a;
`endif
endmodule
