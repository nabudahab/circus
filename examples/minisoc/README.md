# minisoc: a small pipelined SoC with diagrams and seeded bugs

minisoc is a small SystemVerilog design with a testbench, two draw.io diagrams
that match its RTL, and five patches that each add one bug. Use it to try
Circus on a design small enough to check by hand.

**Status:** the RTL, testbench, diagrams and patches are complete. Circus
itself is not implemented yet; the `circus` commands below are the planned
interface from [docs/foundation.md](../../docs/foundation.md).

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
```

Each entry is a value of `gpio_out` and the clock cycle at which it first
appears. `run.sh` writes the waveform to `run.vcd` and exits 0 on `PASS`,
1 on `FAIL`.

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
| `no-sync` | The core reads `btn_async` directly | `0008@7 0005@9 0015@13 0095@17 0085@43` | Yes: `soc.drawio` edges `e_btn_sync`, `e_sync_core` |

Every bug prints `FAIL`. In `no-sync` the last write comes two cycles early:
the button reaches the core without the two synchronizer flops.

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

## View the run (planned)

```sh
./run.sh
circus check circus.toml
circus view circus.toml --wave run.vcd --out view.html
```

`circus check` reports no findings for the clean design. `view.html` opens
from disk and plays `run.vcd` on both diagrams.
