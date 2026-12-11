// Rising-edge packet boundary with independently controlled payload capture
// and validity. Asynchronous active-low reset clears validity but not data.
module pipeline_register #(
    parameter int DATA_WIDTH = 32
) (
    input logic clk,
    input logic n_rst,
    input logic load_enable,
    input logic [1:0] action,
    input logic [DATA_WIDTH-1:0] data_in,
    output logic [DATA_WIDTH-1:0] data_out,
    output logic valid
);
    localparam logic [1:0] LOAD = 2'd1;
    localparam logic [1:0] INVALIDATE = 2'd2;

    initial begin
        if (DATA_WIDTH < 1) begin
            $fatal(1, "pipeline_register requires positive DATA_WIDTH");
        end
    end

    always_ff @(posedge clk) begin
        if (load_enable) begin
            data_out <= data_in;
        end
    end

    always_ff @(posedge clk or negedge n_rst) begin
        if (!n_rst) begin
            valid <= 1'b0;
        end
        else begin
            case (action)
                LOAD: begin
                    valid <= 1'b1;
                end

                INVALIDATE: begin
                    valid <= 1'b0;
                end

                default: begin
                end
            endcase
        end
    end
endmodule
