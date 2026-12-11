module mid #(parameter int W = 4) (
  input  logic         clk,
  input  logic         rst,
  input  logic [W-1:0] x,
  output logic [W-1:0] y,
  output logic         odd
);
  logic [W-1:0] stage;

  leaf #(.W(W)) u_leaf (
    .clk  (clk),
    .rst  (rst),
    .din  (x ^ stage),
    .dout (stage)
  );

  assign y = stage;
  assign odd = ^stage;
endmodule
