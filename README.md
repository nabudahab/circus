<img src="assets/icon.svg" width="64" height="64" alt="">

# Circus

Circus is a native **C++20 + Qt6** desktop application for designing, checking,
and debugging SystemVerilog RTL as interactive functional block diagrams.

- **Diagram → SystemVerilog:** Draw modules, pins, interfaces, and enums, then
  generate clean SystemVerilog (`<top>_pkg.sv`, `interface` files with modports,
  module skeletons, top-level wiring, and a Verilator-ready testbench).
- **SystemVerilog → Diagram:** Import existing RTL via `slang` to automatically
  extract modules, `always_comb` / `always_ff` blocks, interfaces, enums, bit
  widths, and exact source line locations.
- **Cycle-by-cycle simulation replay:** Run Verilator (or load any `.vcd`
  waveform) and scrub clock cycle by clock cycle with live values rendered on
  wires and pins.
- **Rich value decoding:** View any arbitrary-width wire as **Enum** names
  (e.g. `ALU_ADD`, `ALU_SUB`), **Hex**, **Binary**, **Unsigned Decimal**, or
  **Signed Decimal** (including 4-state `x`/`z`).
- **Grouped connections & pinning:** Parallel signals between the same two
  blocks collapse into one clean wire by default; click to inspect/expand or pin
  individual signals externally onto the canvas.
- **Mismatch checking:** Compare your diagram against elaborated RTL to surface
  missing/extra instances, connections, interfaces, and width mismatches.
- **Open HDL in your IDE:** Double-click any module (or `always_comb`/`always_ff`
  block) to jump straight to its SystemVerilog line in **VS Code**, **Zed**,
  **Cursor**, **Sublime Text**, or your system default editor.

## Prerequisites

- C++20 compiler (`g++` 12+ or `clang++`) and CMake 3.20+
- Qt 6 Widgets (`sudo apt install -y qt6-base-dev qt6-base-dev-tools` on Ubuntu/Debian)
- [slang](https://github.com/MikePopoloski/slang) on `PATH` (SystemVerilog elaboration)
- [Verilator](https://verilator.org) 5+ on `PATH` (simulation & VCD generation)

## Build, Test, and Run

From the repository root:

```sh
cmake -S circus-qt -B circus-qt/build
cmake --build circus-qt/build -j$(nproc)
ctest --test-dir circus-qt/build --output-on-failure
```

Launch the desktop app:

```sh
./circus-qt/build/circus-qt
# Or open an existing diagram + waveform directly:
./circus-qt/build/circus-qt examples/prism-singlecycle/datapath.circus.json \
  --vcd examples/prism-singlecycle/core_tile.vcd --cycle 6
```

See [circus-qt/README.md](circus-qt/README.md) for the complete architecture
map, keyboard/mouse controls, and feature walkthrough.
