// Select the youngest available matching destination for each used source.
// Producer 0 is youngest; grant bit PRODUCER_COUNT selects the saved operand.
module forwarding #(
    parameter int INDEX_WIDTH = 5,
    parameter int SOURCE_COUNT = 2,
    parameter int PRODUCER_COUNT = 2,
    parameter bit EXCLUDE_ZERO = 1
) (
    input logic [SOURCE_COUNT-1:0][INDEX_WIDTH-1:0] source,
    input logic [SOURCE_COUNT-1:0] source_used,
    input logic [PRODUCER_COUNT-1:0][INDEX_WIDTH-1:0] destination,
    input logic [PRODUCER_COUNT-1:0] available,
    output logic [SOURCE_COUNT-1:0][PRODUCER_COUNT:0] grant
);
    initial begin
        if (INDEX_WIDTH < 1 || SOURCE_COUNT < 1 || PRODUCER_COUNT < 1) begin
            $fatal(1, "forwarding requires positive geometry");
        end
    end

    always_comb begin
        for (int s = 0; s < SOURCE_COUNT; s++) begin
            grant[s] = '0;
            grant[s][PRODUCER_COUNT] = 1'b1;
            for (int p = PRODUCER_COUNT-1; p >= 0; p--) begin
                if (source_used[s] && available[p] && (!EXCLUDE_ZERO || destination[p] != '0) &&
                    source[s] == destination[p]) begin
                    grant[s] = '0;
                    grant[s][p] = 1'b1;
                end
            end
        end
    end
endmodule
