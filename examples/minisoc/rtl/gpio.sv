// gpio: one 16-bit output register. Every address in its range selects it.
module gpio (
  input  logic        clk,
  input  logic        rst_n,
  // Target bundle "s".
  input  logic        s_valid,
  output logic        s_ready,
  input  logic        s_we,
  input  logic [15:0] s_addr,
  input  logic [15:0] s_wdata,
  output logic [15:0] s_rdata,
  // Pins.
  output logic [15:0] gpio_out
);
  logic [15:0] out_q;

  assign s_ready  = 1'b1;
  assign s_rdata  = out_q;
  assign gpio_out = out_q;

  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n)                out_q <= 16'h0000;
    else if (s_valid && s_we)  out_q <= s_wdata;
  end
endmodule
