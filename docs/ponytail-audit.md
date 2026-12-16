# Ponytail Audit — Circus Repository

**Scope:** Whole repository (`circus-qt/` — 17,736 lines across 42 files — plus top-level docs and `examples/`).  
**Baseline commit:** `5c30937` (`main`).  
**Note:** One-shot audit report; no application code was modified.

---

## Executive Summary

The C++20 + Qt6 rewrite (`circus-qt/`) is clean, fast to build (~27 MB build directory), and passes both test suites (`circus_core_tests` and `circus_ui_tests`) with zero compiler warnings.

### Resolution Status
- **P0 (#1–#4) & P1 (#5–#6):** Resolved in `1da36bc` (blindly reviewed and verified).
- **P2 (#7–#8) & P3 (#9–#11):** Resolved in `1da36bc` (`SvgShapeLoader`) and `df2a132` (`VcdWaveform`, `SlangFrontend`, `BlockItem` port caching).
- **P4 (#12–#15):** Resolved in `e91b420` (added tests for all `MismatchChecker` rules, RTL path safety, Verilator cancel/missing-binary, VCD aliases/72-bit/out-of-order, `SvgShapeLoader`, and Net Tunnels/grouping/pinning).
- **P5 (Docs & Legacy Cleanup):** Resolved in this commit (`AGENTS.md` updated for C++20 + Qt6; stale Rust/Tauri/draw.io docs and `.drawio`/`circus.toml` files removed). Splitting the 4 large UI files (`MainWindow.cpp`, `DiagramScene.cpp`, `InspectorPanel.cpp`, `DiagramItems.cpp`) is deferred to a dedicated refactor PR.

---

## Ranked Findings

### P0 — Bugs & Crashes

#### 1. Heap allocation after `fork()` in a multithreaded process (deadlock risk)
- **Where:** `circus-qt/src/core/VerilatorSim.cpp:126-130`
- **What's wrong:** Inside `runProcess()`, after `fork()` (`pid == 0`), the child constructs `std::vector<char*> args` and calls `push_back()`. Because `runVerilatorSimulation()` runs on a `QThread` while the Qt GUI thread is allocating memory concurrently, another thread can hold the glibc `malloc` lock when `fork()` runs — leaving the child permanently deadlocked on `malloc`.
- **Fix:** Build `args` *before* `fork()` (the same way `SlangFrontend.cpp:259` and `IdeLauncher.cpp:394` already do).

#### 2. Infinite simulation hangs app shutdown
- **Where:** `circus-qt/src/core/VerilatorSim.cpp:146-162`, `circus-qt/src/ui/MainWindow.cpp:112-114`, `circus-qt/src/ui/MainWindow.cpp:1770-1778`
- **What's wrong:** `runProcess()` has no timeout and no way to kill the child process. If a user's testbench has a clock loop without `$finish`, `runVerilatorSimulation()` blocks forever. Closing the window then calls `worker_->wait()` in `closeEvent()` and `~MainWindow()`, freezing the GUI until `kill -9`.
- **Fix:** Store the active child PID (or use `QProcess`), add a "Stop Simulation" button / timeout, and send `SIGTERM` → `SIGKILL` on cancel or shutdown.

#### 3. Missing `EINTR` retry on `waitpid()` in `SlangFrontend.cpp`
- **Where:** `circus-qt/src/core/SlangFrontend.cpp:278`
- **What's wrong:** `if (::waitpid(pid, &status, 0) < 0) return outcome;` exits immediately if a signal interrupts `waitpid`, returning a false failure and leaving a zombie `slang` process (unlike `VerilatorSim.cpp:157` and `IdeLauncher.cpp:464`, which properly loop on `errno == EINTR`).
- **Fix:** Wrap `waitpid()` in `while (::waitpid(pid, &status, 0) < 0) { if (errno != EINTR) return outcome; }`.

#### 4. Locale-dependent float parsing breaks custom SVGs on non-English systems
- **Where:** `circus-qt/src/ui/SvgShapeLoader.cpp:66`
- **What's wrong:** `PathCursor::readNumber()` uses `std::strtod()`, which depends on the process C locale (`LC_NUMERIC`). On European/non-English desktops where Qt sets `,` as the decimal separator, `strtod("12.5")` stops at `.` and corrupts every custom `.svg` block shape. (`Json.cpp:425` already avoided this bug using `std::locale::classic()`.)
- **Fix:** Parse numbers with `std::from_chars` (C++17, locale-independent, zero allocations) or `QString::toDouble()`.

---

### P1 — Security Holes

#### 5. Path traversal when generating RTL files from untrusted `.circus.json`
- **Where:** `circus-qt/src/core/RtlGenerator.cpp:925-965`
- **What's wrong:** Output filenames are built directly from diagram strings (`outDir / (diagram.topModule + ".sv")`, `outDir / (iface.name + ".sv")`, `outDir / (modName + ".sv")`) without stripping path separators or `..`. Opening an untrusted `.circus.json` with `"moduleName": "../../evil"` writes files outside `outputDir` (and overwrites arbitrary files if overwrite is enabled).
- **Fix:** Pass every filename stem through `sanitizeIdent()` (or reject any name containing `/`, `\`, or `..`) and verify `fs::weakly_canonical(path)` stays inside `outDir`.

#### 6. Windows `cmd.exe` command injection in `VerilatorSim.cpp`
- **Where:** `circus-qt/src/core/VerilatorSim.cpp:66-75`
- **What's wrong:** On Windows, `runProcess()` executes through `_popen()` (which invokes `cmd.exe /c`). `quoteWindowsArg()` escapes `"` and `\` for MSVC `argv` rules, but does **not** escape `cmd.exe` metacharacters (`%VAR%`, `&`, `|`, `^`, `!`). A path or testbench name containing `&` or `%` can execute arbitrary shell commands.
- **Fix:** Use `CreateProcessW` directly with no shell, or reject shell metacharacters before launching.

---

### P2 — What Breaks Under Real Load

#### 7. VCD loader OOMs on real-world multi-hundred-MB waveforms
- **Where:** `circus-qt/src/core/VcdWaveform.cpp:152-154`, `232-248`
- **What's wrong:** `loadFromFile()` reads the entire VCD into a `std::ostringstream`, copies it a second time into `std::string text` (2× file size in RAM before parsing starts), and then stores every value change as a separate heap-allocated `std::string` duplicated across every signal alias. A realistic 500 MB Verilator VCD can consume 3–5 GB of RAM and stall the UI.
- **Fix:** Stream the file in chunks (or `mmap` read-only), store one value-change history per VCD `idCode` instead of duplicating per alias, and pack 4-state bits or intern common values.

#### 8. Unbounded `slang --ast-json` DOM load in RAM
- **Where:** `circus-qt/src/core/SlangFrontend.cpp:236-243`, `circus-qt/src/core/Json.cpp`
- **What's wrong:** Large SoCs produce tens or hundreds of megabytes of `slang --ast-json`. Reading the entire file into a `std::string` and building a full `JsonValue` DOM tree multiplies memory usage ~5–10× with no size cap or progress feedback.
- **Fix:** Pass `--ast-json-scope` when inspecting a specific module, and guard against huge temp JSON files with a clear diagnostic or streaming parser.

---

### P3 — Slow Paths

#### 9. $O(N^2)$ string copying + per-paint `stat()` in `SvgShapeLoader.cpp`
- **Where:** `circus-qt/src/ui/SvgShapeLoader.cpp:64`, `178-189`
- **What's wrong:**
  - `readNumber()` executes `text.mid(pos).toStdString()` on **every single number** in an SVG `d="..."` attribute — copying the entire remaining string every time ($O(N^2)$).
  - `loadSvgVectorPath()` is called inside `BlockItem::paint()`, and hits `QFileInfo(filePath).lastModified()` (a filesystem `stat()` syscall) on every single repaint frame.
- **Fix:** Convert `d` to UTF-8 once before the loop and advance a `const char*` pointer; cache custom SVG paths by path (reloading only on explicit file change or `QFileSystemWatcher`).

#### 10. Millions of needless `std::string` allocations while parsing VCDs
- **Where:** `circus-qt/src/core/VcdWaveform.cpp:233`
- **What's wrong:** `idToSignalIndices_.find(std::string(id))` constructs a new `std::string` on every value change in the VCD.
- **Fix:** Change `idToSignalIndices_` to `std::map<std::string, std::vector<int>, std::less<>>` (or transparent `unordered_map`) so `.find(id)` accepts `std::string_view` with zero allocations.

#### 11. Repeated `inputPortNames()` / `outputPortNames()` sorting on every anchor lookup
- **Where:** `circus-qt/src/ui/DiagramItems.cpp:201-268`, `296-340`
- **What's wrong:** `BlockItem::anchorFor()` calls `inputPortNames()` / `outputPortNames()` (which scans and sorts all attached wires) for every wire on every `updatePath()` call during dragging or layout — turning a block drag into $O(W^2 \log W)$ per mouse-move frame.
- **Fix:** Cache the sorted port lists inside `BlockItem::refreshPorts()` and invalidate only when wires attach/detach/move.

---

### P4 — Risky Code Without Tests

12. **`SvgShapeLoader.cpp` (364 lines): zero tests.** None of the built-in EDA silhouettes (`Alu`, `Mux`, `Control`, `RegFile`, `FlipFlop`) or custom `.svg` path commands (`M/L/H/V/C/Q/Z`, malformed files, missing viewBox) are covered in `test_ui.cpp` or `test_core.cpp`.
13. **Wire grouping, Net Tunnels, Click-to-Trace, and Pinning: zero automated tests.** `DiagramScene::rebuildWireGrouping()`, undirected pair collapsing, `isHiddenTunnel()`, and `setWirePinned()` are core UX invariants with no regression tests in `test_ui.cpp`.
14. **`MismatchChecker.cpp`: 4 of 8 finding rules untested.** `test_core.cpp` exercises missing/extra instances, wires, and width mismatches on `examples/pipe`, but never triggers `module-type-mismatch`, `port-dir-mismatch`, `interface-mismatch`, or `extra-top-port`.
15. **`RtlGenerator.cpp` & `VerilatorSim.cpp` edge cases untested.** No tests cover unsafe/malicious filenames in `RtlGenerator`, missing `slang`/`verilator` binaries, or `VcdWaveform` out-of-order / aliased / >64-bit signals inside `test_core.cpp`.

---

### P5 — What to Delete, Merge, or Split

#### Delete or Update (Legacy Rust/Tauri/draw.io Bloat)
- **`AGENTS.md` (lines 18–68):** Still prescribes `cargo fmt`, `cargo clippy`, `cargo test --workspace`, `draw.io` XML, `crates/`, `viewer/test/screenshots.py`, and `schemas/` — none of which exist anymore. Update `AGENTS.md` to reflect the C++20 + Qt6 `circus-qt/` codebase so future sessions don't follow dead rules.
- **`docs/` (`authoring.md`, `contracts.md`, `foundation.md`, `scaffold.md`, `text-pages.md`):** All five documents describe the deleted Rust CLI, `circus.toml`, and `.drawio` format. Either archive them under `docs/archive/` or delete them and keep `circus-qt/README.md` + a concise `docs/architecture.md` as the single source of truth.
- **Legacy example artifacts (`examples/minisoc/diagrams/*.drawio`, `examples/pipe/diagrams/*.drawio`, `examples/spectrum-soc/diagrams/*.drawio`, `examples/*/circus.toml`, `examples/minisoc/run.sh`):** Keep the `.sv` RTL and testbenches (they're great fixtures!), and delete the dead `.drawio` / `circus.toml` / Rust-CLI `run.sh` files.

#### Split (Oversized UI Files)
Four UI files have grown past 1,350 lines each and mix distinct responsibilities:
- **`MainWindow.cpp` (1,792 lines):** Split out RTL workflow actions (`Import`/`Generate`/`Check`/`Sim`) into a `ProjectController` helper so `MainWindow` only wires menus, docks, and toolbars.
- **`DiagramScene.cpp` (1,449 lines):** Extract wire grouping + bus-rail assignment into a standalone `WireGrouping` helper and undo/redo history into a small `UndoStack` class.
- **`InspectorPanel.cpp` (1,405 lines):** Split the 4 stacked pages (`Diagram`, `Module`, `Pin`, `Wire`) into separate lightweight widget files or focused sections.
- **`DiagramItems.cpp` (1,388 lines):** Split `BlockItem` and `WireItem` into `BlockItem.cpp` and `WireItem.cpp`.

---

## Suggested Fix Order (Smallest Effort, Highest Payoff)

1. **Quick 30-min hardening PR:** Fix #1 (`fork`+`malloc`), #3 (`waitpid` `EINTR`), #4 (`SvgShapeLoader` locale + $O(N^2)$ cursor), and #5 (`RtlGenerator` filename sanitization).
2. **Reliability PR:** Add simulation timeout & cancel button (#2) + `VcdWaveform` transparent lookup & alias deduplication (#7, #10).
3. **Repo hygiene PR:** Update `AGENTS.md`, archive/delete stale Rust/draw.io docs and `.drawio` files, and add missing tests for Net Tunnels, `SvgShapeLoader`, and all `MismatchChecker` rules (#12–#15).
