// =============================================================================
// tb_pwm_top.sv - Self-contained Verilator testbench for examples/pwm-controller
// =============================================================================
// Steps the PWM controller through OFF -> DUTY_25 -> DUTY_50 -> DUTY_75 so you
// can watch `mode`, `period`, `threshold`, `cnt`, `wrap`, and `pwm_out` live on
// the Circus block diagram and inside the `u_fsm` visual FSM editor.
// =============================================================================
`timescale 1ns/1ps

module tb_pwm_top;
  logic clk      = 1'b0;
  logic rst_n    = 1'b0;
  logic enable   = 1'b0;
  logic btn_step = 1'b0;
  logic pwm_out;
  logic wrap;

  pwm_top dut (
    .clk      (clk),
    .rst_n    (rst_n),
    .enable   (enable),
    .btn_step (btn_step),
    .pwm_out  (pwm_out),
    .wrap     (wrap)
  );

  // 10 ns clock period (rising edges at 5, 15, 25, ... ns)
  always #5 clk = ~clk;

  task automatic step_cycles(input int n);
    for (int i = 0; i < n; i++) begin
      @(posedge clk);
    end
  endtask

  task automatic pulse_step();
    btn_step <= 1'b1;
    @(posedge clk);
    btn_step <= 1'b0;
  endtask

  initial begin
    $dumpfile("pwm_top.vcd");
    $dumpvars(0, tb_pwm_top);

    // Hold reset for 2 cycles
    step_cycles(2);
    rst_n <= 1'b1;
    step_cycles(2);

    // Enable -> FSM enters DUTY_25 (expected: period=7, threshold=2 -> 2 high / 8 cycles)
    enable <= 1'b1;
    step_cycles(16);

    // Step -> FSM enters DUTY_50 (expected: period=7, threshold=4 -> 4 high / 8 cycles)
    pulse_step();
    step_cycles(16);

    // Step -> FSM enters DUTY_75 (expected: period=7, threshold=6 -> 6 high / 8 cycles)
    pulse_step();
    step_cycles(16);

    // Disable -> FSM returns to OFF
    enable <= 1'b0;
    step_cycles(4);

    $display("tb_pwm_top: simulation finished");
    $finish;
  end
endmodule
