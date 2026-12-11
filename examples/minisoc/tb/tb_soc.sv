// tb_soc: runs the program in the core's ROM and checks every change of
// gpio_out: its value and the clock cycle, counted from reset release, at
// which it appears. Prints PASS or FAIL.
`timescale 1ns/1ps
module tb_soc;
  logic        clk       = 1'b0;
  logic        rst_n     = 1'b0;
  logic        btn_async = 1'b0;
  logic [15:0] gpio_out;

  soc dut (
    .clk       (clk),
    .rst_n     (rst_n),
    .btn_async (btn_async),
    .gpio_out  (gpio_out)
  );

  always #5 clk = ~clk;  // 100 MHz, rising edges at 5, 15, 25, ... ns

  localparam int N_EXP = 5;
  localparam int N_MAX = 16;
  logic [15:0] exp_value [N_EXP];
  int          exp_cycle [N_EXP];
  logic [15:0] got_value [N_MAX];
  int          got_cycle [N_MAX];
  int          n_got = 0;
  int          cycle = 0;
  logic [15:0] last  = 16'h0000;

  initial begin
    exp_value[0] = 16'h0008; exp_cycle[0] = 7;
    exp_value[1] = 16'h0005; exp_cycle[1] = 9;
    exp_value[2] = 16'h0015; exp_cycle[2] = 13;
    exp_value[3] = 16'h0095; exp_cycle[3] = 17;
    exp_value[4] = 16'h0085; exp_cycle[4] = 45;  // btn_sync follows btn_async two edges later
  end

  // Sample at each rising edge, after reset release. A change made by the
  // edge at cycle c is seen at cycle c + 1.
  always @(posedge clk) begin
    if (rst_n) begin
      if (gpio_out !== last) begin
        if (n_got < N_MAX) begin
          got_value[n_got] = gpio_out;
          got_cycle[n_got] = cycle;
        end
        n_got = n_got + 1;
        last  = gpio_out;
      end
      cycle = cycle + 1;
    end
  end

  initial begin
    $dumpfile("run.vcd");
    $dumpvars(0, tb_soc);
    #23  rst_n     = 1'b1;  // released between edges
    #380 btn_async = 1'b1;  // t = 403 ns, not aligned to the clock
    #300 report();
    $finish;
  end

  task automatic report();
    bit ok;
    ok = (n_got == N_EXP);
    $write("gpio_out expected:");
    for (int i = 0; i < N_EXP; i++) $write(" %h@%0d", exp_value[i], exp_cycle[i]);
    $write("\ngpio_out observed:");
    for (int i = 0; i < n_got && i < N_MAX; i++) begin
      $write(" %h@%0d", got_value[i], got_cycle[i]);
      if (i < N_EXP && (got_value[i] !== exp_value[i] || got_cycle[i] != exp_cycle[i])) ok = 0;
    end
    if (n_got == 0) $write(" (no change)");
    $write("\n(value@cycle, cycles counted from reset release)\n");
    if (ok) $display("PASS");
    else    $display("FAIL");
  endtask
endmodule
