// =============================================================================
// pwm_counter.sv - Programmable clock-divider / period counter (counts 0..period)
// =============================================================================
module pwm_counter (
  input  logic       clk,
  input  logic       rst_n,
  input  logic       run_en,
  input  logic [3:0] period,
  output logic [3:0] cnt,
  output logic       wrap
);
  assign wrap = run_en && (cnt >= period);

  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      cnt <= 4'd0;
    end else if (!run_en) begin
      cnt <= 4'd0;
    end else if (cnt >= period) begin
      cnt <= 4'd0;
    end else begin
      cnt <= cnt + 4'd1;
    end
  end
endmodule
