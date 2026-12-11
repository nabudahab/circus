// Byte-enabled synchronous RAM with independent word-addressed read and
// write ports. DATA_WIDTH is a positive multiple of eight; DEPTH counts words.
// Reads sample the old word on the same edge as a write to that address.
// Disabled reads hold their output. Contents and output have no reset.
module ram #(
    parameter int DATA_WIDTH = 32,
    parameter int DEPTH = 256,
    parameter string INIT_FILE = "",
    localparam int ADDRESS_WIDTH = DEPTH > 1 ? $clog2(DEPTH) : 1
) (
    input logic clk,
    input logic read_enable,
    input logic [ADDRESS_WIDTH-1:0] read_address,
    output logic [DATA_WIDTH-1:0] read_data,
    input logic [ADDRESS_WIDTH-1:0] write_address,
    input logic [DATA_WIDTH/8-1:0] write_enable,
    input logic [DATA_WIDTH-1:0] write_data
);
    if (DEPTH < 1 || DATA_WIDTH < 8 || DATA_WIDTH % 8 != 0) begin : invalid_geometry
        initial $fatal(1, "ram requires positive depth and a positive whole-byte width");
    end

    logic [DATA_WIDTH-1:0] memory [0:DEPTH-1];

    if (INIT_FILE != "") begin : initialize
        initial $readmemh(INIT_FILE, memory);
    end

    always_ff @(posedge clk) begin
        if (int'(write_address) < DEPTH) begin
            for (int lane = 0; lane < DATA_WIDTH/8; lane++) begin
                if (write_enable[lane]) begin
                    memory[write_address][8*lane +: 8] <= write_data[8*lane +: 8];
                end
            end
        end
        if (read_enable) begin
            if (int'(read_address) < DEPTH) begin
                read_data <= memory[read_address];
            end
            else begin
                read_data <= '0;
            end
        end
    end
endmodule
