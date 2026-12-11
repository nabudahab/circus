// Fixture design for the tracer tests (crates/circus-core/tests/trace.rs).
// trace_top.vcd records tb_trace below; trace_top.json is its implementation graph.
module trace_top (
  input  logic       clk,
  input  logic       rst_n,
  input  logic       en,
  input  logic [1:0] sel,
  input  logic [7:0] a,
  input  logic [7:0] b,
  output logic [7:0] y
);
  logic [7:0] sum, dbl, q, qb, xr, xo, m, ghost;

  assign sum = a + b;                       // comb chain: sum -> dbl
  assign dbl = sum << 1;

  always @(posedge clk or negedge rst_n)    // enable register, async active-low reset
    if (!rst_n) q <= 8'h0;
    else if (en) q <= dbl;

  always @(posedge clk or negedge rst_n)    // mis-polarized reset
    if (rst_n) qb <= 8'h0;
    else qb <= a;

  always @(posedge clk)                     // no reset: x until en loads it
    if (en) xr <= b;

  assign xo = xr + 8'd1;

  always @* begin                           // if/case branch selection
    m = 8'h0;
    case (sel)
      2'd0: m = a;
      2'd1: m = b;
      default: if (en) m = sum; else m = q;
    endcase
  end

  assign ghost = q;                         // not recorded in the waveform

  trace_inv u_inv (.i(m), .o(y));
endmodule

module trace_inv (
  input  logic [7:0] i,
  output logic [7:0] o
);
  assign o = ~i;
endmodule

module tb_trace;
  logic clk = 0, rst_n = 1, en = 0;
  logic [1:0] sel = 0;
  logic [7:0] a = 8'h03, b = 8'h05;
  logic [7:0] y;
  trace_top dut (.*);
  always #5 clk = ~clk;
  initial begin
    $dumpfile("trace_top.vcd");
    $dumpvars(0, tb_trace);
    #2  rst_n = 0;
    #10 rst_n = 1;                          // t=12
    #6  en = 1; a = 8'h10;                  // t=18
    #10 en = 0; sel = 1;                    // t=28
    #10 sel = 2; b = 8'h07;                 // t=38
    #4  sel = 3; en = 1;                    // t=42
    #6  en = 1'bx;                          // t=48
    #12 $finish;                            // t=60
  end
endmodule
