// Detect a read-after-write dependency on any unresolved producer. Caller
// supplies used sources and pending destinations and controls stage stalls.
module hazard_detection #(
    parameter int INDEX_WIDTH = 5,
    parameter int SOURCE_COUNT = 2,
    parameter int PRODUCER_COUNT = 1,
    parameter bit EXCLUDE_ZERO = 1
) (
    input logic [SOURCE_COUNT-1:0][INDEX_WIDTH-1:0] source,
    input logic [SOURCE_COUNT-1:0] source_used,
    input logic [PRODUCER_COUNT-1:0][INDEX_WIDTH-1:0] destination,
    input logic [PRODUCER_COUNT-1:0] pending,
    output logic interlock
);
    initial begin
        if (INDEX_WIDTH < 1 || SOURCE_COUNT < 1 || PRODUCER_COUNT < 1) begin
            $fatal(1, "hazard_detection requires positive geometry");
        end
    end

    always_comb begin
        interlock = 1'b0;
        for (int s = 0; s < SOURCE_COUNT; s++) begin
            for (int p = 0; p < PRODUCER_COUNT; p++) begin
                if (source_used[s] && pending[p] && (!EXCLUDE_ZERO || destination[p] != '0) &&
                    source[s] == destination[p]) begin
                    interlock = 1'b1;
                end
            end
        end
    end
endmodule
