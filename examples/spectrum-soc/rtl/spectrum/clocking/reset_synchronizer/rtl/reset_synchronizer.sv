// Assert sync_n_rst asynchronously when n_rst goes low. After n_rst rises,
// release sync_n_rst on the STAGES-th rising edge of the destination clock.
module reset_synchronizer #(
    parameter int STAGES = 3
) (
    input logic clk,
    input logic n_rst,
    output logic sync_n_rst
);
    if (STAGES < 2) begin : invalid_stages
        $error("reset_synchronizer requires STAGES >= 2");
    end
    else begin : release_chain
        (* ASYNC_REG = "TRUE", SHREG_EXTRACT = "NO", KEEP = "TRUE", DONT_TOUCH = "TRUE", MAX_FANOUT = 64 *) logic [STAGES-1:0] stages;

        always_ff @(posedge clk or negedge n_rst) begin
            if (!n_rst) begin
                stages <= '0;
            end
            else begin
                stages <= {stages[STAGES-2:0], 1'b1};
            end
        end

        assign sync_n_rst = stages[STAGES-1];
    end
endmodule
