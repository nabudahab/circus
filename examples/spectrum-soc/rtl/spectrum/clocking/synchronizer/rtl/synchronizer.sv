// Synchronize one asynchronous level into clk with STAGES flip-flops.
// Asynchronous active-low n_rst initializes the chain to RESET_VALUE.
// Apply only to persistent single-bit levels; pulses or word bundles require
// a suitable handshake or other CDC protocol.
module synchronizer #(
    parameter int STAGES = 2,
    parameter bit RESET_VALUE = 0
) (
    input logic clk,
    input logic n_rst,
    input logic async_in,
    output logic sync_out
);
    if (STAGES < 2) begin : invalid_stages
        $error("STAGES must be at least two");
        assign sync_out = RESET_VALUE;
    end
    else begin : synchronization
        (* ASYNC_REG = "TRUE", SHREG_EXTRACT = "NO" *) logic [STAGES-1:0] chain;

        always_ff @(posedge clk or negedge n_rst) begin
            if (!n_rst) begin
                chain <= {STAGES{RESET_VALUE}};
            end
            else begin
                chain <= {chain[STAGES-2:0], async_in};
            end
        end

        assign sync_out = chain[STAGES-1];
    end
endmodule
