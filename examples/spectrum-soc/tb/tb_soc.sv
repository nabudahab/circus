// Self-checking bench for soc. Drives clk (100 MHz), an unrelated io_clk
// (33 ns period), rst_n and a constant gpio_in, runs tb/program.hex for 300 clk
// cycles and compares the architectural result: registers r1-r10, two RAM
// words and gpio_out. Prints one line per check and PASS or FAIL. Any X
// counts as a mismatch. Dumps every signal to the file named by +wave=
// (default tb_soc.vcd); the format follows the simulator build (VCD or FST).
`ifndef PROGRAM_HEX
`define PROGRAM_HEX "program.hex"
`endif

module tb_soc;
    logic clk = 1'b0;
    logic io_clk = 1'b0;
    logic rst_n = 1'b0;
    logic [7:0] gpio_in = 8'ha5;
    logic [7:0] gpio_out;
    int errors = 0;
    string wave;

    always #5 clk = !clk;
    always #16.5 io_clk = !io_clk;

    soc #(.PROGRAM(`PROGRAM_HEX)) dut (
        .clk, .rst_n, .io_clk, .gpio_in, .gpio_out
    );

    task automatic expect_eq(input string name, input logic [31:0] observed, input logic [31:0] expected);
        if (observed !== expected) begin
            errors++;
            $display("  MISMATCH %-12s observed 0x%h expected 0x%h", name, observed, expected);
        end
        else begin
            $display("  ok       %-12s 0x%h", name, observed);
        end
    endtask

    initial begin
        if (!$value$plusargs("wave=%s", wave)) begin
            wave = "tb_soc.vcd";
        end
        $dumpfile(wave);
        $dumpvars(0, tb_soc);

        repeat (4) @(negedge clk);
        rst_n = 1'b1;
        repeat (300) @(negedge clk);

        expect_eq("r1", dut.u_core.u_rf.regs[1], 32'd0);
        expect_eq("r2", dut.u_core.u_rf.regs[2], 32'd15);
        expect_eq("r3", dut.u_core.u_rf.regs[3], 32'd15);
        expect_eq("r4", dut.u_core.u_rf.regs[4], 32'd30);
        expect_eq("r5", dut.u_core.u_rf.regs[5], 32'd15);
        expect_eq("r6", dut.u_core.u_rf.regs[6], 32'd1);
        expect_eq("r7", dut.u_core.u_rf.regs[7], 32'h0000_000e);
        expect_eq("r8", dut.u_core.u_rf.regs[8], 32'h0000_a50e);
        expect_eq("r9", dut.u_core.u_rf.regs[9], 32'h0000_000e);
        expect_eq("r10", dut.u_core.u_rf.regs[10], 32'h0000_000f);
        expect_eq("ram[0x40]", dut.u_ram.memory[16], 32'd15);
        expect_eq("ram[0x44]", dut.u_ram.memory[17], 32'h0000_a50e);
        expect_eq("gpio_out", {24'b0, gpio_out}, 32'h0000_000e);

        if (errors == 0) begin
            $display("PASS tb_soc");
        end
        else begin
            $display("FAIL tb_soc: %0d mismatches", errors);
        end
        $finish;
    end
endmodule
