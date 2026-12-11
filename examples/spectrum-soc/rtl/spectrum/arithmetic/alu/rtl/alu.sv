// Integer ALU with ordered, backpressured requests and responses. Each
// execution step handles up to BITS_PER_CYCLE result bits, carrying addition
// or subtraction between steps. PIPELINE_STAGES selects the number of
// elastic execution stages, each reusing its execution step. Active-low
// asynchronous reset discards work and suppresses request and response transfers.
module alu #(
    parameter int DATA_WIDTH = 32,
    parameter int BITS_PER_CYCLE = DATA_WIDTH,
    parameter int PIPELINE_STAGES = BITS_PER_CYCLE > 0 && DATA_WIDTH > 0
        ? 1 + (DATA_WIDTH - 1) / BITS_PER_CYCLE : 1
) (
    input logic clk,
    input logic n_rst,
    input logic req_valid,
    output logic req_ready,
    input alu_ops_pkg::alu_op_t op,
    input logic [DATA_WIDTH-1:0] a,
    input logic [DATA_WIDTH-1:0] b,
    output logic rsp_valid,
    input logic rsp_ready,
    output logic [DATA_WIDTH-1:0] result,
    output logic zero,
    output logic neg,
    output logic overflow
);
    import alu_ops_pkg::*;
    if (DATA_WIDTH < 1 || BITS_PER_CYCLE < 1 || BITS_PER_CYCLE > DATA_WIDTH ||
        PIPELINE_STAGES < 1 || PIPELINE_STAGES > (1 + (DATA_WIDTH - 1) /
        (BITS_PER_CYCLE > 0 ? BITS_PER_CYCLE : 1))) begin : invalid_parameters
        initial $fatal(1, "ALU invalid DATA_WIDTH=%0d BITS_PER_CYCLE=%0d PIPELINE_STAGES=%0d",
            DATA_WIDTH, BITS_PER_CYCLE, PIPELINE_STAGES);
    end
    else begin : datapath
        localparam int STEP_BITS = BITS_PER_CYCLE > 0 ? BITS_PER_CYCLE : 1;
        localparam int STEPS = (DATA_WIDTH + STEP_BITS - 1) / STEP_BITS;
        localparam int SHIFT_BITS = $clog2(DATA_WIDTH) > 0 ? $clog2(DATA_WIDTH) : 1;
        localparam int PAD_WIDTH = STEPS * STEP_BITS;
        typedef logic [DATA_WIDTH-1:0] word_t;
        typedef logic [STEP_BITS-1:0] digit_t;
        typedef struct packed {
            alu_op_t op;
            word_t a;
            word_t b;
            word_t left;
            word_t right;
            logic [PAD_WIDTH-1:0] partial;
            logic carry;
        } work_t;

        function automatic word_t reverse_bits(input word_t value);
            word_t reversed;
            for (int i = 0; i < DATA_WIDTH; i++) begin
                reversed[i] = value[DATA_WIDTH-1-i];
            end
            return reversed;
        endfunction

        function automatic logic subtract(input alu_op_t operation);
            return operation == ALU_SUB || operation == ALU_SLT || operation == ALU_SLTU ||
                operation == ALU_MIN || operation == ALU_MAX || operation == ALU_MINU ||
                operation == ALU_MAXU;
        endfunction

        function automatic work_t capture();
            work_t w;
            w.op = op;
            w.a = a;
            w.b = b;
            w.left = op == ALU_SLL ? reverse_bits(a) : a;
            w.right = b;
            w.partial = '0;
            w.carry = subtract(op);
            return w;
        endfunction

        // Right-shifting both operands presents the next digit at a fixed tap.
        // A left shift uses the same tap on the bit-reversed word.
        function automatic work_t step(input work_t w);
            work_t next;
            digit_t digit;
            digit_t lhs;
            digit_t rhs;
            logic [STEP_BITS:0] sum;
            logic sign_fill;
            logic signed [DATA_WIDTH:0] shift_source;
            logic [SHIFT_BITS-1:0] amount;

            next = w;
            lhs = digit_t'(w.left);
            rhs = digit_t'(w.right);
            sign_fill = w.op == ALU_SRA && w.a[DATA_WIDTH-1];
            shift_source = $signed({sign_fill, w.left});
            amount = DATA_WIDTH == 1 ? '0 : w.b[SHIFT_BITS-1:0];
            sum = {1'b0, lhs} + {1'b0, rhs ^ {STEP_BITS{subtract(w.op)}}} +
                (STEP_BITS+1)'(w.carry);
            next.carry = sum[STEP_BITS];
            case (w.op)
                ALU_AND: begin
                    digit = lhs & rhs;
                end

                ALU_OR: begin
                    digit = lhs | rhs;
                end

                ALU_XOR: begin
                    digit = lhs ^ rhs;
                end

                ALU_PASS_B: begin
                    digit = rhs;
                end

                ALU_SLL, ALU_SRL, ALU_SRA: begin
                    digit = digit_t'(shift_source >>> amount);
                end

                default: begin
                    digit = digit_t'(sum);
                end
            endcase
            next.left = word_t'(shift_source >>> STEP_BITS);
            next.right = w.right >> STEP_BITS;
            next.partial = PAD_WIDTH'({digit, w.partial} >> STEP_BITS);
            return next;
        endfunction

        work_t completed;
        logic signed_overflow;
        logic less_signed;
        logic less_unsigned;
        assign signed_overflow = (completed.a[DATA_WIDTH-1] ==
            (completed.b[DATA_WIDTH-1] ^ subtract(completed.op))) &&
            completed.partial[DATA_WIDTH-1] != completed.a[DATA_WIDTH-1];
        assign less_signed = completed.partial[DATA_WIDTH-1] ^ signed_overflow;
        assign less_unsigned = !completed.carry;

        always_comb begin
            result = word_t'(completed.partial);
            overflow = 1'b0;
            case (completed.op)
                ALU_ADD, ALU_SUB: begin
                    overflow = signed_overflow;
                end

                ALU_SLT: begin
                    result = DATA_WIDTH'(less_signed);
                end

                ALU_SLTU: begin
                    result = DATA_WIDTH'(less_unsigned);
                end

                ALU_MIN, ALU_MAX: begin
                    result = (less_signed == (completed.op == ALU_MIN)) ? completed.a : completed.b;
                end

                ALU_MINU, ALU_MAXU: begin
                    result = (less_unsigned == (completed.op == ALU_MINU)) ? completed.a : completed.b;
                end

                ALU_SLL: begin
                    result = reverse_bits(word_t'(completed.partial));
                end

                ALU_AND, ALU_OR, ALU_XOR, ALU_SRL, ALU_SRA, ALU_PASS_B: begin
                end

                default: begin
                    result = '0;
                end
            endcase
            zero = result == '0;
            neg = result[DATA_WIDTH-1];
        end

        logic [PIPELINE_STAGES-1:0] stage_accept;
        logic [PIPELINE_STAGES-1:0] stage_execute;
        work_t stages [PIPELINE_STAGES];

        arithmetic_stage_control #(.STEPS(STEPS), .PIPELINE_STAGES(PIPELINE_STAGES)) control (
            .clk, .n_rst, .req_valid, .req_ready, .rsp_valid, .rsp_ready,
            .stage_accept, .stage_execute, .step_index()
        );

        assign completed = stages[PIPELINE_STAGES-1];

        for (genvar stage = 0; stage < PIPELINE_STAGES; stage++) begin : execution_stage
            work_t incoming;
            work_t source;

            if (stage == 0) begin : from_request
                assign incoming = capture();
            end
            else begin : from_previous
                assign incoming = stages[stage-1];
            end

            localparam int STAGE_STEPS = STEPS / PIPELINE_STAGES +
                int'(stage < STEPS % PIPELINE_STAGES);
            if (STAGE_STEPS == 1) begin : single_step
                assign source = incoming;
            end
            else begin : iterated
                assign source = stage_accept[stage] ? incoming : stages[stage];
            end

            always_ff @(posedge clk) begin
                if (stage_execute[stage]) begin
                    stages[stage] <= step(source);
                end
            end
        end
    end
endmodule
