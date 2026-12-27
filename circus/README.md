# Circus (`circus`)

Native C++20 + Qt6 desktop application for drawing RTL block diagrams, checking them statically against SystemVerilog elaborated by `slang`, jumping to module definitions in your IDE, and inspecting Verilator VCD simulation values cycle-by-cycle right on the canvas.

---

## Quickstart

### Prerequisites

| Tool / Package | Required For | Notes |
| --- | --- | --- |
| C++20 compiler (`g++` or `clang++`) & `cmake` (≥ 3.20) | Building `circus_core` & `circus` | Tested with `g++` and `cmake` |
| `slang` (on `PATH`) | `Import from RTL`, `Check Mismatches`, `circus_core_tests`, `circus_ui_tests` | Invoked as `slang --quiet --ast-json ... --ast-json-source-info` |
| `verilator` 5+ (on `PATH`) | `Run Verilator`, `circus_core_tests` | Invoked with `--binary --trace --timing` |
| `qt6-base-dev` & `qt6-base-dev-tools` | Building the `circus` GUI executable | On Ubuntu/Debian: `sudo apt install -y qt6-base-dev qt6-base-dev-tools` |

> **Note:** `CMakeLists.txt` cleanly splits the pure C++20 engine (`circus_core`) from the GUI (`circus`). If Qt6 is not installed yet, CMake still builds `circus_core` and runs `circus_core_tests` without error.

### Build, Test, and Launch

From this folder (`circus/` inside the repository):

```bash
# Configure and build (builds circus_core, circus_core_tests, and circus if Qt6 is found)
cmake -S . -B build
cmake --build build -j$(nproc)

# Run the automated tests: circus_core_tests (uses real slang + verilator) and,
# when built with Qt6, circus_ui_tests (uses real slang, no display needed)
ctest --test-dir build --output-on-failure

# Launch the desktop app (when built with Qt6)
./build/circus                              # Start with an empty diagram
./build/circus path/to/design.circus.json   # Open an existing diagram
./build/circus path/to/project/             # Open a project folder (first *.circus.json + RTL files)
./build/circus design.circus.json --vcd trace.vcd --cycle 3 --screenshot cycle-3.png
```

For a screenshot without a display, set `QT_QPA_PLATFORM=offscreen`. Use a
`.png` destination. A missing or invalid input, unknown `--select` ID or
failed screenshot write returns a nonzero exit code and prints the error.
`--cycle` requires `--vcd` and a nonnegative index. The first cycle is zero.

---

## Codebase Map

The codebase has two layers:
1. **`src/core/` (`circus_core`)** — Pure C++20 with zero Qt dependencies. Handles JSON, RTL generation, `slang` AST parsing, mismatch checking, Verilator execution, VCD parsing, value formatting, and IDE launching.
2. **`src/ui/` (`circus_ui`) + `src/main.cpp` (`circus`)** — Qt6 Widgets + `QGraphicsView` canvas built on top of `circus_core`. The widgets are a library so `circus_ui_tests` can link them.

### File Directory

| File | Owns |
| --- | --- |
| [`CMakeLists.txt`](CMakeLists.txt) | Targets `circus_core`, `circus_core_tests`, and with Qt6 `circus_ui`, `circus` and `circus_ui_tests` (`QT_NO_KEYWORDS`, `CMAKE_AUTOMOC`). |
| [`src/main.cpp`](src/main.cpp) | App entry point: `QApplication`, `QSettings` identity, dark theme, `--help`/`--version`/path CLI args, `MainWindow`. |
| [`src/core/Types.hpp`](src/core/Types.hpp) | Shared domain structs: `Diagram`, `DiagramBlock`, `DiagramWire`, `InterfaceDef`, `EnumDef`, `RtlDesign`, `Finding`, `ValueFormat`, `SourceLocation`. |
| [`src/core/Json.hpp`](src/core/Json.hpp) / [`.cpp`](src/core/Json.cpp) | Dependency-free recursive-descent JSON parser and indented serializer (`JsonValue`). |
| [`src/core/DiagramIO.hpp`](src/core/DiagramIO.hpp) / [`.cpp`](src/core/DiagramIO.cpp) | `.circus.json` persistence (`saveDiagramToFile`, `loadDiagramFromFile`) and Kahn + barycenter left-to-right `autoLayoutDiagram`. |
| [`src/core/FsmGenerator.hpp`](src/core/FsmGenerator.hpp) / [`.cpp`](src/core/FsmGenerator.cpp) | Validates visual FSM graphs, synthesizes canonical 3-block latch-free SystemVerilog-2012, and syncs FSM ports/wires with the parent block diagram. |
| [`src/core/RtlGenerator.hpp`](src/core/RtlGenerator.hpp) / [`.cpp`](src/core/RtlGenerator.cpp) | Generates `<top>_pkg.sv`, `<iface>.sv`, submodule skeletons, `<top>.sv`, and `tb_<top>.sv` (`generateRtlFromDiagram`). |
| [`src/core/SlangFrontend.hpp`](src/core/SlangFrontend.hpp) / [`.cpp`](src/core/SlangFrontend.cpp) | Runs `slang` without a shell and translates its `--ast-json` dump into `RtlDesign` (`elaborateRtlWithSlang`). |
| [`src/core/DiagramFromRtl.cpp`](src/core/DiagramFromRtl.cpp) | Turns an elaborated `RtlDesign` into an auto-laid-out `Diagram` (`diagramFromRtl`). |
| [`src/core/MismatchChecker.hpp`](src/core/MismatchChecker.hpp) / [`.cpp`](src/core/MismatchChecker.cpp) | Compares `Diagram` vs. `RtlDesign` and returns deterministically sorted `Finding` errors and warnings (`checkDiagramAgainstRtl`). |
| [`src/core/VerilatorSim.hpp`](src/core/VerilatorSim.hpp) / [`.cpp`](src/core/VerilatorSim.cpp) | Compiles RTL + testbench with `verilator --binary --trace --timing`, executes the binary, and finds the newly written `.vcd` (`runVerilatorSimulation`). |
| [`src/core/VcdWaveform.hpp`](src/core/VcdWaveform.hpp) / [`.cpp`](src/core/VcdWaveform.cpp) | IEEE 1364 VCD reader, hierarchical/boundary-suffix signal lookup, bit-slice extraction, binary-search `valueAtTime`, and `extractClockCycles`. |
| [`src/core/ValueFormatter.hpp`](src/core/ValueFormatter.hpp) / [`.cpp`](src/core/ValueFormatter.cpp) | Formats arbitrary-width 4-state (`0/1/x/z`) bit strings as Enum, Hex, Binary, Unsigned Decimal, or Signed Decimal (`formatSignalValue`). |
| [`src/core/IdeLauncher.hpp`](src/core/IdeLauncher.hpp) / [`.cpp`](src/core/IdeLauncher.cpp) | Probes `PATH` for VS Code, Zed, Cursor, Sublime Text, or OS default, launches files at `file:line` (`openFileInIde`), and detects an editor that is already running on another display (`otherDisplayOfRunningEditor`). |
| [`src/core/TestbenchFinder.hpp`](src/core/TestbenchFinder.hpp) / [`.cpp`](src/core/TestbenchFinder.cpp) | Discovers top-level and module-level testbenches in a project directory so `Open Testbench` and `Run Verilator` work out of the box. |
| [`src/ui/Theme.hpp`](src/ui/Theme.hpp) / [`.cpp`](src/ui/Theme.cpp) | Dark and light Fusion `QPalette` themes, QSS widget stylesheet, UI scale factor, monospace font helper, and canvas `colors::` palette. |
| [`src/ui/SvgShapeLoader.hpp`](src/ui/SvgShapeLoader.hpp) / [`.cpp`](src/ui/SvgShapeLoader.cpp) | Built-in EDA block silhouettes (ALU, Mux, Control, RegFile, FlipFlop) and custom `.svg` path loader. |
| [`src/ui/DiagramItems.hpp`](src/ui/DiagramItems.hpp) / [`.cpp`](src/ui/DiagramItems.cpp) | Custom `QGraphicsItem`s: `BlockItem` (module cards, EDA shapes, input/output pins, grid snap) and `WireItem` (rounded orthogonal wires, grouped trunks, net tunnels, value pills). |
| [`src/ui/DiagramScene.hpp`](src/ui/DiagramScene.hpp) / [`.cpp`](src/ui/DiagramScene.cpp) | `QGraphicsScene` canvas model, dot grid, wire grouping & pinning, live simulation value binding, and red mismatch highlighting. |
| [`src/ui/DiagramView.hpp`](src/ui/DiagramView.hpp) / [`.cpp`](src/ui/DiagramView.cpp) | `QGraphicsView` viewport: wheel and touchpad scroll zoom around the cursor, drag panning (empty canvas, middle button or `Space`+drag), the pannable area around the diagram, and fit-to-view. |
| [`src/ui/FsmScene.hpp`](src/ui/FsmScene.hpp) / [`.cpp`](src/ui/FsmScene.cpp) | Interactive state-machine canvas: draggable state circles, curved rim-to-rim transitions, inline condition editing, and live active-state/transition highlighting during VCD playback. |
| [`src/ui/FsmEditorWidget.hpp`](src/ui/FsmEditorWidget.hpp) / [`.cpp`](src/ui/FsmEditorWidget.cpp) | Tabbed FSM editor view combining the State Diagram canvas, Outputs Matrix, canonical 3-Block HDL view, and live SystemVerilog preview. |
| [`src/ui/InspectorPanel.hpp`](src/ui/InspectorPanel.hpp) / [`.cpp`](src/ui/InspectorPanel.cpp) | Right-hand `QStackedWidget` property editor (Diagram, Module, Pin, Wire pages) + `EnumEditorDialog` and `InterfaceEditorDialog`. |
| [`src/ui/SimToolbar.hpp`](src/ui/SimToolbar.hpp) / [`.cpp`](src/ui/SimToolbar.cpp) | Bottom simulation bar: `Run Verilator`, `Load VCD...`, clock selector, `<`/`>` steppers, cycle slider/spinbox, and time readout. |
| [`src/ui/MainWindow.hpp`](src/ui/MainWindow.hpp) / [`.cpp`](src/ui/MainWindow.cpp) | Top-level `QMainWindow`: menus, toolbars, docks (`Inspector`, `Problems`, `Output Log`), background `QThread` runner, and workflow wiring. |
| [`tests/test_core.cpp`](tests/test_core.cpp) | End-to-end test suite covering all 6 core requirements (including real `slang` and `verilator` runs on `examples/pipe` and temp fixtures). |
| [`tests/test_ui.cpp`](tests/test_ui.cpp) | Canvas and toolbar tests (`circus_ui_tests`): the scene rectangle follows the diagram, every block can be reached at any zoom, scrolling zooms and never scrolls, dragging pans, and the editor picker is always visible. Runs on Qt's `offscreen` platform; pass `.circus.json` paths to test your own diagrams. |

### Where to Look When Modifying a Feature

| Want to change or add... | Look here |
| --- | --- |
| A new IDE (e.g., Neovim, CLion) | `detectInstalledIdes()` and `buildIdeCommand()` in [`src/core/IdeLauncher.cpp`](src/core/IdeLauncher.cpp) |
| How blocks, pins, wires, or value pills look | `BlockItem::paintModule`, `BlockItem::paintPin`, `WireItem::paint` in [`src/ui/DiagramItems.cpp`](src/ui/DiagramItems.cpp) and `colors::` in [`src/ui/Theme.hpp`](src/ui/Theme.hpp) |
| Widget dark colors, fonts, or button styles | `makePalette()` and `kStyleSheet` in [`src/ui/Theme.cpp`](src/ui/Theme.cpp) |
| A new simulator backend (e.g., Vivado `xsim`, Icarus `iverilog`) | Mirror [`src/core/VerilatorSim.cpp`](src/core/VerilatorSim.cpp) and hook it into `MainWindow::runVerilator()` in [`src/ui/MainWindow.cpp`](src/ui/MainWindow.cpp) |
| A new static diagram-vs-RTL check rule | `checkDiagramAgainstRtl()` in [`src/core/MismatchChecker.cpp`](src/core/MismatchChecker.cpp) |
| Generated SystemVerilog templates or testbench stimulus | `buildEnumPackageSv`, `buildInterfaceSv`, `buildSubmoduleSv`, `buildTopModuleSv`, `buildTestbenchSv` in [`src/core/RtlGenerator.cpp`](src/core/RtlGenerator.cpp) |
| How `slang` AST JSON is interpreted | `AstConverter` in [`src/core/SlangFrontend.cpp`](src/core/SlangFrontend.cpp) and `diagramFromRtl()` in [`src/core/DiagramFromRtl.cpp`](src/core/DiagramFromRtl.cpp) |
| Value display radices or 4-state formatting | `formatSignalValue()` in [`src/core/ValueFormatter.cpp`](src/core/ValueFormatter.cpp) |
| Inspector fields, enum editor, or interface editor | [`src/ui/InspectorPanel.cpp`](src/ui/InspectorPanel.cpp) |
| Keyboard shortcuts, menus, or background worker behavior | `createActions()`, `connectSignals()`, `runInBackground()` in [`src/ui/MainWindow.cpp`](src/ui/MainWindow.cpp) |

---

## Implemented Workflows

### 1. Generate RTL from Diagram
* **Entry:** `RTL > Generate RTL...` (`Ctrl+G`) or main toolbar **Generate RTL**.
* **How it works:** `MainWindow::generateRtl()` calls `generateRtlFromDiagram()` with `generateTestbench = true` and `overwriteExisting = false`.
* **Output:** Writes the enum package when needed, interfaces, submodules, the structural top and `tb_<topModule>.sv`. The generated testbench releases reset on the falling edge after two rising edges, applies 40 cycles of stimulus and dumps `<topModule>.vcd`. Generate RTL checks for conflicting output names before writing and preserves existing files and symbolic links. The editor updates its source list and links modules to their declaration lines.

### 2. Import Diagram from RTL
* **Entry:** `RTL > Import from RTL Files...` (`Ctrl+I`) or `RTL > Import from RTL Folder...` (skips `build/`, `obj_dir/`, hidden directories, etc., and places `*_pkg.sv` files first).
* **How it works:** Runs `elaborateRtlWithSlang()` + `diagramFromRtl()` on a background `QThread` so the GUI stays responsive.
* **Output:** Extracts enums and interfaces, hides the first recognized single-bit clock input and reset input, and keeps secondary clocks and resets visible. The importer links module blocks to their declarations, converts inter-module nets and interfaces into wires, and arranges everything left to right with `autoLayoutDiagram()`.

### 3. Verilator Cycle-by-Cycle Playback
* **Entry:** `Simulation > Run Verilator` (`Ctrl+R`), bottom toolbar **Run Verilator**, or **Load VCD...** (`Ctrl+L`) for an existing `.vcd`.
* **How it works:** `MainWindow::runVerilator()` locates `tb_<topModule>` in the design's RTL sources, builds and runs it via `runVerilatorSimulation()` in `<projectDir>/build/circus-sim` on a background thread, and loads the resulting `.vcd` into `VcdWaveform`.
* **Playback:** Choose a clock to step through its rising edges with the slider, spinbox or **Alt+Left** and **Alt+Right**. With no rising edges, the timeline uses every timestamp, including initial values at time zero. When several values arrive at the same time, playback and edge detection use the final value. Nested diagrams and FSM tabs read from the active instance scope.
* If simulation stops after a final `#` or before a value's signal identifier, Circus keeps the completed samples. A malformed timestamp or scalar change in the middle of a dump still reports an error.

### 4. Open HDL in VS Code / Zed (and Other IDEs)
* **Entry:** Double-click any inline `always_comb`/`always_ff` block or pin on the canvas, right-click any block → **Open HDL in IDE**, click **Open HDL in \<IDE\>** in the Inspector, use the toolbar **HDL** button, or double-click a finding in the **Problems** dock.
* **How it works:** `MainWindow::populateIdes()` calls `detectInstalledIdes()` to find `code`, `zed`, `cursor`, and `subl` on `PATH` (always appending `System Default`) and persists the toolbar dropdown choice via `QSettings`. If a module block has no cached `SourceLocation`, `MainWindow::openBlockSource()` searches `rtlFiles_` for `module <name>`. `openFileInIde()` spawns a detached background process (`code --goto file:line`, `zed file:line`, etc.).
* **Another display:** VS Code and Zed run one instance per user. If that instance is on another display (a VNC or remote desktop session), it opens the file there and nothing appears on your screen. `MainWindow::openLocation()` asks `otherDisplayOfRunningEditor()` first and says so instead of reporting "Opened". Quit the editor on the other display, or pick another editor in the toolbar.

### 5. Mismatch Checking
* **Entry:** `RTL > Check Mismatches` (`F5`) or main toolbar **Check Mismatches**.
* **How it works:** `MainWindow::checkMismatches()` runs `elaborateRtlWithSlang()` and `checkDiagramAgainstRtl()` in the background. If `slang` fails to elaborate, the Problems dock reports **Check not run** (never passed).
* **Findings:**
  * **Errors** (things the diagram claims that RTL contradicts): `missing-top`, `missing-instance`, `module-type-mismatch`, `missing-top-port`, `port-dir-mismatch`, `missing-connection`, `interface-mismatch`, `width-mismatch`, `invalid-wire`.
  * **Warnings** (RTL elements omitted from the diagram): `extra-instance`, `extra-top-port`, `extra-connection`.
  * Clicking a row in **Problems** selects and centers the offending block/wire (outlined in red on the canvas); double-clicking opens the corresponding RTL file and line in your IDE.

### 6. Enum & Hex/Bin/Dec Formatting
* **Entry:** Select any wire or pin and change its **Display** dropdown in the **Inspector** (or edit/create enums on the Diagram or Wire Inspector page).
* **How it works:** `DiagramScene::refreshLiveValues()` resolves each wire (including individual `member=value` fields on `WireKind::Interface` bundles) or pin and calls `formatSignalValue()`.
* **Supported formats:** `Auto (Enum)` (shows enumerator names like `ADD`/`SUB` if an `EnumDef` from the diagram or `slang` matches, else 1-bit `0`/`1`/`X`/`Z` or Hex), `Enum` (marks unmapped values as `? (0x...)`), `Hex`, `Binary`, `Unsigned Decimal` (exact arbitrary-width arithmetic for >64-bit buses), and `Signed Decimal` (two's complement). Unknown (`x`) and high-impedance (`z`) bits are preserved visibly in amber.

### 7. Recursive / Nested Module Drill-Down
* **Entry:** Double-click any submodule block on the canvas (or select it and press `Enter`), right-click → **Open Subdiagram**, or click **Open Subdiagram** in the Inspector.
* **Resolution & generation:** `resolveChildDiagramPath()` checks an explicit `childDiagram` link first, then sibling `<moduleName>.circus.json` (e.g., `core_tile.circus.json` → `datapath.circus.json`) and `<instanceName>.circus.json`. If no subdiagram exists yet, a popup lets you **Generate from RTL** (using `slang` + `diagramFromRtl`), **Open Existing...**, **Create Blank** (pre-seeded with parent-connected pins), or **Open HDL in \<IDE\>**.
* **Breadcrumbs & scoped VCD playback:** While drilled in, a breadcrumb bar above the canvas shows the hierarchy path and active VCD scope (e.g., `core_tile › core (datapath)`). Press `Alt+Up` or click any breadcrumb segment to return up. Loaded VCD waveforms stay active and automatically scope signal lookups via `VcdWaveform::findSignalIndexInScope()` to the drilled-in instance path.

### 8. Visual FSM Editor & Live State Replay
* **Entry:** Click **FSM** in the toolbar to place a new FSM block, or double-click any existing FSM block (such as `u_fsm` in `examples/pwm-controller/pwm_top.circus.json`) to open it in a tab.
* **Editing & codegen:** Add states, drag from a state's outer rim to draw transitions, edit guard conditions inline, configure Moore/Mealy outputs in the **Outputs Matrix**, inspect the canonical **3-Block HDL** layout, and generate latch-free SystemVerilog-2012 via `FsmGenerator`.
* **Live replay** highlights the current state in the selected instance. The VCD must contain the FSM instance name, including for a standalone testbench. A missing instance or unknown value clears the highlight. Circus highlights an edge only when the state changes and a single transition connects the two sampled states.
* **Transition outputs** can each have their own condition in the Inspector. When a transition refers to a missing state, use **Remove broken transition** in the SystemVerilog preview to remove the edge without deleting the surviving state. The tooltip identifies the endpoints. Undo restores the edge.

### 9. Wire groups and custom shapes
* Select a group in the Inspector to see each member's waveform signal, bit range, sample time and any mismatch. Pin a member to show it separately. Undo and Redo cover both pinning and unpinning.
* Custom SVG shapes support rectangles, circles, ellipses, polygons, polylines and paths. Use absolute or relative `M`, `L`, `H`, `V`, `C`, `Q` and `Z` path commands. Flatten transforms and convert arcs to curves before importing.
