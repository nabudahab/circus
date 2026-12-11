// A function that reads module signals in its body, not through arguments.
module func (
  input  logic [3:0] a,
  input  logic [3:0] b,
  input  logic       sel,
  output logic [3:0] y
);
  function automatic logic [3:0] mix();
    logic [3:0] w;
    w = a ^ b;
    return w;
  endfunction

  assign y = sel ? mix() : a;
endmodule
