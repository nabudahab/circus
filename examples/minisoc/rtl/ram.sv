// ram: sixteen 16-bit words, written at the clock edge, read combinationally.
// Words are not reset, so a read before the first write returns X.
module ram (
  input  logic        clk,
  // Target bundle "s".
  input  logic        s_valid,
  output logic        s_ready,
  input  logic        s_we,
  input  logic [15:0] s_addr,
  input  logic [15:0] s_wdata,
  output logic [15:0] s_rdata
);
  // Packed so the waveform records every word.
  logic [15:0][15:0] mem_q;

  assign s_ready = 1'b1;
  assign s_rdata = mem_q[s_addr[3:0]];

  always_ff @(posedge clk) begin
    if (s_valid && s_we) mem_q[s_addr[3:0]] <= s_wdata;
  end
endmodule
