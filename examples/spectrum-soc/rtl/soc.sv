// System: the core's data bus reaches a 1 KiB RAM at 0x0000_0000 and a GPIO
// register at 0xFFFF_FF00 that runs on the asynchronous io_clk. A CDC bridge
// carries each GPIO request and its response between the domains, and a
// reset synchronizer releases the io_clk domain from rst_n. Every connection
// between instances is a named bundle: <bundle>_valid, <bundle>_ready, ...
module soc #(
    parameter string PROGRAM = ""
) (
    input  logic       clk,
    input  logic       rst_n,
    input  logic       io_clk,
    input  logic [7:0] gpio_in,
    output logic [7:0] gpio_out
);
    logic        dmem_valid;
    logic        dmem_write;
    logic [31:0] dmem_addr;
    logic [31:0] dmem_wdata;
    logic        dmem_ready;
    logic [31:0] dmem_rdata;
    logic [31:0] dec_addr;
    logic [1:0]  dec_hit;
    logic        ram_read_enable;
    logic [7:0]  ram_read_address;
    logic [31:0] ram_read_data;
    logic [7:0]  ram_write_address;
    logic [3:0]  ram_write_enable;
    logic [31:0] ram_write_data;
    logic        io_valid;
    logic [32:0] io_write_data;
    logic        io_complete;
    logic [31:0] io_read_data;
    logic        gpio_bus_valid;
    logic [32:0] gpio_bus_write_data;
    logic        gpio_bus_ready;
    logic [31:0] gpio_bus_read_data;
    logic        io_rst_n;

    core #(.PROGRAM(PROGRAM)) u_core (
        .clk, .rst_n, .dmem_valid, .dmem_write, .dmem_addr, .dmem_wdata,
        .dmem_ready, .dmem_rdata
    );

    dbus u_bus (
        .clk, .rst_n,
        .cpu_valid(dmem_valid), .cpu_write(dmem_write), .cpu_addr(dmem_addr),
        .cpu_wdata(dmem_wdata), .cpu_ready(dmem_ready), .cpu_rdata(dmem_rdata),
        .dec_addr, .dec_hit,
        .ram_read_enable, .ram_read_address, .ram_read_data,
        .ram_write_address, .ram_write_enable, .ram_write_data,
        .io_valid, .io_write_data, .io_complete, .io_read_data
    );

    address_decoder #(
        .ADDRESS_WIDTH(32), .WINDOWS(2),
        .BASES({32'hFFFF_FF00, 32'h0000_0000}),
        .SIZES({33'h100, 33'h400})
    ) u_dec (
        .address(dec_addr), .hit(dec_hit)
    );

    ram #(.DATA_WIDTH(32), .DEPTH(256)) u_ram (
        .clk,
        .read_enable(ram_read_enable), .read_address(ram_read_address),
        .read_data(ram_read_data),
        .write_address(ram_write_address), .write_enable(ram_write_enable),
        .write_data(ram_write_data)
    );

    reset_synchronizer #(.STAGES(3)) u_io_rst (
        .clk(io_clk), .n_rst(rst_n), .sync_n_rst(io_rst_n)
    );

    cdc_bridge #(.REQUEST_WIDTH(33), .RESPONSE_WIDTH(32)) u_bridge (
        .source_clk(clk), .source_n_rst(rst_n),
        .source_valid(io_valid), .source_write_data(io_write_data),
        .source_complete(io_complete), .source_read_data(io_read_data),
        .destination_clk(io_clk), .destination_n_rst(io_rst_n),
        .destination_valid(gpio_bus_valid), .destination_write_data(gpio_bus_write_data),
        .destination_ready(gpio_bus_ready), .destination_read_data(gpio_bus_read_data)
    );

    gpio u_gpio (
        .clk(io_clk), .rst_n(io_rst_n),
        .bus_valid(gpio_bus_valid), .bus_write_data(gpio_bus_write_data),
        .bus_ready(gpio_bus_ready), .bus_read_data(gpio_bus_read_data),
        .gpio_in, .gpio_out
    );
endmodule
