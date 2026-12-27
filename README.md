<img src="assets/icon.svg" width="64" height="64" alt="Circus icon">

# Circus

Circus is a desktop application for designing, checking, and debugging
SystemVerilog RTL as interactive functional block diagrams.

![Circus live demo: cycle-by-cycle PWM debugging, visual FSM state replay with SystemVerilog-2012 codegen, 3-Block HDL view, and an RV32I core datapath](assets/circus-demo.gif)

## Features

- **Visual FSM generator & live state replay:** Draw states and drag-connect
  transitions directly on the canvas, edit conditions inline, inspect the
  canonical **3-Block HDL** view, generate latch-free SystemVerilog-2012, and
  replay the active state and any unambiguous state changes during simulation.
- **Diagram → SystemVerilog:** Draw modules, pins, interfaces, and enums, then
  generate clean SystemVerilog (`<top>_pkg.sv`, `interface` files with modports,
  module skeletons, top-level wiring, and a Verilator-ready testbench).
- **SystemVerilog → Diagram:** Import existing RTL via `slang` to automatically
  extract modules, `always_comb` / `always_ff` blocks, interfaces, enums, bit
  widths, and exact source line locations.
- **Cycle-by-cycle simulation replay:** Run Verilator (or load any `.vcd`
  waveform) and scrub clock cycle by clock cycle with live values rendered on
  wires and pins — including lit/dimmed 1-bit signals and packed bit-slice
  extraction (`sig[hi:lo]`).
- **Rich value decoding:** View any arbitrary-width wire as **Enum** names
  (e.g. `ALU_ADD`, `ALU_SUB`), **Hex**, **Binary**, **Unsigned Decimal**, or
  **Signed Decimal** (including 4-state `x`/`z`).
- **Grouped connections & pinning:** Parallel signals between the same two
  blocks collapse into one wire by default. Inspect or expand the group, or pin
  individual signals to the canvas. Undo and Redo also cover pinning and unpinning.
- **Mismatch checking:** Compare your diagram against elaborated RTL to surface
  missing/extra instances, connections, interfaces, and width mismatches.
- **Nested module drill-down:** Double-click any submodule block to open its
  subdiagram (auto-discovering sibling `<module>.circus.json` files or offering
  to generate one from RTL), navigate with breadcrumbs (`Alt+Up`), and inspect
  live VCD values scoped to that exact instance.
- **Open HDL in your IDE:** Jump straight to any module's SystemVerilog line in
  **VS Code**, **Zed**, **Cursor**, **Sublime Text**, or your system default
  editor from the toolbar, context menu, Inspector, or by double-clicking an
  inline `always_comb`/`always_ff` block.

## Download

On x86-64 Linux (Ubuntu 22.04 or newer), download the AppImage from the
[latest release](https://github.com/nabudahab/circus/releases/latest). It
includes Qt, so there is nothing to build:

```sh
chmod +x Circus-0.5.0-x86_64.AppImage
./Circus-0.5.0-x86_64.AppImage
```

If it says it cannot mount, add `--appimage-extract-and-run`. Simulating also
needs Verilator 5 or newer, `g++` and `make`. Importing and checking RTL need
slang. [Install on Ubuntu 24.04](#install-on-ubuntu-2404) covers all of them.

## Prerequisites & Supported Platforms

Circus targets **Linux** (tested on Ubuntu/Debian and WSL2; native Windows is
not currently supported because the `slang` subprocess runner uses POSIX APIs).

- C++20 compiler (`g++` 12+ or `clang++`) and CMake 3.20+
- Qt 6 Widgets (`sudo apt install -y qt6-base-dev qt6-base-dev-tools` on Ubuntu/Debian)
- [slang](https://github.com/MikePopoloski/slang/releases) on `PATH` (SystemVerilog elaboration — prebuilt Linux binaries are available on the releases page)
- [Verilator](https://verilator.org) 5+ on `PATH` (simulation & VCD generation)

### Install on Ubuntu 24.04

```sh
sudo apt update
sudo apt install -y git curl g++ cmake make qt6-base-dev qt6-base-dev-tools verilator
curl -L https://github.com/MikePopoloski/slang/releases/download/v12.2/slang-linux-x86_64.tar.gz | sudo tar -xz -C /usr/local/bin slang
```

The slang download is for x86-64 machines. Check that both tools are found:

```sh
slang --version      # slang version 12.2.0+...
verilator --version  # Verilator 5.020 ...
```

## Build, Test, and Run

```sh
git clone https://github.com/nabudahab/circus
cd circus
cmake -S circus -B circus/build
cmake --build circus/build -j$(nproc)
ctest --test-dir circus/build --output-on-failure
```

`cmake` should print `Qt6 6.4.2 found -> building circus desktop app` (your Qt
version may differ). The tests take up to a minute and need no display. They end
with `100% tests passed, 0 tests failed out of 2`.

Launch the desktop app with the starter PWM controller example (4 blocks + visual FSM + deliberate clock-divider logic bug):

```sh
./circus/build/circus examples/pwm-controller/pwm_top.circus.json
```

Then press **`Ctrl+R`** to simulate with Verilator. In about 10 seconds the bar
at the bottom reads `Cycle 0 / 58` and the wires show live values. Step through
cycles with **`Alt+Right`** and **`Alt+Left`**, or double-click `u_fsm` to open
the visual FSM editor. The [example's README](examples/pwm-controller/README.md)
walks through finding the bug.

### If something is missing

| What you see | Cause |
| --- | --- |
| `cmake` prints `Qt6 was not found`, and there is no `circus/build/circus` | The Qt 6 packages are not installed. Install them, then run both `cmake` commands again. |
| `Ctrl+R` ends with `Simulation failed`, and the Output Log says `cannot execute program: verilator` (scroll the log left to see it) | Verilator is not on `PATH`. |
| Check Mismatches or Import says `could not run 'slang'. Is slang installed and on PATH?` | slang is not on `PATH`. Simulation still works without it. |
| `circus_core_tests` fails | It runs both slang and Verilator; check both. |
| `circus_ui_tests` fails at `generateSubdiagramFromRtl` | It runs slang; check that it is on `PATH`. |

## Examples

| Example | What it shows |
| --- | --- |
| [`examples/pwm-controller`](examples/pwm-controller/README.md) | 2-minute debugging walkthrough: 4-block PWM controller, visual FSM + live state replay, and an intentional period-divider logic bug |
| [`examples/prism-singlecycle`](examples/prism-singlecycle/README.md) | Full RV32I + Zicsr + Zifencei single-cycle processor core with nested module drill-down (`core_tile` → `datapath`) |
| [`examples/pipe`](examples/pipe/README.md) | Minimal 3-stage `interface`-connected streaming pipeline (`producer` → `filter` → `consumer`) used by `circus_core_tests` |

## Screenshots

![Live PWM controller block diagram showing 0 RTL mismatches and the broken period divider at cycle 19](assets/pwm-block-live.png)

![Visual FSM editor highlighting the active state and transition beside generated SystemVerilog-2012](assets/pwm-fsm-live.png)

See [circus/README.md](circus/README.md) for the complete architecture
map, keyboard/mouse controls, and feature walkthrough.

## License

Licensed under the [Apache License, Version 2.0](LICENSE).
