// Data bus router between the core and two targets: RAM (address window 0)
// and the I/O bridge (window 1). The decoder hit selects the target for the
// current request; sel_q remembers it so the response mux in WB returns the
// data of the target that accepted the request. RAM accepts every request
// in one cycle; an I/O request waits for io_complete. Unmapped addresses
// complete at once, drop writes and read the RAM's held output.
module dbus (
    input  logic        clk,
    input  logic        rst_n,
    input  logic        cpu_valid,
    input  logic        cpu_write,
    input  logic [31:0] cpu_addr,
    input  logic [31:0] cpu_wdata,
    output logic        cpu_ready,
    output logic [31:0] cpu_rdata,
    output logic [31:0] dec_addr,
    input  logic [1:0]  dec_hit,
    output logic        ram_read_enable,
    output logic [7:0]  ram_read_address,
    input  logic [31:0] ram_read_data,
    output logic [7:0]  ram_write_address,
    output logic [3:0]  ram_write_enable,
    output logic [31:0] ram_write_data,
    output logic        io_valid,
    output logic [32:0] io_write_data,
    input  logic        io_complete,
    input  logic [31:0] io_read_data
);
    logic sel_q;

    assign dec_addr = cpu_addr;
    assign ram_read_enable = cpu_valid && !cpu_write && dec_hit[0];
    assign ram_read_address = cpu_addr[9:2];
    assign ram_write_address = cpu_addr[9:2];
    assign ram_write_enable = {4{cpu_valid && cpu_write && dec_hit[0]}};
    assign ram_write_data = cpu_wdata;
    assign io_valid = cpu_valid && dec_hit[1];
    assign io_write_data = {cpu_write, cpu_wdata};
    assign cpu_ready = dec_hit[1] ? io_complete : 1'b1;
    assign cpu_rdata = sel_q ? io_read_data : ram_read_data;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            sel_q <= 1'b0;
        end
        else if (cpu_valid && cpu_ready) begin
            sel_q <= dec_hit[1];
        end
    end
endmodule
