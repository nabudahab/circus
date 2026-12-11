package alu_ops_pkg;
    typedef enum logic [3:0] {
        ALU_ADD, ALU_SUB, ALU_AND, ALU_OR, ALU_XOR,
        ALU_SLL, ALU_SRL, ALU_SRA, ALU_SLT, ALU_SLTU,
        ALU_MIN, ALU_MAX, ALU_MINU, ALU_MAXU, ALU_PASS_B
    } alu_op_t;
endpackage
