// Four-stage in-order core (IF, ID, EX, WB) assembled from Spectrum parts.
// Instruction word: [31:28] opcode, [27:24] rd, [23:20] rs1, [19:16] rs2,
// [15:0] signed immediate. Sixteen 32-bit registers; r0 reads zero.
// The ROM and the ALU register their outputs, so each sits on a stage
// boundary: id_instr is the IF/ID instruction and ex_result the EX result.
// Branches resolve in ID with forwarded operands and flush the fetched slot.
// A load in EX followed by a dependent instruction in ID interlocks for one
// cycle; dmem_ready low holds EX, ID and IF until the access completes.
module core #(
    parameter string PROGRAM = ""
) (
    input  logic        clk,
    input  logic        rst_n,
    output logic        dmem_valid,
    output logic        dmem_write,
    output logic [31:0] dmem_addr,
    output logic [31:0] dmem_wdata,
    input  logic        dmem_ready,
    input  logic [31:0] dmem_rdata
);
    import alu_ops_pkg::*;

    localparam logic [1:0] HOLD = 2'd0;
    localparam logic [1:0] LOAD = 2'd1;
    localparam logic [1:0] INVALIDATE = 2'd2;

    logic stall;
    logic mem_wait;
    logic interlock;
    logic br_taken;

    // IF: the PC addresses the ROM, whose registered output is the ID instruction.
    logic [31:0] pc_q;
    logic [31:0] pc_plus4;
    logic [31:0] pc_next;
    logic [31:0] br_target;
    logic [31:0] id_instr;
    logic [31:0] id_pc;
    logic id_valid;

    assign pc_plus4 = pc_q + 32'd4;
    assign pc_next = br_taken ? br_target : stall ? pc_q : pc_plus4;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            pc_q <= '0;
        end
        else begin
            pc_q <= pc_next;
        end
    end

    rom #(.DATA_WIDTH(32), .DEPTH(64), .INIT_FILE(PROGRAM)) u_imem (
        .clk, .read_enable(!stall), .read_address(pc_q[7:2]), .read_data(id_instr)
    );

    pipeline_register #(.DATA_WIDTH(32)) u_ifid (
        .clk, .n_rst(rst_n), .load_enable(!stall),
        .action(br_taken ? INVALIDATE : stall ? HOLD : LOAD),
        .data_in(pc_q), .data_out(id_pc), .valid(id_valid)
    );

    // ID: decode, register read, forwarding, interlock and branch resolution.
    logic [3:0] id_opcode;
    logic [3:0] id_rd;
    logic [3:0] id_rs1;
    logic [3:0] id_rs2;
    logic [31:0] id_imm;
    alu_op_t alu_op;
    logic use_imm;
    logic id_wen;
    logic id_load;
    logic id_store;
    logic id_branch;
    logic [1:0] id_used;

    assign {id_opcode, id_rd, id_rs1, id_rs2} = id_instr[31:16];
    assign id_imm = {{16{id_instr[15]}}, id_instr[15:0]};

    always_comb begin
        alu_op = ALU_ADD;
        use_imm = 1'b0;
        id_wen = 1'b0;
        id_load = 1'b0;
        id_store = 1'b0;
        id_branch = 1'b0;
        id_used = 2'b11;
        case (id_opcode)
            4'h1: begin alu_op = ALU_ADD; id_wen = 1'b1; end
            4'h2: begin alu_op = ALU_SUB; id_wen = 1'b1; end
            4'h3: begin alu_op = ALU_AND; id_wen = 1'b1; end
            4'h4: begin alu_op = ALU_OR; id_wen = 1'b1; end
            4'h5: begin alu_op = ALU_XOR; id_wen = 1'b1; end
            4'h6: begin alu_op = ALU_SLT; id_wen = 1'b1; end
            4'h8: begin use_imm = 1'b1; id_wen = 1'b1; id_used = 2'b01; end
            4'hA: begin use_imm = 1'b1; id_wen = 1'b1; id_load = 1'b1; id_used = 2'b01; end
            4'hB: begin use_imm = 1'b1; id_store = 1'b1; end
            4'hC: begin id_branch = 1'b1; end
            default: begin id_used = 2'b00; end
        endcase
    end

    logic [31:0] rs1_val;
    logic [31:0] rs2_val;
    logic [3:0] wb_rd;
    logic wb_wen;
    logic wb_valid;
    logic [31:0] wb_result;

    register_file_if #(.REGISTER_COUNT(16), .DATA_WIDTH(32), .READ_PORTS(2), .WRITE_PORTS(1)) rf_if ();
    assign rf_if.read_address = {id_rs2, id_rs1};
    assign rf_if.write_address = wb_rd;
    assign rf_if.write_data = wb_result;
    assign rf_if.write_enable = wb_valid && wb_wen;
    assign rs1_val = rf_if.read_data[0];
    assign rs2_val = rf_if.read_data[1];

    register_file #(.REGISTER_COUNT(16), .DATA_WIDTH(32), .CONSTANT_MASK(16'h0001)) u_rf (
        .clk, .n_rst(rst_n), .rfif(rf_if.file)
    );

    logic [3:0] ex_rd;
    logic ex_wen;
    logic ex_load;
    logic ex_store;
    logic [31:0] ex_store_data;
    logic ex_valid;
    logic [31:0] ex_result;
    logic [1:0][2:0] fwd_grant;
    logic [31:0] fwd_a;
    logic [31:0] fwd_b;
    logic [31:0] alu_b;

    // Producer 0 is EX (youngest), producer 1 is WB; grant bit 2 keeps the file value.
    forwarding #(.INDEX_WIDTH(4), .SOURCE_COUNT(2), .PRODUCER_COUNT(2)) u_fwd (
        .source({id_rs2, id_rs1}), .source_used(id_used),
        .destination({wb_rd, ex_rd}),
        .available({wb_valid && wb_wen, ex_valid && ex_wen && !ex_load}),
        .grant(fwd_grant)
    );

    hazard_detection #(.INDEX_WIDTH(4), .SOURCE_COUNT(2), .PRODUCER_COUNT(1)) u_haz (
        .source({id_rs2, id_rs1}), .source_used(id_used),
        .destination(ex_rd), .pending(ex_valid && ex_load), .interlock
    );

    assign fwd_a = fwd_grant[0][0] ? ex_result : fwd_grant[0][1] ? wb_result : rs1_val;
    assign fwd_b = fwd_grant[1][0] ? ex_result : fwd_grant[1][1] ? wb_result : rs2_val;
    assign alu_b = use_imm ? id_imm : fwd_b;

    assign br_target = id_pc + id_imm;
    assign br_taken = id_valid && id_branch && !stall && fwd_a != fwd_b;
    assign stall = (id_valid && interlock) || mem_wait;

    // EX: the ALU holds its result while the memory access waits.
    logic issue;
    logic [38:0] ex_q;

    assign issue = id_valid && !stall;

    alu #(.DATA_WIDTH(32)) u_alu (
        .clk, .n_rst(rst_n), .req_valid(issue), .req_ready(), .op(alu_op),
        .a(fwd_a), .b(alu_b), .rsp_valid(), .rsp_ready(!mem_wait),
        .result(ex_result), .zero(), .neg(), .overflow()
    );

    pipeline_register #(.DATA_WIDTH(39)) u_ex (
        .clk, .n_rst(rst_n), .load_enable(issue),
        .action(issue ? LOAD : mem_wait ? HOLD : INVALIDATE),
        .data_in({id_rd, id_wen, id_load, id_store, fwd_b}),
        .data_out(ex_q), .valid(ex_valid)
    );

    assign {ex_rd, ex_wen, ex_load, ex_store, ex_store_data} = ex_q;
    assign dmem_valid = ex_valid && (ex_load || ex_store);
    assign dmem_write = ex_store;
    assign dmem_addr = ex_result;
    assign dmem_wdata = ex_store_data;
    assign mem_wait = dmem_valid && !dmem_ready;

    // WB: load data arrives from the data bus one cycle after its request.
    logic [37:0] wb_q;
    logic wb_load;
    logic [31:0] wb_alu;

    pipeline_register #(.DATA_WIDTH(38)) u_wb (
        .clk, .n_rst(rst_n), .load_enable(ex_valid && !mem_wait),
        .action(ex_valid && !mem_wait ? LOAD : INVALIDATE),
        .data_in({ex_rd, ex_wen, ex_load, ex_result}),
        .data_out(wb_q), .valid(wb_valid)
    );

    assign {wb_rd, wb_wen, wb_load, wb_alu} = wb_q;
    assign wb_result = wb_load ? dmem_rdata : wb_alu;
endmodule
