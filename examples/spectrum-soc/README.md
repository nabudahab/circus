# Spectrum SoC example

A small system built from real components of the Spectrum RTL library, with a
self-checking testbench, a system level and a register level diagram, and five
architectural bugs to find. Use it to try Circus on a design with a pipeline,
forwarding, an interlock, an address map and a second clock domain.

## What the design does

`soc` contains a four-stage in-order core, a 1 KiB RAM and a GPIO register
that runs on its own clock:

| Address | Target | Clock |
| --- | --- | --- |
| `0x0000_0000`–`0x0000_03FF` | `u_ram` (Spectrum `ram`) | `clk` |
| `0xFFFF_FF00`–`0xFFFF_FFFF` | `u_gpio`, reached through `u_bridge` (Spectrum `cdc_bridge`) | `io_clk` |

`core` runs IF, ID, EX and WB:

- **IF**: `pc_q` addresses the program ROM `u_imem`. The ROM registers its
  read, so its output `id_instr` is the instruction in ID.
- **ID**: decode, register file `u_rf` (16 × 32 bits, `r0` reads zero),
  forwarding unit `u_fwd` with muxes `fwd_a`/`fwd_b`, load-use interlock
  `u_haz`, and branch resolution (`BNE`) with a one-cycle flush.
- **EX**: the ALU `u_alu` registers its result (`PIPELINE_STAGES = 1`), so
  `ex_result` is the EX value. Loads and stores issue on the `dmem` bundle
  here; `dmem_ready` low holds the pipeline.
- **WB**: `wb_result` is the ALU result or the load data and writes the file.

The instruction word is `[31:28]` opcode, `[27:24]` rd, `[23:20]` rs1,
`[19:16]` rs2, `[15:0]` signed immediate. Opcodes: `1` ADD, `2` SUB, `3` AND,
`4` OR, `5` XOR, `6` SLT, `8` ADDI, `A` LW, `B` SW, `C` BNE; `0` is a NOP.
[`tb/program.hex`](tb/program.hex) sums 5 + 4 + 3 + 2 + 1 in a loop, stores
and reloads the sum, writes the GPIO through the bridge, reads it back, stores
the result and halts on a branch to itself. The program exercises both forwarding paths, both
interlocks (load-use on an operand and on store data), taken branches and
GPIO accesses that wait 14 to 15 cycles for the bridge.

## Spectrum components

Unmodified copies live under [`rtl/spectrum/`](rtl/spectrum/), with their
manifests; [`PROVENANCE.md`](rtl/spectrum/PROVENANCE.md) lists each file, its
Spectrum path and its terms.

| Instance | Spectrum component | Parameters |
| --- | --- | --- |
| `u_core.u_imem` | `storage/rom` | 64 words, `INIT_FILE` = program |
| `u_core.u_ifid`, `u_ex`, `u_wb` | `buffers/pipeline_register` | 32, 39, 38 bits |
| `u_core.u_rf` | `storage/register_file` | 16 × 32, 2 read, 1 write, `r0` constant |
| `u_core.u_fwd` | `microarchitecture/forwarding` | 2 sources, 2 producers (EX, WB) |
| `u_core.u_haz` | `microarchitecture/hazard_detection` | 2 sources, 1 producer (load in EX) |
| `u_core.u_alu` | `arithmetic/alu` (+ `arithmetic/common`) | 32 bits, one stage |
| `u_dec` | `interconnect/address_decoder` | 2 windows |
| `u_ram` | `storage/ram` | 256 × 32 |
| `u_bridge` | `clocking/cdc_bridge` (+ `clocking/synchronizer`) | 33-bit request, 32-bit response |
| `u_io_rst` | `clocking/reset_synchronizer` | 3 stages on `io_clk` |

The glue is four files in [`rtl/`](rtl/): `core.sv`, `dbus.sv` (routes the
core's requests by decoder hit and returns the selected response), `gpio.sv`
(the `io_clk` register) and `soc.sv` (instances and wiring only).

## Run the testbench

Requires Verilator 5.020 or newer (with `--timing`), GNU Make and a C++
compiler, and Git for the bug patches. Run every command below from
`examples/spectrum-soc`, with `circus` on `PATH` (see Build in the top-level
README).

```sh
cd examples/spectrum-soc
./run.sh
```

`run.sh` builds `tb/tb_soc.sv` twice, once with `--trace` and once with
`--trace-fst`, runs both builds and writes into `out/clean/` (ignored by Git):
`tb_soc.vcd`, `tb_soc.fst`, `sim.log` and the build directories. Expected
output (about 10 s):

```text
  ok       r1           0x0
  ok       r2           0xf
  ...
  ok       ram[0x44]    0xa50e
  ok       gpio_out     0xe
PASS tb_soc
```

The bench runs 300 `clk` cycles (10 ns) with `io_clk` at 33 ns, then compares
`r1`–`r10`, two RAM words and `gpio_out`. A mismatch prints `MISMATCH` with
the observed and expected values, and the bench ends with `FAIL tb_soc`;
`run.sh` then exits 1 (2 when the build fails).

**Simulator choice.** Icarus Verilog 12 would show X in its waveforms but
cannot build this design: it rejects the interface port of Spectrum's
`register_file`, rejects the loop-variable index into packed port arrays in
`forwarding`, aborts on an internal assertion in `address_decoder`, and
reports unsupported constant selects in the ALU's `always_comb`. Verilator
simulates two-state, so these waveforms hold no X or Z values, and the view
shows none.

## Bugs

Each patch in [`bugs/`](bugs/) changes only the glue. `./run.sh bug <name>`
copies `circus.toml`, `rtl/`, `tb/` and `diagrams/` to `out/<name>/`, applies
the patch there and simulates the copy; the waveforms `tb_soc.vcd` and
`tb_soc.fst` land beside it. Your `rtl/` is not changed. Every bug prints
`FAIL`, so `run.sh` exits 1 even though it wrote the waveforms; in a script
that uses `set -e`, write `./run.sh bug <name> || [ $? -eq 1 ]`, which still
stops when the build fails (exit 2).

| Bug | Change | Observed |
| --- | --- | --- |
| `forward-ex-disconnected` | `core.sv`: `fwd_a` drops the EX input (`ex_result`); it takes the WB value or the file value only | `FAIL`, 12 mismatches: `r1` = `0xffffffff`, `r2` = `0x1e`, `ram[0x40]` = `0x1e`, `gpio_out` = `0x01`. `BNE` and `ADDI r1` read a stale `r1` from the file, so the loop count and every later result are wrong |
| `ex-reset-polarity` | `core.sv`: `u_ex` gets `.n_rst(!rst_n)` | `FAIL`, 12 mismatches: every checked value is 0. `ex_valid` is held low once reset releases, so nothing reaches EX |
| `decoder-targets-swapped` | `soc.sv`: `u_dec` window order swapped, so `hit[0]` is the GPIO window | `FAIL`, 9 mismatches: `ram[0x40]` = 0 and `r3` = `0xa50f`: the RAM store and load reach the GPIO through the bridge, and the GPIO store lands in RAM |
| `and-or-swapped` | `core.sv`: opcodes `3` and `4` decode to `ALU_OR` and `ALU_AND` | `FAIL`, 2 mismatches: `r9` = `0xa51e`, `r10` = 0 |
| `cdc-bridge-bypassed` | `soc.sv`: `u_bridge` removed; the `io` bundle drives `u_gpio` directly across clock domains | `FAIL`, 5 mismatches: `gpio_out` = 0, `r8` and `ram[0x44]` = `0xa500`. The one-cycle write pulse on `clk` falls between `io_clk` edges and is lost |

The last bug depends on clock phase: at some `io_clk` periods an edge lands
inside the pulse and the bench passes. That is the nature of a missing
synchronizer, and why Circus finds it statically: the diagram still draws the
bridge, so `circus check` reports it (see below).

## Diagrams

[`circus.toml`](circus.toml) lists the sources in dependency order and the
diagram files. Both diagrams are plain draw.io XML.

- [`diagrams/soc.drawio`](diagrams/soc.drawio), page `soc` (`module = soc`,
  `level = system`): one block per instance (`kind = module`; `u_bridge` and
  `u_io_rst` are `kind = sync`), `port` blocks for the top-level signals, and
  one edge per bundle connection. An omission note covers the clock and reset
  pins.
- [`diagrams/core.drawio`](diagrams/core.drawio), page `datapath`
  (`module = core`, `level = register`): PC, IMEM, the three pipeline bars,
  decode, register file, forwarding and hazard units, the forwarding and
  immediate muxes, branch compare and target, ALU, stall control, memory wait
  and the WB mux. Each block's `rtl` lists module-local signals; each edge
  names its source and destination signal. An omission note covers the
  register file's range flags, which `core` never reads.

`u_imem` and `u_alu` register their outputs inside the Spectrum components.
Their blocks bind those outputs (`id_instr`, `ex_result`) and stand clear of
the bars, in the stage that uses the output: IMEM in ID, just after the IF/ID
bar, and the ALU in EX, just after the ID/EX bar. Circus finds the register in
the RTL, inside the instance that drives the output, so an edge into the block
may cross the bar (the operands from ID) or stay within the stage (`mem_wait`,
which holds the ALU's result register, comes from EX). A note beside each of
the two blocks says so on the page.

The memory request leaves EX: `ex_valid`, `ex_load`, `ex_store` and
`ex_store_data` come from the ID/EX register, the address from the ALU. The
request block drives `mem_wait` with `dmem_valid` and `dmem_ready`. At the end
of WB, `wb_load` selects the result, and `wb_valid` with `wb_wen` enables the
register file's write. A wire that crosses an unrelated one hops over it; a
dot marks a branch.

### Bundle naming

At system level, every edge's `rtl` names both ends as
`<instance>.<bundle prefix>`. A bundle is the set of plain ports that share a
prefix: `u_core.dmem` is `dmem_valid`, `dmem_write`, `dmem_addr`,
`dmem_wdata`, `dmem_ready` and `dmem_rdata`. A top-level port block uses the
signal name (`gpio_out`).

| Edge | From | To |
| --- | --- | --- |
| core to bus | `u_core.dmem` | `u_bus.cpu` |
| bus to decoder | `u_bus.dec_addr` | `u_dec.address` |
| decoder to bus | `u_dec.hit` | `u_bus.dec_hit` |
| bus to RAM | `u_bus.ram_read`, `u_bus.ram_write` | `u_ram.read`, `u_ram.write` |
| bus to bridge | `u_bus.io` (`io_valid`, `io_write_data`, `io_complete`, `io_read_data`) | `u_bridge.source` |
| bridge to GPIO | `u_bridge.destination` | `u_gpio.bus` |

### Check the diagrams

```sh
circus check circus.toml
```

The clean design has no findings (exit 0). `crossing` is `not checked` on
`e_gpio_in`: `gpio_in` enters the design from outside, so its launch clock is
unknown, and the bridge captures it on `io_clk`. The `not applicable` list
names the edges a rule has nothing to compare on: those of `core` that start
or end at a port, which the page of `soc` compares, and `gpio_out`, which
leaves the design.

```text
not checked (1):
  diagrams/soc.drawio#soc e_gpio_in: crossing: gpio_in is an input of the design top, so its launch clock is unknown; it is captured on io_clk with no block of kind sync
not applicable (6):
  diagrams/core.drawio#datapath e_dmem_wait e_ex_addr e_ex_store e_ex_wdata e_rdata: crossing: no register launches a value onto the edge and captures it within one cycle in this module or its children; a module port's clocks are compared on the parent's page
  diagrams/soc.drawio#soc e_gpio_out: crossing: no register launches a value onto the edge and captures it within one cycle in the design; what is outside the design top is not compared
0 findings on 2 pages
```

On a bug copy:

```sh
./run.sh bug cdc-bridge-bypassed
circus check out/cdc-bridge-bypassed/circus.toml
```

`check` exits 1 when it reports a finding and 0 when it reports none. Every
bug copy also prints the `e_gpio_in` entry and the `not applicable` list above.
`tests/spectrum.rs` in `crates/circus-cli` checks this table:

| Bug | Findings |
| --- | --- |
| `forward-ex-disconnected` | `unconnected` on `e_ex_fwd_a`: `ex_result` does not reach `fwd_a`. `stage` and `crossing` list the same edge as not checked: there is no path to compare |
| `cdc-bridge-bypassed` | 9 findings: `crossing` on `e_dmem`, `e_dec_addr` and `e_dec_hit` (values launched on `clk` reach `u_gpio` registers on `io_clk` through the bus), `unbound` on `bridge` (`soc` has no `u_bridge`), `undrawn` on `bus` and `gpio` (the `io` bundle reaches `u_gpio` without an edge), `unbound` three times on the clock omission note `n_clocks`, for `u_bridge.destination_clk`, `u_bridge.source_clk` and `u_bridge.source_n_rst`. `unconnected` lists `e_gpio_bus`, `e_io` and `e_io_rst_bridge` as not checked: one end is the missing bridge. Without the bridge, `gpio_in` is captured on `clk` |
| `ex-reset-polarity`, `decoder-targets-swapped`, `and-or-swapped` | none: the structure matches the diagrams; these are value bugs, found by tracing |

### Trace a bug

```sh
./run.sh
circus view circus.toml --wave out/clean/tb_soc.vcd --out clean.html
./run.sh bug forward-ex-disconnected
circus view out/forward-ex-disconnected/circus.toml --wave out/forward-ex-disconnected/tb_soc.vcd --out view.html
```

Each page is self-contained; open it in a browser. The bug's page shows the
patched source of its copy. Click a wrong value to
trace it and step back through the inputs that differ from the clean run.
Take, at each step, the input that went wrong first: step back to it, and
when it went wrong earlier than the step shows, inspect it at that time with
the trace panel's **Inspect at** controls (`◀ edge` steps one clock edge back;
the time field and **Go** jump to an exact time). `tests/spectrum.rs` makes
the same choices against the clean run, and `viewer/test/e2e.py` clicks them:

| Bug | Start | Ends at | Steps |
| --- | --- | --- | --- |
| `forward-ex-disconnected` | `gpio_out` = 0 at 455 ns | `u_core.fwd_a`, `core.sv:147`, the forwarding mux without its EX input | 27 |
| `ex-reset-polarity` | `gpio_out` = 0 at 455 ns | `u_core.u_ex.n_rst` = 1 while `rst_n` is low, the `u_ex` instance at `core.sv:168` | 39 |
| `and-or-swapped` | `u_core.wb_result` = `0xa51e` at 675 ns | `u_core.alu_op` = 3 at `core.sv:91`, the decode line of opcode 3 | 13 |
| `decoder-targets-swapped` | `u_core.wb_result` = 0 at 275 ns | `u_dec`'s window 0 `offset` at `address_decoder.sv:28`: the address is right, the window base (a parameter of `u_dec` in `soc.sv`) is not | 13 |

### Elaborate with slang

```sh
slang --top soc -I rtl/spectrum/storage/register_file/rtl \
    rtl/spectrum/arithmetic/alu/rtl/alu_ops_pkg.sv rtl/spectrum/arithmetic/common/rtl/*.sv \
    rtl/spectrum/arithmetic/alu/rtl/alu.sv rtl/spectrum/storage/*/rtl/*.sv \
    rtl/spectrum/buffers/*/rtl/*.sv rtl/spectrum/microarchitecture/*/rtl/*.sv \
    rtl/spectrum/interconnect/*/rtl/*.sv rtl/spectrum/clocking/synchronizer/rtl/*.sv \
    rtl/spectrum/clocking/cdc_bridge/rtl/*.sv rtl/spectrum/clocking/reset_synchronizer/rtl/*.sv \
    rtl/*.sv
```

Expected: `Build succeeded: 0 errors, 1 warning`. The warning
(`-Wshift-count-overflow` at `alu.sv:123`) is in Spectrum's ALU: with one
32-bit step it shifts a 32-bit word by 32, which yields zero as intended.
