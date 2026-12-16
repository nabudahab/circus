`timescale 1ns/1ps
`include "coherent_bus_if.vh"
`include "tile_selection.vh"
`include "memory_map_pkg.vh"
`include "cache_fabric_if.vh"
`include "datapath_report_if.vh"

// Self-contained RV32I_Zicsr testbench for Prism Singlecycle (`core_tile`).
// Loads `mult.asm` (computes 2 * 4 = 8 via shift-and-add on the stack),
// drives the 64-bit cache_fabric_if RAM with configurable latency, prints
// each retired instruction, checks the result at 0x8000_fff8, and dumps
// `core_tile.vcd` for Circus cycle-by-cycle playback.
module tb_core_tile;
    import riscv_pkg::*;
    import memory_map_pkg::RAM_BASE;
    import datapath_report_pkg::retirement_t;

    localparam int WORDS = `PRISM_RAM_BYTES / 4;
    localparam int MAX_CYCLES = 2000;

    logic clk = 1'b0;
    always #5 clk = ~clk;

    logic n_rst = 1'b0;
    logic halted;
    logic flushed;

    cache_fabric_if bus();
    coherent_bus_if coherent();
    datapath_report_if #(.LANES(1)) report();

    assign coherent.shared        = 1'b0;
    assign coherent.upgrade_wait  = 1'b0;
    assign coherent.lock_wait     = 1'b0;
    assign coherent.snoop_command = coherence_pkg::SNOOP_NONE;
    assign coherent.snoop_address = '0;

    core_tile #(.RESET_PC(RAM_BASE)) dut (
        .clk          (clk),
        .n_rst        (n_rst),
        .cache_bus    (bus),
        .coherent     (coherent),
        .report       (report),
        .halted       (halted),
        .flushed      (flushed),
        .soft_irq     (1'b0),
        .timer_irq    (1'b0),
        .external_irq (1'b0)
    );

    word_t memory[0:WORDS-1];

    function automatic int unsigned word_index(input word_t addr);
        return (addr - RAM_BASE) >> 2;
    endfunction

    // 1-cycle-latency instruction and data channels over the 64-bit fabric bus.
    logic        i_ready;
    logic        d_ready;
    logic [31:0] i_addr_r;
    logic [31:0] d_addr_r;

    assign i_ready = bus.instruction_read && (bus.instruction_address == i_addr_r);
    assign d_ready = (bus.data_read || bus.data_write) && (bus.data_address == d_addr_r);

    assign bus.instruction_wait  = bus.instruction_read && !i_ready;
    assign bus.instruction_error = 1'b0;
    assign bus.instruction_data  = {
        memory[word_index({bus.instruction_address[31:3], 3'b100})],
        memory[word_index({bus.instruction_address[31:3], 3'b000})]
    };

    assign bus.data_wait      = (bus.data_read || bus.data_write) && !d_ready;
    assign bus.data_error     = 1'b0;
    assign bus.data_read_data = {
        memory[word_index({bus.data_address[31:3], 3'b100})],
        memory[word_index({bus.data_address[31:3], 3'b000})]
    };

    always_ff @(posedge clk or negedge n_rst) begin
        if (!n_rst) begin
            i_addr_r <= 32'hffff_ffff;
            d_addr_r <= 32'hffff_ffff;
        end else begin
            i_addr_r <= (bus.instruction_read && !i_ready) ? bus.instruction_address : 32'hffff_ffff;
            d_addr_r <= ((bus.data_read || bus.data_write) && !d_ready) ? bus.data_address : 32'hffff_ffff;
            if (bus.data_write && d_ready) begin
                int unsigned base_idx;
                base_idx = word_index({bus.data_address[31:3], 3'b000});
                for (int b = 0; b < 4; b++) begin
                    if (bus.data_mask[b])
                        memory[base_idx][b*8 +: 8] <= bus.data_write_data[b*8 +: 8];
                    if (bus.data_mask[b + 4])
                        memory[base_idx + 1][b*8 +: 8] <= bus.data_write_data[(b + 4)*8 +: 8];
                end
            end
        end
    end

    // Default program: `tb/mult.asm` (computes 2 * 4 = 8 via shift-and-add).
    // Override at runtime with `+IMAGE=path/to/image.hex`.
    string image_path;
    initial begin
        for (int i = 0; i < WORDS; i++) memory[i] = 32'h0000_0000;
        if ($value$plusargs("IMAGE=%s", image_path)) begin
            $readmemh(image_path, memory);
        end else begin
            memory[0]   = 32'h0001_0117; // auipc sp, 0x10          (sp = 0x80010000)
            memory[1]   = 32'hffc1_0113; // addi  sp, sp, -4        (sp = 0x8000fffc)
            memory[2]   = 32'h0020_0313; // addi  t1, x0, 2
            memory[3]   = 32'hffc1_0113; // addi  sp, sp, -4        (sp = 0x8000fff8)
            memory[4]   = 32'h0061_2023; // sw    t1, 0(sp)         ([0x8000fff8] = 2)
            memory[5]   = 32'h0040_0313; // addi  t1, x0, 4
            memory[6]   = 32'hffc1_0113; // addi  sp, sp, -4        (sp = 0x8000fff4)
            memory[7]   = 32'h0061_2023; // sw    t1, 0(sp)         ([0x8000fff4] = 4)
            memory[8]   = 32'h00c0_00ef; // jal   ra, mult          (0x8000002c)
            memory[9]   = 32'h3040_5073; // csrwi mie, 0
            memory[10]  = 32'h1050_0073; // wfi
            memory[11]  = 32'h0041_2283; // mult: lw   t0, 4(sp)    (t0 = 2)
            memory[12]  = 32'h0001_2303; //       lw   t1, 0(sp)    (t1 = 4)
            memory[13]  = 32'h0000_0393; //       addi t2, x0, 0    (t2 = 0)
            memory[14]  = 32'h0003_0e63; // loop: beq  t1, x0, finish
            memory[15]  = 32'h0013_7693; //       andi a3, t1, 1
            memory[16]  = 32'h0006_8463; //       beq  a3, x0, no_add
            memory[17]  = 32'h0053_83b3; //       add  t2, t2, t0
            memory[18]  = 32'h0012_9293; // no_add: slli t0, t0, 1
            memory[19]  = 32'h0013_5313; //       srli t1, t1, 1
            memory[20]  = 32'hfe9f_f06f; //       jal  x0, loop
            memory[21]  = 32'h0071_2223; // finish: sw t2, 4(sp)    ([0x8000fff8] = 8)
            memory[22]  = 32'h0041_0113; //       addi sp, sp, 4
            memory[23]  = 32'h0000_8067; //       jalr x0, 0(ra)
            memory[128] = 32'h3040_5073; // 0x200: csrwi mie, 0
            memory[129] = 32'h1050_0073; // 0x204: wfi
        end

        $dumpfile("core_tile.vcd");
        $dumpvars(0, tb_core_tile);
        repeat (3) @(negedge clk);
        n_rst = 1'b1;
    end

    int cycles = 0;
    always @(negedge clk) begin
        retirement_t r;
        #1;
        if (n_rst) begin
            cycles++;
            r = report.retired[0];
            if (r.valid) begin
                $display("retire #%02d cycle=%03d pc=0x%08x insn=0x%08x next=0x%08x rd=x%0d(%0d)=0x%08x",
                         r.order, cycles, r.pc, r.instruction, r.pc_after,
                         r.rd, r.rd_write, r.rd_value);
                if (r.instruction == 32'h1050_0073) begin
                    word_t result;
                    result = memory[word_index(32'h8000_fff8)];
                    if (result == 32'd8) begin
                        $display("PASS tb_core_tile: mult(2, 4) = %0d in %0d cycles", result, cycles);
                    end else begin
                        $display("FAIL tb_core_tile: expected 8 at 0x8000fff8, got 0x%08x (%0d)", result, result);
                    end
                    $finish;
                end
            end
            if (cycles >= MAX_CYCLES) begin
                $display("FAIL tb_core_tile: timed out after %0d cycles", cycles);
                $finish;
            end
        end
    end
endmodule
