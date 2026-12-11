module producer (
  input  logic  clk,
  input  logic  rst_n,
  stream_if.src out
);
  logic [7:0] count;

  always_ff @(posedge clk or negedge rst_n)
    if (!rst_n) count <= '0;
    else if (out.valid && out.ready) count <= count + 8'd1;

  assign out.valid = 1'b1;
  assign out.data = count;
endmodule

module consumer (
  input  logic       clk,
  stream_if.dst      in,
  output logic [7:0] last
);
  assign in.ready = 1'b1;

  always_ff @(posedge clk)
    if (in.valid && in.ready) last <= in.data;
endmodule

module top (
  input  logic       clk,
  input  logic       rst_n,
  output logic [7:0] last
);
  stream_if #(.W(8)) s (.clk(clk));

  producer u_p (.clk, .rst_n, .out(s));
  consumer u_c (.clk(clk), .in(s), .last(last));
endmodule
