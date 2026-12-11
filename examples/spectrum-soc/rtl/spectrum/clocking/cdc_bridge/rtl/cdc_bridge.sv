// Bridge one blocking request and its response across asynchronous clocks.
// The source holds valid and payload through source_complete at a source edge;
// the destination accepts at destination_valid && destination_ready. The
// source observes a registered completion only after the response crosses back.
// Assert both resets together and release each in its own domain. Constrain
// bundled request/response data paths to settle before their synchronized
// toggles; the synchronizers handle the single-bit control signals only.
module cdc_bridge #(
    parameter int REQUEST_WIDTH = 32,
    parameter int RESPONSE_WIDTH = 32,
    parameter int SYNC_STAGES = 2
) (
    input logic source_clk,
    input logic source_n_rst,
    input logic source_valid,
    input logic [REQUEST_WIDTH-1:0] source_write_data,
    output logic source_complete,
    output logic [RESPONSE_WIDTH-1:0] source_read_data,
    input logic destination_clk,
    input logic destination_n_rst,
    output logic destination_valid,
    output logic [REQUEST_WIDTH-1:0] destination_write_data,
    input logic destination_ready,
    input logic [RESPONSE_WIDTH-1:0] destination_read_data
);
    if (REQUEST_WIDTH < 1 || RESPONSE_WIDTH < 1 || SYNC_STAGES < 2) begin : invalid_parameters
        $error("CDC payload widths must be positive and SYNC_STAGES at least two");
    end

    // IDLE captures one request; WAIT_ACK waits for the returned toggle; REPLY
    // exposes the captured response for one source completion edge.
    typedef enum logic [1:0] {IDLE, WAIT_ACK, REPLY} source_state_t;
    source_state_t source_state;
    logic request_toggle;
    logic acknowledge_toggle; // unequal toggles identify pending work
    logic request_sync;
    logic acknowledge_sync;
    synchronizer #(.STAGES(SYNC_STAGES)) request_crossing (
        .clk(destination_clk), .n_rst(destination_n_rst),
        .async_in(request_toggle), .sync_out(request_sync)
    );
    synchronizer #(.STAGES(SYNC_STAGES)) acknowledge_crossing (
        .clk(source_clk), .n_rst(source_n_rst),
        .async_in(acknowledge_toggle), .sync_out(acknowledge_sync)
    );

    // Only the request/acknowledge toggles use multi-flop synchronization. The
    // payload bundles settle while their toggles cross, then are captured as
    // a unit. Integration constrains each bundled-data path to settle
    // before the corresponding synchronized toggle can be observed.
    logic [REQUEST_WIDTH-1:0] request_payload; // source launch bundle; held until the next IDLE capture
    logic [RESPONSE_WIDTH-1:0] response_payload; // peripheral completion bundle; held until the next completion
    logic [REQUEST_WIDTH-1:0] destination_request;
    logic [RESPONSE_WIDTH-1:0] source_response;
    logic destination_active;
    assign source_complete = source_state == REPLY;
    assign source_read_data = source_response;
    assign destination_valid = destination_active;
    assign destination_write_data = destination_request;

    always_ff @(posedge source_clk or negedge source_n_rst) begin
        if (!source_n_rst) begin
            request_toggle <= 0;
            request_payload <= 0;
            source_response <= 0;
            source_state <= IDLE;
        end
        else begin
            case (source_state)
                // Capture once and publish a new toggle; the host holds valid
                // and its request through the later REPLY edge.
                IDLE: begin
                    if (source_valid) begin
                        request_payload <= source_write_data;
                        request_toggle <= !request_toggle;
                        source_state <= WAIT_ACK;
                    end
                end

                // A matching synchronized acknowledge makes the response
                // bundle safe to sample.
                WAIT_ACK: begin
                    if (acknowledge_sync == request_toggle) begin
                        source_response <= response_payload;
                        source_state <= REPLY;
                    end
                end

                REPLY: begin
                    source_state <= IDLE;
                end

                default: begin
                    source_state <= IDLE;
                end
            endcase
        end
    end

    always_ff @(posedge destination_clk or negedge destination_n_rst) begin
        if (!destination_n_rst) begin
            acknowledge_toggle <= 0;
            destination_request <= 0;
            response_payload <= 0;
            destination_active <= 0;
        end
        else begin

            // A new toggle captures the stable request, then holds device
            // valid and payload through valid && ready on destination_clk.
            if (!destination_active && request_sync != acknowledge_toggle) begin
                destination_request <= request_payload;
                destination_active <= 1;
            end
            else if (destination_active && destination_ready) begin
                // Capture the response on exactly the device's acceptance edge.
                response_payload <= destination_read_data;
                acknowledge_toggle <= request_sync;
                destination_active <= 0;
            end
        end
    end
endmodule
