// Schedules STEPS execution chunks through PIPELINE_STAGES elastic stages.
// Each occupied unfinished stage executes one chunk per edge. A completed
// stage holds until its successor accepts it; that edge may also accept new
// work into the departing stage. Reset cancels all outstanding work.
module arithmetic_stage_control #(
    parameter int STEPS = 1,
    parameter int PIPELINE_STAGES = STEPS,
    localparam int INDEX_WIDTH = STEPS > 0 ? $clog2(STEPS + 1) : 1
) (
    input logic clk,
    input logic n_rst,
    input logic req_valid,
    output logic req_ready,
    output logic rsp_valid,
    input logic rsp_ready,
    output logic [PIPELINE_STAGES-1:0] stage_accept,
    output logic [PIPELINE_STAGES-1:0] stage_execute,
    output logic [PIPELINE_STAGES-1:0][INDEX_WIDTH-1:0] step_index
);
    if (STEPS < 1 || PIPELINE_STAGES < 1 || PIPELINE_STAGES > STEPS) begin : invalid_parameters
        initial $fatal(1, "arithmetic stage control invalid STEPS=%0d PIPELINE_STAGES=%0d", STEPS, PIPELINE_STAGES);
    end
    else begin : scheduler
        localparam int BASE_STEPS = STEPS / PIPELINE_STAGES;
        localparam int EXTRA_STEPS = STEPS % PIPELINE_STAGES;
        logic [PIPELINE_STAGES-1:0] valid;
        logic [PIPELINE_STAGES-1:0] finished;
        logic [PIPELINE_STAGES-1:0] ready;

        assign req_ready = n_rst && ready[0];
        assign rsp_valid = n_rst && valid[PIPELINE_STAGES-1] && finished[PIPELINE_STAGES-1];

        for (genvar stage = 0; stage < PIPELINE_STAGES; stage++) begin : execution_stage
            // Put longer stages first so a saturated input issues at the
            // bottleneck interval without blocking later stages when the
            // output is ready.
            localparam int FIRST = stage * BASE_STEPS + (stage < EXTRA_STEPS ? stage : EXTRA_STEPS);
            localparam int LIMIT = FIRST + BASE_STEPS + (stage < EXTRA_STEPS ? 1 : 0);
            logic [INDEX_WIDTH-1:0] next_step;
            logic incoming_valid;
            logic ready_in;

            if (stage == 0) begin : from_request
                assign incoming_valid = req_valid;
            end
            else begin : from_previous
                assign incoming_valid = valid[stage-1] && finished[stage-1];
            end

            assign finished[stage] = next_step == INDEX_WIDTH'(LIMIT);

            always_comb begin
                ready_in = rsp_ready;
                for (int index = PIPELINE_STAGES-1; index >= stage; index--) begin
                    ready_in = !valid[index] || (finished[index] && ready_in);
                end
            end

            assign ready[stage] = ready_in;
            assign stage_accept[stage] = n_rst && ready[stage] && incoming_valid;
            assign stage_execute[stage] = n_rst && (stage_accept[stage] ||
                (valid[stage] && !finished[stage]));
            assign step_index[stage] = LIMIT-FIRST == 1 ? INDEX_WIDTH'(FIRST) :
                (stage_accept[stage] ? INDEX_WIDTH'(FIRST) : next_step);

            always_ff @(posedge clk or negedge n_rst) begin
                if (!n_rst) begin
                    valid[stage] <= 1'b0;
                    next_step <= '0;
                end
                else if (ready[stage]) begin
                    valid[stage] <= incoming_valid;
                    if (incoming_valid) begin
                        next_step <= INDEX_WIDTH'(FIRST + 1);
                    end
                end
                else if (valid[stage] && !finished[stage]) begin
                    next_step <= next_step + 1'b1;
                end
            end
        end
    end
endmodule
