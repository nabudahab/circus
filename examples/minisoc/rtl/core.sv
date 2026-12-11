// core: three-stage pipelined 16-bit CPU with four registers.
//
//   Fetch              pc_q addresses the program ROM.
//   Decode/regread     ifid_* holds the fetched instruction. Jumps resolve
//                      here. Registers are read, and the execute result is
//                      bypassed to an instruction that needs it.
//   Execute/writeback  idex_* drives the ALU and the data memory port. The
//                      result is written to the register file at the edge.
//
// Instruction: [15:12] op, [11:10] rd, [9:8] rs1, [7:6] rs2, [7:0] imm.
//   ADD SUB AND OR XOR  rd = rs1 op rs2
//   LI   rd = imm             LD   rd = mem[rs1]     ST   mem[rs1] = rs2
//   JNB  pc = imm if !btn     JMP  pc = imm
module core (
  input  logic        clk,
  input  logic        rst_n,
  input  logic        btn,
  // Data memory request bundle "dmem" (valid/ready).
  output logic        dmem_valid,
  input  logic        dmem_ready,
  output logic        dmem_we,
  output logic [15:0] dmem_addr,
  output logic [15:0] dmem_wdata,
  input  logic [15:0] dmem_rdata
);
  localparam logic [3:0] OP_NOP = 4'h0, OP_ADD = 4'h1, OP_SUB = 4'h2,
                         OP_AND = 4'h3, OP_OR  = 4'h4, OP_XOR = 4'h5,
                         OP_LI  = 4'h6, OP_LD  = 4'h7, OP_ST  = 4'h8,
                         OP_JNB = 4'h9, OP_JMP = 4'hA;

  logic        stall;

  // ---------------------------------------------------------------- Fetch
  logic [7:0]  pc_q, pc_next, pc_plus1;
  logic [15:0] rom_data;
  logic        id_jump;
  logic [7:0]  id_imm;

  assign pc_plus1 = pc_q + 8'd1;
  assign pc_next  = id_jump ? id_imm : pc_plus1;

  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n)      pc_q <= 8'd0;
    else if (!stall) pc_q <= pc_next;
  end

  // Program ROM. Expected gpio_out writes: 0008 0005 0015 0095, then 0085
  // after btn is pressed.
  always_comb begin
    case (pc_q)
      8'd0:    rom_data = 16'h6C80; // LI  r3, 0x80     GPIO address
      8'd1:    rom_data = 16'h6005; // LI  r0, 0x05
      8'd2:    rom_data = 16'h6403; // LI  r1, 0x03
      8'd3:    rom_data = 16'h1840; // ADD r2, r0, r1   r2 = 0x08 (r1 bypassed)
      8'd4:    rom_data = 16'h8380; // ST  [r3], r2     gpio = 0x0008
      8'd5:    rom_data = 16'h2A40; // SUB r2, r2, r1   r2 = 0x05
      8'd6:    rom_data = 16'h8380; // ST  [r3], r2     gpio = 0x0005
      8'd7:    rom_data = 16'h6410; // LI  r1, 0x10     RAM address
      8'd8:    rom_data = 16'h5A40; // XOR r2, r2, r1   r2 = 0x15
      8'd9:    rom_data = 16'h8180; // ST  [r1], r2     ram[0x10] = 0x15
      8'd10:   rom_data = 16'h8380; // ST  [r3], r2     gpio = 0x0015
      8'd11:   rom_data = 16'h6800; // LI  r2, 0x00
      8'd12:   rom_data = 16'h7900; // LD  r2, [r1]     r2 = 0x15
      8'd13:   rom_data = 16'h4AC0; // OR  r2, r2, r3   r2 = 0x95 (load bypassed)
      8'd14:   rom_data = 16'h8380; // ST  [r3], r2     gpio = 0x0095
      8'd15:   rom_data = 16'h900F; // JNB 15           wait for btn
      8'd16:   rom_data = 16'h3AC0; // AND r2, r2, r3   r2 = 0x80
      8'd17:   rom_data = 16'h1A00; // ADD r2, r2, r0   r2 = 0x85
      8'd18:   rom_data = 16'h8380; // ST  [r3], r2     gpio = 0x0085
      8'd19:   rom_data = 16'hA013; // JMP 19           halt
      default: rom_data = 16'h0000; // NOP
    endcase
  end

  // ------------------------------------------------------- Decode/regread
  logic        ifid_valid;
  logic [15:0] ifid_instr;

  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      ifid_valid <= 1'b0;
      ifid_instr <= 16'h0000;
    end else if (!stall) begin
      ifid_valid <= !id_jump;  // squash the instruction fetched behind a jump
      ifid_instr <= rom_data;
    end
  end

  logic [3:0]  id_op;
  logic [1:0]  id_rd, id_rs1, id_rs2;
  logic        id_we;

  assign id_op   = ifid_valid ? ifid_instr[15:12] : OP_NOP;
  assign id_rd   = ifid_instr[11:10];
  assign id_rs1  = ifid_instr[9:8];
  assign id_rs2  = ifid_instr[7:6];
  assign id_imm  = ifid_instr[7:0];
  assign id_we   = (id_op >= OP_ADD) && (id_op <= OP_LD);
  assign id_jump = (id_op == OP_JMP) || ((id_op == OP_JNB) && !btn);

  // Register file: four 16-bit registers, packed so the waveform records them.
  logic [3:0][15:0] rf_q;
  logic [15:0] rs1_rf, rs2_rf;

  assign rs1_rf = rf_q[id_rs1];
  assign rs2_rf = rf_q[id_rs2];

  // Bypass: the instruction in execute writes its result at the coming edge,
  // after this stage has read the register file.
  logic        idex_we;
  logic [1:0]  idex_rd;
  logic [15:0] wb_data;
  logic        fwd_a, fwd_b;
  logic [15:0] id_a, id_b;

  assign fwd_a = idex_we && (idex_rd == id_rs1);
  assign fwd_b = idex_we && (idex_rd == id_rs2);
  assign id_a  = fwd_a ? wb_data : rs1_rf;
  assign id_b  = fwd_b ? wb_data : rs2_rf;

  // ---------------------------------------------------- Execute/writeback
  logic [3:0]  idex_op;
  logic [15:0] idex_a, idex_b;
  logic [7:0]  idex_imm;

  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      idex_op  <= OP_NOP;
      idex_rd  <= 2'd0;
      idex_we  <= 1'b0;
      idex_a   <= 16'h0000;
      idex_b   <= 16'h0000;
      idex_imm <= 8'h00;
    end else if (!stall) begin
      idex_op  <= id_op;
      idex_rd  <= id_rd;
      idex_we  <= id_we;
      idex_a   <= id_a;
      idex_b   <= id_b;
      idex_imm <= id_imm;
    end
  end

  logic [15:0] alu_y;

  always_comb begin
    case (idex_op)
      OP_ADD:  alu_y = idex_a + idex_b;
      OP_SUB:  alu_y = idex_a - idex_b;
      OP_AND:  alu_y = idex_a & idex_b;
      OP_OR:   alu_y = idex_a | idex_b;
      OP_XOR:  alu_y = idex_a ^ idex_b;
      default: alu_y = 16'h0000;
    endcase
  end

  always_comb begin
    case (idex_op)
      OP_LI:   wb_data = {8'h00, idex_imm};
      OP_LD:   wb_data = dmem_rdata;
      default: wb_data = alu_y;
    endcase
  end

  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n)                 rf_q <= '0;
    else if (idex_we && !stall) rf_q[idex_rd] <= wb_data;
  end

  assign dmem_valid = (idex_op == OP_LD) || (idex_op == OP_ST);
  assign dmem_we    = (idex_op == OP_ST);
  assign dmem_addr  = idex_a;
  assign dmem_wdata = idex_b;

  // Hold every stage while a memory request waits for its target.
  assign stall = dmem_valid && !dmem_ready;
endmodule
