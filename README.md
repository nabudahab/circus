<img src="assets/icon.svg" width="64" height="64" alt="">

# Circus

Circus shows an RTL design as functional block diagrams and plays a testbench
run on them. When a wrong value appears at an output, you follow it backwards:
across the system diagram to the module that produced it, through that module's
register level diagram, and down to the combinational block, register load or
reset condition in the RTL source that went wrong.

Circus also reports where your diagrams and your RTL disagree, and can start
RTL from a diagram or a diagram from RTL.

**Status:** early. The five commands and the view work on the three examples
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

You draw diagrams in [draw.io](https://www.drawio.com), either as plain boxes
whose text says what they are (`module filter`, `interface stream`) or with the
Circus shape library (`library/circus-shapes.xml`), and keep the `.drawio` files beside the
RTL. Circus elaborates the RTL with slang and binds each block and wire to it.
It never changes either side to make them agree: a difference is a finding.

```sh
circus draft    circus.toml --module core --level register --out diagrams/core.drawio  # a new diagram from the RTL
circus scaffold circus.toml --diagram soc --out new_rtl/                                # new RTL files and a testbench template from a system diagram
circus check    circus.toml                                                             # diagrams versus RTL
circus run      circus.toml --open                                                      # simulate with Verilator and open the run
circus view     circus.toml --wave run.vcd --out view.html                              # play and trace a run
```

Every command takes the manifest `circus.toml` first and reads paths in it
relative to the manifest's directory. A page is named by its page name or as
`FILE#PAGE`, with `FILE` relative to the manifest
(`diagrams/core.drawio#datapath`). `circus check` exits 0 with no findings,
1 with at least one finding and 2 on an input error; `circus run` exits 1 when
the testbench ends with an error; the other commands exit 0 or 2. `circus --version` prints the version and `circus COMMAND --help` the
options.

The desktop app (`app/`, [app/README.md](app/README.md)) draws a system page
as boxes and wires: click a wire to name it and set its width, or make it carry
an interface, which you edit as a drawing or as its SystemVerilog `interface`.
Its buttons run `scaffold`, `check` and `run`, and Run opens the run in a
window.

`view.html` opens from disk with no network. It plays the waveform (VCD, FST
or GHW) on the diagrams; click any value to trace it back to its cause. Open
another waveform from the page without rebuilding it.

## Prerequisites

The versions are the ones Circus is tested with.

| Tool | Version | Needed for |
| --- | --- | --- |
| Rust, with the `wasm32-unknown-unknown` target (`rustup target add wasm32-unknown-unknown`) | 1.93 | building |
| `wasm-bindgen-cli` (`cargo install wasm-bindgen-cli --version 0.2.100`) | exactly 0.2.100 | building the view |
| Node.js | 22 | building the view |
| [slang](https://github.com/MikePopoloski/slang) | 12.2 | `draft`, `scaffold`, `check`, `view` (elaborates the RTL) |
| [Icarus Verilog](https://steveicarus.github.io/iverilog/) | 12.0 | the minisoc example |
| [Verilator](https://verilator.org), with GNU Make and a C++ compiler (g++ 13) | 5.020 or newer | `run`, the spectrum-soc example |
| Git and GNU patch | 2.43, 2.7 | applying the examples' bug patches (`run.sh` uses `git apply`, the tests `patch`) |
| Python 3 with [Playwright for Python](https://playwright.dev/python/), and Google Chrome or Playwright's Chromium (`python3 -m playwright install chromium`) | 3.13, Playwright 1.66 | `scripts/test-view.sh` and the screenshots |

`slang` must be on `PATH`.

## Build

From the repository root:

```sh
scripts/build-view.sh                 # the page template and the WebAssembly engine, into viewer/dist/
cargo build --release -p circus-cli   # target/release/circus
export PATH="$PWD/target/release:$PATH"
```

`circus view` reads `viewer/dist/` from the repository it was built in; set
`CIRCUS_VIEW_DIST` to use another copy.

## Try it

From the repository root, after the build:

```sh
cd examples/minisoc
./run.sh bug alu-op                   # prints FAIL and exits 1; the waveform is written
circus check circus.toml              # 0 findings: alu-op is a value bug
circus view build/bug-alu-op/circus.toml --wave build/bug-alu-op/run.vcd --out view.html
```

Open `view.html` in a browser. `check` reports no findings on the clean
example. [examples/minisoc](examples/minisoc/README.md) lists each seeded bug,
its findings and where its trace ends;
[examples/spectrum-soc](examples/spectrum-soc/README.md) does the same for a
pipelined core with a second clock domain.
[screenshots/](screenshots/README.md) shows the view on both.

To start a design from plain boxes and arrows, follow
[docs/text-pages.md](docs/text-pages.md). To draw a diagram of existing RTL, follow [docs/authoring.md](docs/authoring.md). To
start a new design from a system diagram, follow
[docs/scaffold.md](docs/scaffold.md).

## Test

From the repository root:

```sh
cargo fmt --check          # formatting (rustfmt.toml)
cargo clippy --workspace --all-targets
cargo test --workspace     # runs both examples end to end: needs slang, Icarus Verilog, Verilator and patch
scripts/build-view.sh
scripts/test-view.sh       # the view page in headless Chrome: needs Playwright for Python (set PYTHON)
python3 scripts/diagram-lint.py examples/*/diagrams/*.drawio   # layout of the example pages
```

`cargo test` also fails when a JSON Schema under `schemas/` no longer matches
the contract types (`docs/contracts.md` says how to rewrite them).
`scripts/test-view.sh` uses Google Chrome; with `CIRCUS_BROWSER_CHANNEL=`
(empty) it uses Playwright's Chromium.

`diagram-lint.py` reports overlapping blocks, wires through blocks, wires of
different signals on one line, blocks closer than 60 units vertically or 40
horizontally, signals with no room for a value tag, and fonts below 12. It
exits 1 on any of them and works on drafts too. It reads geometry only;
`circus check` does not run it.

## Documentation

| Topic | Document |
| --- | --- |
| Draw, generate and run a design in the desktop app | [app/README.md](app/README.md) |
| Draw a design with text only, generate it and run it | [docs/text-pages.md](docs/text-pages.md) |
| Draw a diagram and check it | [docs/authoring.md](docs/authoring.md) |
| Start a design from a system diagram | [docs/scaffold.md](docs/scaffold.md) |
| Objectives, architecture, commands and plan | [docs/foundation.md](docs/foundation.md) |
| Internal contracts and their JSON Schemas | [docs/contracts.md](docs/contracts.md), `schemas/` |
| Related tools and research | [docs/research.md](docs/research.md) |
