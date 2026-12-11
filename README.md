<img src="assets/icon.svg" width="64" height="64" alt="">

# Circus

Circus shows an RTL design as functional block diagrams and plays a testbench
run on them. When a wrong value appears at an output, you follow it backwards:
across the system diagram to the module that produced it, through that module's
register level diagram, and down to the combinational block, register load or
reset condition in the RTL source that went wrong.

Circus also reports where your diagrams and your RTL disagree, and can start
RTL from a diagram or a diagram from RTL.

**Status:** early. The four commands and the view work on the two examples
in `examples/`; [docs/foundation.md](docs/foundation.md) lists what is not
implemented.

## Two levels

- **System level:** modules, interfaces and the connections between them.
  Circus checks that every drawn connection exists in the RTL and every RTL
  connection is drawn, and shows values moving across interfaces.
- **Register level:** registers and combinational blocks, matched 1:1 with the
  RTL. Circus checks that every drawn wire is a real path within one clock
  cycle, that each block sits in its pipeline stage, and shows which paths are
  active each cycle.

A system block drills down into the diagrams of the module it instantiates.

## How it works

You draw diagrams in [draw.io](https://www.drawio.com) with the Circus shape
library (`library/circus-shapes.xml`) and keep the `.drawio` files beside the
RTL. Circus elaborates the RTL with slang and binds each block and wire to it.
It never changes either side to make them agree: a difference is a finding.

```sh
circus draft    circus.toml --module core --level register --out diagrams/core.drawio  # diagram from RTL
circus scaffold circus.toml --diagram soc --out rtl/                                    # RTL and testbench from a diagram
circus check    circus.toml                                                             # diagrams versus RTL
circus view     circus.toml --wave run.vcd --out view.html                              # play and trace a run
```

`view.html` opens from disk with no network. It plays the waveform (VCD, FST
or GHW) on the diagrams; click any value to trace it back to its cause. Open
another waveform from the page without rebuilding it.

## Build

You need Rust with the `wasm32-unknown-unknown` target, `wasm-bindgen-cli`
0.2.100, Node.js and [slang](https://github.com/MikePopoloski/slang) on
`PATH`.

```sh
scripts/build-view.sh                 # the page template and the WebAssembly engine, into viewer/dist/
cargo build --release -p circus-cli   # target/release/circus
```

## Try it

```sh
cd examples/minisoc
./run.sh bug alu-op                   # needs Icarus Verilog 12
../../target/release/circus check circus.toml
../../target/release/circus view build/bug-alu-op/circus.toml --wave build/bug-alu-op/run.vcd --out view.html
```

`check` reports no findings on the clean example. [examples/minisoc](examples/minisoc/README.md)
lists each seeded bug, its findings and where its trace ends;
[examples/spectrum-soc](examples/spectrum-soc/README.md) does the same for a
pipelined core with a second clock domain (needs Verilator 5.020 or newer).
[screenshots/](screenshots/README.md) shows the view on both.

## Test

```sh
cargo test --workspace     # runs both examples end to end: needs slang, Icarus Verilog and Verilator
scripts/test-view.sh       # the view page in headless Chrome: needs Playwright for Python (set PYTHON)
python3 scripts/diagram-lint.py examples/*/diagrams/*.drawio   # layout of the example pages
```

`diagram-lint.py` reports overlapping blocks, wires through blocks, wires of
different signals on one line, blocks closer than 60 units vertically or 84
horizontally, wires with no room for a value tag, and fonts below 12. It
exits 1 on any of them and works on drafts too. It reads geometry only;
`circus check` does not run it.

## Documentation

| Topic | Document |
| --- | --- |
| Objectives, architecture, commands and plan | [docs/foundation.md](docs/foundation.md) |
| Related tools and research | [docs/research.md](docs/research.md) |
