// General-purpose I/O register in the io_clk domain. A request carries
// {write, data}; a write sets gpio_out to data[7:0]. Every request returns
// {16'b0, gpio_in, gpio_out} and completes in the cycle it is presented.
module gpio (
    input  logic        clk,
    input  logic        rst_n,
    input  logic        bus_valid,
    input  logic [32:0] bus_write_data,
    output logic        bus_ready,
    output logic [31:0] bus_read_data,
    input  logic [7:0]  gpio_in,
    output logic [7:0]  gpio_out
);
    assign bus_ready = 1'b1;
    assign bus_read_data = {16'b0, gpio_in, gpio_out};

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            gpio_out <= '0;
        end
        else if (bus_valid && bus_write_data[32]) begin
            gpio_out <= bus_write_data[7:0];
        end
    end
endmodule
