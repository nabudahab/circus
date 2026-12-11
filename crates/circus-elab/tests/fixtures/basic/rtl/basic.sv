// Registers and combinational forms the elaborator must recognise.
module basic (
  input  logic       clk,
  input  logic       rst_n,
  input  logic       srst,
  input  logic       en,
  input  logic [7:0] d,
  input  logic [1:0] sel,
  input  logic [3:0] a,
  input  logic [3:0] b,
  output logic [7:0] q_async,
  output logic [7:0] q_sync,
  output logic [3:0] y_if,
  output logic [3:0] y_case,
  output logic [3:0] y_tern,
  output logic [3:0] y_assign,
  output logic [3:0] y_part,
  output logic [7:0] word
);
  // Asynchronous active-low reset with an enable.
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      q_async <= 8'h0;
    end else if (en) begin
      q_async <= d;
    end
  end

  // Synchronous active-high reset, Verilog-2001 style.
  always @(posedge clk) begin
    if (srst)
      q_sync <= 8'hA5;
    else
      q_sync <= q_sync + 8'd1;
  end

  always_comb begin
    if (sel == 2'd0)
      y_if = a;
    else if (sel == 2'd1)
      y_if = b;
    else
      y_if = a & b;
  end

  always_comb begin
    y_case = 4'h0;
    case (sel)
      2'd0: y_case = a;
      2'd1, 2'd2: y_case = b;
      default: y_case = ~a;
    endcase
  end

  assign y_tern = en ? a : b;
  assign y_assign = a ^ b;
  assign y_part = d[5:2];
  assign word[7:4] = a;
  assign word[3:0] = b;

  // A packed two-dimensional array: an element select is a bit range.
  logic [1:0][2:0] grid;
  logic [2:0] g_row, g_rowvar;
  logic g_bit, g_var;
  assign grid = d[5:0];
  assign g_row = grid[1];
  assign g_bit = grid[1][2];
  assign g_var = grid[0][sel];
  assign g_rowvar = grid[sel[0]];
endmodule
