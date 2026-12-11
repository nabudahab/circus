// soc: the core, a crossbar to RAM and GPIO, and a synchronizer for the button.
module soc (
  input  logic        clk,
  input  logic        rst_n,
  input  logic        btn_async,
  output logic [15:0] gpio_out
);
  logic        btn_sync;

  // core -> xbar
  logic        dmem_valid, dmem_ready, dmem_we;
  logic [15:0] dmem_addr, dmem_wdata, dmem_rdata;
  // xbar -> ram
  logic        ram_valid, ram_ready, ram_we;
  logic [15:0] ram_addr, ram_wdata, ram_rdata;
  // xbar -> gpio
  logic        io_valid, io_ready, io_we;
  logic [15:0] io_addr, io_wdata, io_rdata;

  sync2 u_sync (
    .clk   (clk),
    .rst_n (rst_n),
    .d     (btn_async),
    .q     (btn_sync)
  );

  core u_core (
    .clk        (clk),
    .rst_n      (rst_n),
    .btn        (btn_sync),
    .dmem_valid (dmem_valid),
    .dmem_ready (dmem_ready),
    .dmem_we    (dmem_we),
    .dmem_addr  (dmem_addr),
    .dmem_wdata (dmem_wdata),
    .dmem_rdata (dmem_rdata)
  );

  xbar u_xbar (
    .m_valid  (dmem_valid),
    .m_ready  (dmem_ready),
    .m_we     (dmem_we),
    .m_addr   (dmem_addr),
    .m_wdata  (dmem_wdata),
    .m_rdata  (dmem_rdata),
    .s0_valid (ram_valid),
    .s0_ready (ram_ready),
    .s0_we    (ram_we),
    .s0_addr  (ram_addr),
    .s0_wdata (ram_wdata),
    .s0_rdata (ram_rdata),
    .s1_valid (io_valid),
    .s1_ready (io_ready),
    .s1_we    (io_we),
    .s1_addr  (io_addr),
    .s1_wdata (io_wdata),
    .s1_rdata (io_rdata)
  );

  ram u_ram (
    .clk     (clk),
    .s_valid (ram_valid),
    .s_ready (ram_ready),
    .s_we    (ram_we),
    .s_addr  (ram_addr),
    .s_wdata (ram_wdata),
    .s_rdata (ram_rdata)
  );

  gpio u_gpio (
    .clk      (clk),
    .rst_n    (rst_n),
    .s_valid  (io_valid),
    .s_ready  (io_ready),
    .s_we     (io_we),
    .s_addr   (io_addr),
    .s_wdata  (io_wdata),
    .s_rdata  (io_rdata),
    .gpio_out (gpio_out)
  );
endmodule
