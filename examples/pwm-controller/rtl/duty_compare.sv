// =============================================================================
// duty_compare.sv - Combinational PWM pulse comparator (pwm_out = cnt < threshold)
// =============================================================================
module duty_compare (
  input  logic [3:0] cnt,
  input  logic [3:0] threshold,
  output logic       pwm_out
);
  assign pwm_out = (cnt < threshold);
endmodule
