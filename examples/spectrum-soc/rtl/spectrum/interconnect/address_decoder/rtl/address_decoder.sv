// Compare a byte address with WINDOWS independent half-open ranges.
// Each hit bit settles combinationally. Zero-length windows are disabled.
module address_decoder #(
    parameter int ADDRESS_WIDTH = 32,
    parameter int WINDOWS = 1,
    parameter logic [WINDOWS-1:0][ADDRESS_WIDTH-1:0] BASES = '0,
    parameter logic [WINDOWS-1:0][ADDRESS_WIDTH:0] SIZES = '0
) (
    input logic [ADDRESS_WIDTH-1:0] address,
    output logic [WINDOWS-1:0] hit
);
    if (ADDRESS_WIDTH < 1 || WINDOWS < 1) begin : invalid_geometry
        $error("address_decoder requires positive ADDRESS_WIDTH and WINDOWS");
    end

    for (genvar i = 0; i < WINDOWS; i++) begin : window
        localparam logic [ADDRESS_WIDTH:0] BASE = (ADDRESS_WIDTH+1)'(BASES[i]);
        localparam logic [ADDRESS_WIDTH:0] SPACE = {1'b1, {ADDRESS_WIDTH{1'b0}}};
        if (SIZES[i] > SPACE - BASE) begin : invalid_extent
            $error("address_decoder window %0d extends beyond the address space", i);
        end

        if (SIZES[i] == '0) begin : disabled_window
            assign hit[i] = 1'b0;
        end
        else begin : enabled_window
            // The extra bit makes addresses below BASE wrap above every legal size.
            wire [ADDRESS_WIDTH:0] offset = {1'b0, address} - BASE;
            assign hit[i] = offset < SIZES[i];
        end
    end
endmodule
