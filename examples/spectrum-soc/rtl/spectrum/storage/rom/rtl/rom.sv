// Synchronous read-only word storage. Initialization fills unwritten image
// entries with FILL_VALUE. The read output holds while read_enable is low.
module rom #(
    parameter int DATA_WIDTH = 32,
    parameter int DEPTH = 256,
    parameter string INIT_FILE = "",
    parameter logic [DATA_WIDTH-1:0] FILL_VALUE = '0,
    localparam int ADDRESS_WIDTH = DEPTH > 1 ? $clog2(DEPTH) : 1
) (
    input logic clk,
    input logic read_enable,
    input logic [ADDRESS_WIDTH-1:0] read_address,
    output logic [DATA_WIDTH-1:0] read_data
);
    if (DEPTH < 1 || DATA_WIDTH < 1) begin : invalid_geometry
        initial $fatal(1, "rom requires positive depth and width");
    end

    (* rom_style = "block" *) logic [DATA_WIDTH-1:0] memory [0:DEPTH-1];

    initial begin
        for (int i = 0; i < DEPTH; i++) begin
            memory[i] = FILL_VALUE;
        end
        if (INIT_FILE != "") begin
            $readmemh(INIT_FILE, memory);
        end
    end

    always_ff @(posedge clk) begin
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
