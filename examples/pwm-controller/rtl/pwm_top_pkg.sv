// =============================================================================
// pwm_top_pkg.sv - Shared duty-mode enum for the Circus PWM controller example
// =============================================================================
package pwm_top_pkg;
  typedef enum logic [1:0] {
    MODE_OFF     = 2'd0,
    MODE_DUTY_25 = 2'd1,
    MODE_DUTY_50 = 2'd2,
    MODE_DUTY_75 = 2'd3
  } pwm_mode_t;
endpackage
