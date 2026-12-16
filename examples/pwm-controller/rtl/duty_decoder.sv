// =============================================================================
// duty_decoder.sv - Maps requested PWM mode to period and high-time threshold
// =============================================================================
// INTENDED BEHAVIOR:
//   Keep a constant 8-cycle PWM period (`period = 4'd7`, counts 0..7) and vary
//   `threshold` to change the duty cycle:
//     MODE_OFF     -> period = 7, threshold = 0  ( 0% duty)
//     MODE_DUTY_25 -> period = 7, threshold = 2  (25% duty)
//     MODE_DUTY_50 -> period = 7, threshold = 4  (50% duty)
//     MODE_DUTY_75 -> period = 7, threshold = 6  (75% duty)
//
// DELIBERATE LOGIC BUG (for the Circus debugging walkthrough):
//   MODE_DUTY_50 and MODE_DUTY_75 accidentally shrink `period` instead of
//   raising `threshold`, so stepping duty cycle doubles/triples the PWM
//   frequency instead of keeping a steady 8-cycle period!
// =============================================================================
module duty_decoder
  import pwm_top_pkg::*;
(
  input  pwm_mode_t  mode,
  output logic [3:0] period,
  output logic [3:0] threshold
);
  always_comb begin
    period    = 4'd7;
    threshold = 4'd0;

    unique case (mode)
      MODE_OFF: begin
        period    = 4'd7;
        threshold = 4'd0;
      end
      MODE_DUTY_25: begin
        period    = 4'd7;
        threshold = 4'd2; // 2 / 8 = 25% duty (looks right!)
      end
      MODE_DUTY_50: begin
        // BUG: changes period (frequency) instead of raising threshold to 4'd4!
        period    = 4'd3;
        threshold = 4'd2;
      end
      MODE_DUTY_75: begin
        // BUG: changes period (frequency) instead of raising threshold to 4'd6!
        period    = 4'd2;
        threshold = 4'd2;
      end
    endcase
  end
endmodule
