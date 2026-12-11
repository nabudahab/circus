// xbar: routes the core's valid/ready requests to one of two targets.
//   dmem_addr[7] = 0  ->  target 0 (bundle s0, RAM,  0x00-0x7F)
//   dmem_addr[7] = 1  ->  target 1 (bundle s1, GPIO, 0x80-0xFF)
// Purely combinational: the selected target answers in the same cycle.
module xbar (
  // Initiator bundle "m".
  input  logic        m_valid,
  output logic        m_ready,
  input  logic        m_we,
  input  logic [15:0] m_addr,
  input  logic [15:0] m_wdata,
  output logic [15:0] m_rdata,
  // Target bundle "s0".
  output logic        s0_valid,
  input  logic        s0_ready,
  output logic        s0_we,
  output logic [15:0] s0_addr,
  output logic [15:0] s0_wdata,
  input  logic [15:0] s0_rdata,
  // Target bundle "s1".
  output logic        s1_valid,
  input  logic        s1_ready,
  output logic        s1_we,
  output logic [15:0] s1_addr,
  output logic [15:0] s1_wdata,
  input  logic [15:0] s1_rdata
);
  logic sel;

  assign sel      = m_addr[7];

  assign s0_valid = m_valid && !sel;
  assign s0_we    = m_we;
  assign s0_addr  = m_addr;
  assign s0_wdata = m_wdata;

  assign s1_valid = m_valid && sel;
  assign s1_we    = m_we;
  assign s1_addr  = m_addr;
  assign s1_wdata = m_wdata;

  assign m_ready  = sel ? s1_ready : s0_ready;
  assign m_rdata  = sel ? s1_rdata : s0_rdata;
endmodule
