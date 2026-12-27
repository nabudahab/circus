# Prism Singlecycle (`rv32i_zicsr_zifencei`)

Self-contained RV32I + Zicsr + Zifencei Singlecycle core and uncached tile
copied from Prism for designing, checking, simulating, and debugging inside
Circus.

## Open in Circus

Launch Circus and open either diagram (or this folder):

```sh
./circus/build/circus examples/prism-singlecycle/datapath.circus.json
# Or start from the tile wrapper and double-click `core` to drill down:
./circus/build/circus examples/prism-singlecycle/core_tile.circus.json
```

Both `.circus.json` files declare `rtlFiles`, `simFiles`, `includeDirs`,
`elaborationTop`, and `testbench`, so every toolbar action works out of the box:

- **Check Mismatches (`F5`)** elaborates the RTL via `slang` using `include/`
  and compares the diagram against the elaborated module.
- **Run Verilator (`Ctrl+R`)** compiles `tb/tb_core_tile.sv` (which executes
  `tb/mult.asm`, computing `2 * 4 = 8` via shift-and-add on the stack), writes
  `core_tile.vcd`, and loads live cycle-by-cycle values onto the canvas.
- Select a block and click **HDL** to jump to its file and line under
  `rtl/`. Double-click a module to open its subdiagram or see the available
  options for creating one.
- **Open Testbench** opens `tb/tb_core_tile.sv`.

## Layout

| Path | Contents |
| --- | --- |
| `core_tile.circus.json` | Top-level tile diagram (`core`, `instruction_cache`, `data_cache`) |
| `datapath.circus.json` | Hand-laid-out Singlecycle datapath diagram (`vcdScope: "core"`) |
| `rtl/` | Singlecycle core, units, register file, and uncached transports |
| `include/` | SystemVerilog packages, interfaces, and RV32I config headers |
| `tb/tb_core_tile.sv` | Self-contained Verilator testbench (supports optional `+IMAGE=<hex>`) |
| `tb/mult.asm` | Assembly source for the embedded default program |
