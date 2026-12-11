package misc_pkg;
  typedef enum logic [1:0] { IDLE, RUN, DONE } state_t;
  typedef struct packed { logic [3:0] tag; logic ok; } item_t;
endpackage

module misc import misc_pkg::*; (
  input  logic       clk,
  input  logic       rst_n,
  input  logic [3:0] a,
  input  logic [1:0] addr,
  output item_t      item,
  output state_t     state,
  output logic [3:0] rd
);
  logic [3:0] mem [0:3];
  logic [3:0] lanes;
  logic       any_set;

  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) state <= IDLE;
    else begin
      casez (a)
        4'b1???: state <= DONE;
        default: state <= RUN;
      endcase
    end
  end

  always_ff @(posedge clk) begin
    mem[addr] <= a;
    item.tag <= a;
    item.ok <= $signed(a) > 0;
  end

  assign rd = mem[addr];

  for (genvar i = 0; i < 4; i++) begin : g_lane
    logic t;
    assign t = a[i] & rst_n;
    assign lanes[i] = t;
  end

  always_comb begin
    any_set = 1'b0;
    for (int j = 0; j < 4; j++) begin
      if (a[j]) any_set = 1'b1;
    end
  end
endmodule
