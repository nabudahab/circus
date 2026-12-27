# Pipe (`examples/pipe`)

A small 3-stage SystemVerilog streaming pipeline (`producer` → `filter` → `consumer`) using a SystemVerilog `interface` (`stream`) and a self-contained Verilator testbench (`rtl/tb_pipe.sv`).

`producer` emits sequential bytes, `filter` drops odd bytes, and `consumer` accumulates the even bytes. This example is also used as an end-to-end fixture by `circus_core_tests` to verify `slang` RTL import, `MismatchChecker` rules, and Verilator VCD simulation.

## Open in Circus

Import the RTL folder directly from Circus:

1. Launch `./circus/build/circus`.
2. Choose **RTL › Import from RTL Folder...** and select `examples/pipe/rtl`.
3. Press **`Ctrl+R`** to simulate `rtl/tb_pipe.sv` with Verilator and step through cycles on the canvas.

## Files

| Path | Role |
| --- | --- |
| `rtl/stream.sv` | `stream` interface with `valid`, `ready`, and `data[7:0]` (`initiator`/`target` modports) |
| `rtl/producer.sv` | Byte counter source driving `stream.initiator` |
| `rtl/filter.sv` | Drops odd bytes between `in` (`stream.target`) and `out` (`stream.initiator`) |
| `rtl/consumer.sv` | Accumulates incoming bytes into `total` |
| `rtl/pipe.sv` | Structural top module wiring `producer`, `filter`, and `consumer` |
| `rtl/tb_pipe.sv` | Verilator testbench dumping a `.vcd` waveform |
