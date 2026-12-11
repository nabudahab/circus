// A function that reads module signals in its body, not through arguments,
// one that writes a module signal, and a case with a default.
module func (
  input  logic [3:0] a,
  input  logic [3:0] b,
  input  logic       sel,
  input  logic [1:0] k,
  output logic [3:0] y,
  output logic [3:0] z,
  output logic [3:0] c,
  input  logic signed [7:0] sd,
  output logic       neg
);
  logic [3:0] shadow;

  function automatic logic [3:0] mix();
    logic [3:0] w;
    w = a ^ b;
    return w;
  endfunction

  function automatic logic [3:0] keep(input logic [3:0] x);
    shadow = x;
    return x;
  endfunction

  assign y = sel ? mix() : a;
  assign z = keep(b);

  always_comb begin
    case (k)
      2'd0: c = 4'd1;
      2'd1: c = 4'd2;
      2'd2: c = 4'd3;
      default: c = 4'd0;
    endcase
  end

  assign neg = sd < 0;
endmodule
