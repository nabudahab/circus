# minisoc: a small pipelined SoC with diagrams and seeded bugs

minisoc is a small SystemVerilog design with a testbench, two draw.io diagrams
that match its RTL, and five patches that each add one bug. Use it to try
Circus on a design small enough to check by hand.

The outputs below are what the commands print. The tests in
`crates/circus-cli/tests/minisoc.rs` check them. Run every command from
`examples/minisoc`, with `circus` on `PATH` (see Build in the top-level
README).

## The design

| File | Module | What it does |
| --- | --- | --- |
| `rtl/soc.sv` | `soc` | Top. Connects the core, the crossbar, RAM, GPIO and the button synchronizer. |
| `rtl/core.sv` | `core` | Three-stage pipelined 16-bit CPU with four registers and a program ROM. |
| `rtl/xbar.sv` | `xbar` | Sends each core request to RAM (`dmem_addr[7]` = 0) or GPIO (`dmem_addr[7]` = 1). |
| `rtl/ram.sv` | `ram` | Sixteen 16-bit words. Not reset. |
| `rtl/gpio.sv` | `gpio` | One 16-bit output register, `gpio_out`. |
| `rtl/sync2.sv` | `sync2` | Two-flop synchronizer for the asynchronous input `btn_async`. |
| `tb/tb_soc.sv` | `tb_soc` | Clock, reset, button press; checks every change of `gpio_out`. |

The core pipeline:

1. **Fetch.** `pc_q` addresses the case-statement ROM.
2. **Decode/register read.** `ifid_valid` and `ifid_instr` hold the fetched
   instruction. Jumps resolve here. The register file is read, and the
   execute stage's result `wb_data` is bypassed to `id_a` or `id_b` when the
   instruction in execute writes a register this one reads.
3. **Execute/writeback.** `idex_*` drives the ALU and the data memory port
   `dmem_*`. The result is written to the register file at the clock edge.

The core reaches RAM and GPIO through a valid/ready request bundle with the
ports `dmem_valid`, `dmem_ready`, `dmem_we`, `dmem_addr`, `dmem_wdata` and
`dmem_rdata`. The clock is `clk`; the reset `rst_n` is asynchronous and active
low.

The program writes `0008`, `0005`, `0015` and `0095` to GPIO, waits for the
button, then writes `0085`.

## Run the testbench

You need [Icarus Verilog](https://steveicarus.github.io/iverilog/) 12 or
later.

```sh
cd examples/minisoc
./run.sh
```

Expected output:

```text
VCD info: dumpfile run.vcd opened for output.
gpio_out expected: 0008@7 0005@9 0015@13 0095@17 0085@45
gpio_out observed: 0008@7 0005@9 0015@13 0095@17 0085@45
(value@cycle, cycles counted from reset release)
PASS
.../tb/tb_soc.sv:60: $finish called at 703000 (1ps)
```

Each entry is a value of `gpio_out` and the clock cycle at which it first
appears. `run.sh` writes the waveform to `run.vcd` and exits 0 on `PASS`,
1 on `FAIL` and 2 when it cannot start.

## Run a bug

```sh
./run.sh bug NAME
```

`run.sh` copies the example to `build/bug-NAME/`, applies `bugs/NAME.patch`
there and simulates the copy. The waveform is `build/bug-NAME/run.vcd`. Your
`rtl/` is not changed.

| Bug | Change | Observed `gpio_out` | Diagram disagrees |
| --- | --- | --- | --- |
| `alu-op` | SUB computes `idex_a + ~idex_b` | `0008@7 0004@9 0014@13 0094@17 0085@45` | No: wrong value, same structure |
| `reset-polarity` | The ID/EX register resets while `rst_n` is high | `(no change)` | No: wrong value, same structure |
| `missing-bypass` | `id_a` and `id_b` come from the register file only | `0005@9 0001@13 0002@17 0080@45` | Yes: `core.drawio` edges `e_fwd_a`, `e_fwd_b`, `e_wb_a`, `e_wb_b` |
| `swapped-bundle` | `soc` connects xbar target `s0` to GPIO and `s1` to RAM | `0015@12` | Yes: `soc.drawio` edges `e_xbar_ram`, `e_xbar_gpio` |
| `no-sync` | The core reads `btn_async` directly | `0008@7 0005@9 0015@13 0095@17 0085@43` | Yes: `soc.drawio` edge `e_sync_core` |

Every bug prints `FAIL`, so `./run.sh bug NAME` exits 1 even though it
wrote the waveform; in a script that uses `set -e`, write
`./run.sh bug NAME || [ $? -eq 1 ]`, which still stops when the simulation
could not start (exit 2). In `no-sync` the last write comes two cycles early:
the button reaches the core without the two synchronizer flops. Its edge
`e_btn_sync` still holds, because `btn_async` still reaches `u_sync.d`.

## The diagrams

`circus.toml` names the RTL sources, the top module and the diagram files.

| File | Page | Page data | Shows |
| --- | --- | --- | --- |
| `diagrams/soc.drawio` | `soc` | `module=soc`, `level=system` | One block per instance, the top-level ports and the connections between them |
| `diagrams/core.drawio` | `datapath` | `module=core`, `level=register` | PC, ROM, pipeline registers, register file, bypass, ALU, writeback mux and the dmem port |

Each block's `rtl` data names what it binds: an instance name at system level,
module-local signal names, separated by spaces, at register level. Each edge
is glued to its two blocks and names its source and destination in `rtl`.
Omit notes list what is not drawn and why: `clk` and `rst_n` on the system
page, `stall` on the register page.

### Bundle names on system level edges

An edge between two instances names one port bundle at each end, written
`<instance>.<prefix>`. The bundle is every port of that instance whose name
starts with `<prefix>_`. For example, the edge from the core to the crossbar
has `rtl` = `u_core.dmem u_xbar.m`: the ports `dmem_valid`, `dmem_ready`,
`dmem_we`, `dmem_addr`, `dmem_wdata` and `dmem_rdata` of `u_core` connect to
`m_valid`, `m_ready`, `m_we`, `m_addr`, `m_wdata` and `m_rdata` of `u_xbar`.

An edge to or from a single port names the port itself: `btn_async u_sync.d`
connects the top-level input `btn_async` to port `d` of `u_sync`.

## Check the diagrams

```sh
circus check circus.toml
```

For the clean design, `check` reports no findings and exits 0. It lists the
edges `crossing` does not apply to: those of `core` start or end at a port, so
the page of `soc` compares their clocks, and `gpio_out` leaves the design.

```text
not applicable (4):
  diagrams/core.drawio#datapath e_btn_br e_dmem_wb e_idex_dmem: crossing: no register launches a value onto the edge and captures it within one cycle in this module or its children; a module port's clocks are compared on the parent's page
  diagrams/soc.drawio#soc e_gpio_out: crossing: no register launches a value onto the edge and captures it within one cycle in the design; what is outside the design top is not compared
0 findings on 2 pages
```

On a bug copy, `circus check build/bug-NAME/circus.toml` reports the findings
in the table above. It exits 1 for `missing-bypass`, `swapped-bundle` and
`no-sync`. `alu-op` and `reset-polarity` change values, not structure: `check`
reports 0 findings and exits 0, and the bug is found by tracing (below). For
`swapped-bundle`:

```text
diagrams/soc.drawio#soc e_xbar_gpio: unconnected: u_xbar.s1 does not connect to u_gpio.s: u_xbar.s1_addr is on ram_addr, u_gpio.s_addr on io_addr; ...
diagrams/soc.drawio#soc e_xbar_ram: unconnected: u_xbar.s0 does not connect to u_ram.s: u_xbar.s0_addr is on io_addr, u_ram.s_addr on ram_addr; ...
not checked (2):
  diagrams/soc.drawio#soc e_xbar_gpio: crossing: u_xbar.s1 does not connect to u_gpio.s, so there is no path to compare; see the unconnected finding on this edge
  diagrams/soc.drawio#soc e_xbar_ram: crossing: u_xbar.s0 does not connect to u_ram.s, so there is no path to compare; see the unconnected finding on this edge
not applicable (4):
  ...
2 findings on 2 pages
```

The four `missing-bypass` edges are likewise not checked for `crossing` and
`stage`: where the RTL has no path, those rules have nothing to compare.

## Trace a bug

```sh
./run.sh bug alu-op
circus view build/bug-alu-op/circus.toml --wave build/bug-alu-op/run.vcd --out view.html
```

Open `view.html`, step to cycle 10 (105 ns; the testbench's cycle 9), where
`gpio_out` shows `0x4` instead of `0x5`, and click that value. Step back through each input whose value is
wrong. The trace crosses `u_gpio`, `u_xbar` and the `dmem` bundle into the
core's datapath and ends at `alu_y`, on the `OP_SUB` line of `rtl/core.sv`.
The diagram shows the values of the selected step's time: at `alu_y` that is
94,999 ps, just before the edge that loaded the next register, and a note
above the diagram names the run cursor (cycle 10, 105,000 ps) with **Show run
cursor**. **◀** and **▶** in the trace panel's header move through the steps
taken; stepping back from an earlier step starts a new branch.

| Bug | First wrong `gpio_out` (view cycle) | Trace ends at | Steps |
| --- | --- | --- | --- |
| `alu-op` | `0x4` at cycle 10 (105 ns) | `alu_y`, combinational, the `OP_SUB:` line of `core.sv` | 13 |
| `reset-polarity` | `0x0` at cycle 8 (85 ns) | `idex_op`, loaded by the reset branch while `rst_n` was high (`core.sv` line 128) | 10 |

In `reset-polarity` the GPIO register never loads. Its trace step shows the
clock edge at which it held and the conditions there (`s_valid` low); step
back through `s_valid` to reach the ID/EX register.
