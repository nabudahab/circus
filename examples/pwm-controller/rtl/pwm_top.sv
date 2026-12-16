// =============================================================================
// pwm_top.sv - Top-level PWM controller wiring the FSM, decoder, counter & cmp
// =============================================================================
module pwm_top
  import pwm_top_pkg::*;
(
  input  logic clk,
  input  logic rst_n,
  input  logic enable,
  input  logic btn_step,
  output logic pwm_out,
  output logic wrap
);
  pwm_mode_t  mode;
  logic       run_en;
  logic [3:0] period;
  logic [3:0] threshold;
  logic [3:0] cnt;

  mode_fsm u_fsm (
    .clk      (clk),
    .rst_n    (rst_n),
    .btn_step (btn_step),
    .enable   (enable),
    .mode     (mode),
    .run_en   (run_en)
  );

  duty_decoder u_dec (
    .mode      (mode),
    .period    (period),
    .threshold (threshold)
  );

  pwm_counter u_cnt (
    .clk    (clk),
    .rst_n  (rst_n),
    .run_en (run_en),
    .period (period),
    .cnt    (cnt),
    .wrap   (wrap)
  );

  duty_compare u_cmp (
    .cnt       (cnt),
    .threshold (threshold),
    .pwm_out   (pwm_out)
  );
endmodule
