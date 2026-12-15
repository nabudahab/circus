# Circus foundation

Status: the five verbs, the engine and the view are implemented (see
[Implementation status](#implementation-status)). Decisions marked
**provisional** wait on the prototypes in [Open questions](#11-open-questions-and-prototypes).
The research behind each decision is in [research.md](research.md).

### Implementation status

| Area | Status |
| --- | --- |
| Elaborator | slang `--ast-json`, converted in `crates/circus-elab`. Chosen without running P1's comparison. |
| Diagram loader | `.drawio` and `.drawio.svg`, plain and compressed pages, the load-time rules of section 5 |
| `check` | Every rule of section 8 at both levels. Checks that cannot run are listed as not checked. |
| `draft`, `scaffold` | Implemented as in section 9 |
| Text pages | System pages stated in text, with their interface types ([text-pages.md](text-pages.md)) |
| `run` | Verilator builds and runs the testbench, then `view` writes the page |
| `view` | Circus's own SVG renderer (option R1 in section 10, chosen without running P2), values per cycle, findings, tracing into RTL source |
| Tracer | Every element of section 4. A register step also names the latest edge at which it held, and the conditions there. |
| Waveforms | VCD, FST and GHW through wellen |
| Worked examples | `examples/minisoc` (Icarus Verilog) and `examples/spectrum-soc` (Verilator) |

Not implemented:

- IP-XACT import of bus definitions (section 7).
- `when` data for parameter-dependent items (section 9).
- `--format` on `draft`, `scaffold` and `view`; only `check` takes it.
- Prototypes P1, P2, P3 and P5 have not been run, so objective 4's speed
  targets are unmeasured. P4 has run only on the two examples' seeded value
  bugs (minisoc: 2, spectrum-soc: 4), not on the CirFix scenarios. Five
  traces end at the seeded line, in 10 to 39 steps. The sixth (a decoder
  parameter swapped at its instance) ends at the decoder line that uses the
  parameter, with a correct address: the trace does not step into
  parameter values.

Circus shows an RTL design as functional block diagrams and plays a testbench
run on them. When a wrong value appears at an output, the designer follows it
backwards: across the system diagram to the module that produced it, through
that module's register level diagram, and down to the combinational block or
register in the RTL source that went wrong. Circus also reports where the
diagrams and the RTL disagree, and can start RTL from a diagram or a diagram
from RTL.

## 1. Terms

| Term | Meaning |
| --- | --- |
| Diagram | One page of a draw.io file, stating the intended structure of one module: blocks, edges and their RTL bindings. |
| Level | What a diagram's blocks stand for: `system` (instances, interfaces, connections) or `register` (registers and combinational blocks, matched 1:1). |
| Kind | What a block is (`reg`, `mux`, `module`, ...), stored as shape data. The shape's appearance never decides its meaning. |
| Binding | The RTL names an element stands for: an instance, a port bundle or a set of signals. |
| Implementation graph | The signal graph Circus extracts from the elaborated RTL: signals, registers with their clock, enable and reset, assignments with their conditions and source lines, instances and port connections. |
| Trace | Following a value at one time back to the values that produced it: through combinational logic at the same time, and through a register to its previous load or reset. |
| Finding | One reported disagreement between a diagram and the RTL. |
| Omission | A note on a diagram that excludes RTL elements from coverage, with a stated reason. |
| Decoration | A shape or connector with no `kind`: text, regions, arrows for readers. Shown, never checked. |
| Scope | The hierarchy path in a waveform that corresponds to the design top. |

## 2. Objectives

### Mandatory invariants

These hold in every release. A proposal that breaks one is rejected before
tradeoffs are compared.

1. **No silent reconciliation.** Circus never edits a diagram or the RTL to make
   them agree. Every disagreement is a finding or a documented omission.
2. **Traceable values.** Every value shown names the waveform signal, bit range
   and time it came from. A signal missing from the waveform is shown as
   "no data", never inferred. Every trace step names the RTL source line it
   follows.
3. **No false all-clear.** A check that could not run (missing signal,
   unsupported construct) is reported as not run, never as passed.
4. **Determinism.** The same design, diagrams and waveform produce the same
   findings, traces and view.
5. **Read-only inputs.** Circus reads RTL, diagrams and waveforms. `draft` and
   `scaffold` create new files and never overwrite existing ones.
6. **Open formats.** Diagrams are draw.io files, a documented XML format. Waveforms
   are read from VCD, FST and GHW. No proprietary tool is required.

### Ranked objectives

| Rank | Objective | Acceptance criterion |
| --- | --- | --- |
| 1 | Bug legibility | On a corpus of seeded bugs, tracing back from the first wrong value at a DUT output reaches the seeded combinational block, register or reset condition and its source line. Report the number of trace steps per bug; provisional target: every corpus bug reached, fixed after prototype P4. |
| 2 | Finding accuracy | Every static finding on the corpus is a true disagreement or names the construct that prevented the check. Each known-mistake regression test reports its mistake. |
| 3 | Diagram readability | The view shows each diagram as its author drew it in draw.io. A draft of a 30-block module needs no manual repositioning to be readable (judged in prototype P2). |
| 4 | Interactive speed | Provisional targets, set by prototype P3: stepping one cycle or one trace step redraws within 100 ms; a 10^7-cycle FST opens in the browser without a server. |
| 5 | Adoption cost | Works with waveforms from Verilator and Icarus Verilog and the synthesizable SystemVerilog subset, from one manifest and one command. Diagrams need only draw.io and the Circus shape library. |
| 6 | Portability | The view is a static page that opens from disk, reads waveforms in the browser and can be attached to a bug report. |

### Users and workloads

- RTL designers and students debugging a failing testbench of their own design.
- Reviewers checking that an implementation matches its architecture diagram.
- Designers starting a new design from a diagram.
- Representative designs: an in-order pipelined RISC-V core (register level), a
  small SoC with a bus fabric and peripherals (system level), a valid/ready
  stream pipeline (both levels).

### Non-goals

Circus is not a simulator (`run` calls Verilator), an assertion checker, a waveform viewer replacement,
a synthesis tool, a formal verifier, a diagram editor or a gate-level debugger.
The designer decides which value is wrong; Circus shows where it came from.

## 3. Decision: the diagram is an input; drafts come from the HDL

**Decision.** A diagram is a human-owned input. Circus can generate a draft
diagram from the HDL to start one, but after the author saves it, the file is
the statement of intent and RTL changes produce findings, not diagram edits.

**Why.** Circus exists to expose architectural bugs: RTL that is legal and
simulates, but does not implement the intended architecture. Examples are a
missing pipeline register, an undrawn bypass path, an interface connected to the
wrong port, or a signal crossing clock domains without a synchronizer.

- A diagram generated from the RTL cannot disagree with the RTL. It reproduces
  every bug faithfully, so mismatch detection has nothing to compare. Only an
  independent statement of intent makes a structural bug a finding.
- Generated diagrams are hard to read at architectural scale. Netlist renderers
  (netlistsvg, DigitalJS, d3-hwschematic) lay out every cell; a core's datapath
  becomes a wall of muxes. A designer's diagram groups, names and places blocks
  the way they reason about them.
- Physical design already works this way. Layout-versus-schematic checking
  compares two independently authored representations; comparing one
  representation with itself proves nothing.

**What generation is for.**

- `draft` writes a starting diagram so nobody draws a 40-instance SoC by hand.
  System level drafts are close to final; register level drafts are a starting
  point to group and arrange.
- `scaffold` goes the other way: from a system diagram to SystemVerilog
  interfaces, module skeletons, top-level wiring and a testbench template
  (section 6).
- The implementation graph is always extracted from the HDL. It is the other
  half of every comparison and the source of all derived data.

**When the two converge.** For a block nobody has an opinion about, the draft
is the diagram. That is fine: the block simply contributes no independent
intent. An omission with a reason (`"generated, not reviewed"`) records it.

## 4. Decision: debugging is tracing a run, not asserting on it

**Decision.** Circus finds bugs by letting the designer watch the DUT run and
trace a wrong value back to its cause. It does not judge values. Diagram-versus-RTL
findings are static and separate.

**What a trace step shows.** Selecting a value at a time shows the element that
produced it and the values it was produced from:

| Element | One step back shows |
| --- | --- |
| Combinational block | Its inputs at the same time, and which branch of its `always_comb`, `assign` or `case` was taken |
| Register | The edge that last loaded it: the data input, the enable, and whether reset or the load branch applied, at that edge |
| Register held in reset | The reset signal, its polarity, synchronous or asynchronous, and the reset value |
| Port connection or edge | The driving block on the other side, in the parent or child diagram |
| Several causes | No single cause: every candidate assignment or driver with its source line, and why (a condition that is x or not evaluated, a value written in parts, several drivers or clocked processes) |

**Descending three levels.** A trace moves through whatever is drawn:

1. On a system diagram, a wrong value on an edge leads to the block that drove it.
2. Opening that block shows the module's register level diagram, with the same
   value on the corresponding port and its driver highlighted.
3. Opening a register level block shows its RTL source, with each line's values
   at that time and the taken branch marked. A wrong comb expression or a wrong
   reset condition is visible on that line.

A module without a register level diagram is traced in its RTL source directly.
X and Z values are traced like any other value, so X propagation is followed to
the register or input it came from.

**What this requires of the implementation graph.** For every assignment: the
target and its bit range, the source signals, the conditions that guard it and
its source span. For every register: clock and edge, enable, reset signal,
polarity, synchronous or asynchronous, and reset value. P1 measures whether each
elaborator candidate provides these.

## 5. Decision: diagrams are drawn in draw.io

**Decision.** Authors draw diagrams in draw.io (desktop, web or the VS Code
extension) with a Circus shape library. Circus reads `.drawio` and `.drawio.svg`
files directly and writes drafts as `.drawio` files. Circus has no editor of its
own. How the view renders a page is **provisional** (P2).

**Amended: the desktop app.** Drawing interfaces as boxes of text proved
awkward, so the desktop app (`app/`, Tauri) has its own editor for system
pages: boxes for modules and pins, wires that carry a signal of a set width or
an interface. It saves a text page through the engine, so the file stays a
`.drawio` file that `check`, `scaffold`, `run` and draw.io all read. It edits
an interface type as a drawing of its two modports beside its SystemVerilog
`interface`, which is the interface's only definition. Register-level pages and
pages with shape data are still drawn in draw.io.

**Why.** A diagram editor is a large product: shapes, connectors that stay glued,
routing, alignment, undo, pages, export. draw.io provides all of it, is open
source (Apache-2.0), and stores everything Circus needs in a documented format:

- Every shape and connector can carry named data (Edit Data, Ctrl+M), stored as
  attributes in the file. Circus reads `kind`, `rtl`, `module` and `reason`.
- A connector glued to two shapes records their ids, so edge endpoints and
  direction come from the drawing, not from typed names.
- A file holds several pages, and each page can carry its own data.
- Custom shape libraries are a documented XML format. The Circus library gives
  one shape per kind, with `kind` already filled in, so dragging a mux creates a
  block of kind `mux`.
- Files are plain XML by default. An editable SVG (`.drawio.svg`) also renders
  as a picture on GitHub, so reviewers see the diagram in a pull request.

### How a page maps to a diagram

| In draw.io | In Circus |
| --- | --- |
| Page | One diagram. The page name is the diagram name. |
| Page data (Edit Data with nothing selected): `module`, `level` | The module the diagram describes and its level |
| Shape with `kind` data | Block. Its `rtl` data lists the names it binds, separated by spaces. At system level a block also has `module`, the module its instance is of. |
| Connector glued at both ends to blocks | Edge. Source to target is the direction values flow. Its `rtl` data may be left out when the two blocks determine the connection uniquely. |
| Shape of kind `omit` with `rtl` and `reason` | Omission. It stays visible on the page as a note. |
| Shape or connector without `kind`; text; containers | Decoration |
| Geometry, waypoints and styles | Layout, owned by the file |

Load-time rules, checked before elaboration:

- A connector touching a block must be glued at both ends. A loose end is
  rejected with the page, the connector id and its label.
- A `kind` must be legal for the page's `level`; the error lists the legal kinds.
- Data keys other than Circus's are rejected, except draw.io's own (`label`,
  `tooltip`, `placeholders`, `link`). This catches `rlt` and similar typos.
- Page data other than `module` and `level` is rejected. File-level data is not
  read, so each page states its own module and level.
- Compressed pages are decoded; Circus never rewrites a diagram file.

**Text pages.** A page with no Circus data whose shapes declare a module or an
interface in their text is read as a system page ([text-pages.md](text-pages.md)).
Its text is turned into the data above before these rules run, so every later
stage sees one kind of page. Text is a choice per page, never mixed with data.

Kind and appearance are independent: restyling a mux shape in draw.io changes
how it looks, never what Circus checks or traces.

## 6. Decision: scaffold RTL and a testbench from a system diagram

**Decision.** `scaffold` turns a system level page into a starting design. Like
a draft, its output becomes the user's: `scaffold` writes only new files and
refuses to overwrite.

| Generated file | From |
| --- | --- |
| One SystemVerilog `interface` per interface type used, with a modport per side | The interface type's signal roles, directions and widths |
| One module skeleton per block whose `module` is not in the design sources, with interface ports and an empty body | The block's `module` and the bundles on its edges |
| The page's module, instantiating each block and connecting the edges | Blocks, edges and `port` blocks for the module's own external bundles |
| A testbench template: clock and reset generation, the DUT instance, waveform dumping, and an empty driver or monitor per external bundle | `port` blocks and the interface types' clock and reset roles |

Because the generated RTL implements the page, `check` reports no findings on
it. As the designer fills in modules, `check` reports drift from the diagram,
and the testbench's waveform opens in `view` with its scope derived.

Register level pages are not scaffolded: their blocks carry no widths or
functions, so a skeleton would carry no information the designer did not
already type.

## 7. Architecture

```text
circus.toml ──► Elaborator (native) ──► Implementation graph ─┐
                                                              ├─► Binder ──► Bound model ──┬─► Checker ──► Findings
*.drawio ─────► Diagram loader ──────► Intent model ──────────┘                            │
                                                                                           ├─► Tracer ◄── Value source ◄── waveform
                                                                                           └─► Scaffolder ──► SystemVerilog files
```

The engine is one Rust crate, built natively for the command line and as
WebAssembly for the view. Everything except the elaborator runs in both.

| Component | Input | Output |
| --- | --- | --- |
| Elaborator | Manifest: sources, top, include paths, defines, parameters | Implementation graph (versioned JSON schema). Runs natively only. |
| Diagram loader | draw.io files | Intent model with page geometry; applies the load-time rules in section 5 |
| Binder | Intent model, implementation graph | Bound model: every element resolved to RTL names, or a binding finding |
| Checker | Bound model | Findings, each with element, RTL names, rule and evidence |
| Value source | Waveform, scope | Values of requested signals per time, with provenance; loads only the signals a view or trace needs |
| Tracer | Bound model, value source, a signal and time | The producing element, its inputs or load edge, the taken branch and source span |
| Scaffolder | Bound model of a system page, interface types | SystemVerilog interfaces, modules, top wiring and testbench template |

`circus view` writes a static page: the WebAssembly engine, the implementation
graph and the diagrams. The page opens a waveform from disk in the browser, so
rerunning the testbench needs only a reload of the waveform. An RTL change needs
a new `view`, because the implementation graph changes.

The implementation graph and the bound model are the two internal contracts.
Each carries a version string and has a JSON Schema generated from its Rust
types, committed under `schemas/` with the diagram model, the view bundle and
the WebAssembly API results (`docs/contracts.md`). A test fails when a
committed schema differs from the types, so the elaborator and the engine can
change independently and tests can pin fixtures.

### Binding by level

A diagram binds to a **module**, not an instance. Every instance of that module
shows the same diagram, and the view resolves names under the instance path.
Both levels use the same data keys; the level decides what a binding means.

| Element | `system` level binds | `register` level binds |
| --- | --- | --- |
| Block `rtl` | One instance (`u_core`) | Signals and registers (`pc_q`, `ifid.*`) |
| Edge `rtl` | Two port bundles (`core.dmem xbar.m0`) | Source and destination signals (`pc_q imem_addr`) |
| Edge holds when | The bundles connect through wiring in this module | The source reaches the destination within one clock cycle |
| Coverage | Every instance and port connection is drawn or omitted | Every register and every path between drawn blocks is drawn or omitted |
| Legal kinds | `module`, `port`, `sync`, `omit` | `reg`, `bar`, `mux`, `add`, `alu`, `logic`, `mem`, `port`, `sync`, `omit` |

**Drill-down is derived.** A system block bound to an instance of module `core`
links to every diagram whose page `module` is `core`. No diagram names its children.

**Port bundles.** SystemVerilog interface ports and modports form bundles
directly. Bundles of plain ports are declared once per module, not per diagram.
Interface types (signal roles, directions, widths, clock and reset roles) are
declared once and reused by `check` and `scaffold`. IP-XACT 1685-2022 bus and
abstraction definitions are a candidate import format (provisional).

## 8. Findings

Findings are static: they need only the design and diagrams. Each finding names
its rule, the diagram element (page and cell id) and the RTL evidence.

| Rule | Level | Reports |
| --- | --- | --- |
| `unbound` | both | An element names RTL that does not exist in this elaboration |
| `module` | system | A block's instance is of a different module than the block's `module` |
| `unconnected` | both | A drawn edge whose source does not reach its destination |
| `undrawn` | both | An RTL instance, connection, register or path that is neither drawn nor omitted |
| `stage` | register | A block drawn in a different pipeline stage from its signals, or an edge drawn across a register boundary the RTL does not register (or the reverse) |
| `direction`, `width` | system | A bundle connected against its declared direction or width |
| `crossing` | both | An edge between clock domains with no block of kind `sync` on it |

Why these rules, and the related work, are in
[research.md](research.md#mismatch-checking).

## 9. Composition

### Independent choices and their owners

| Choice | Owner | Default | Notes |
| --- | --- | --- | --- |
| RTL sources, top, include paths, defines, top parameters | `circus.toml` `[design]` | none | One manifest serves every verb |
| Diagram files | `circus.toml` `[diagrams]` | `diagrams/*.drawio*` | Each page declares everything else about itself |
| Interface types and port bundles | Interface files listed in `circus.toml`, or a text page | none | Declared once, used by `check`, `view` and `scaffold` |
| Testbench and its own files | `circus.toml` `[run]` | `tb_<top>`, in the design's sources | Read by `run` only |
| Module and level | Page data; on a text page the page's name, and `system` | none | Level is never a command flag |
| Blocks, edges, omissions, layout | Shapes and connectors on the page | none | |
| Waveform | Opened in the view; `--wave` embeds one | none | A run artifact, so not in the manifest |
| Waveform scope | Derived; `--scope` or the view's prompt when ambiguous | Derived | Derived when exactly one scope in the waveform matches the top's ports |
| Reference clock for stepping | Derived from the bound registers' clock | Derived | With several clock domains, the view steps one chosen domain |
| Diagram subset | Command argument `--diagram` | All | Execution scope only; never changes a finding's meaning |
| Output location and format | `--out`, `--format` | stdout; `text` for `check` | Same flags on every verb; a directory for `scaffold` |

### Verbs

Each verb has one purpose and one output contract. All take the manifest first.

```text
circus draft     circus.toml --module NAME --level system|register [--out FILE]
circus scaffold  circus.toml --diagram NAME --out DIR
circus check     circus.toml [--diagram NAME] [--format text|json] [--out FILE]
circus run       circus.toml [--bench NAME] [--scope PATH] [--out DIR] [--open]
circus view      circus.toml [--wave FILE [--scope PATH]] [--diagram NAME] [--out FILE]
```

| Verb | Purpose | Output | Exit status |
| --- | --- | --- | --- |
| `draft` | Start a diagram from the RTL | One new `.drawio` file with one page, laid out automatically, using the Circus shapes | Non-zero on input errors or an existing file |
| `scaffold` | Start RTL from a system diagram | New SystemVerilog files and a testbench template in a directory | Non-zero on input errors or any existing file |
| `check` | Compare diagrams with the RTL | Findings as text or JSON | Non-zero when a finding is not omitted |
| `run` | Simulate the testbench and view the run | A waveform, and the page `view` writes for it | 1 when the testbench ends with an error; 2 on build or input errors or no waveform |
| `view` | Play a run on the diagrams and trace values | One static page with the WebAssembly engine | Non-zero only on input errors |

`draft` and `scaffold` are mirror images: each writes a starting point in the
other representation, which then belongs to the user.

### Combinations

| Combination | Status |
| --- | --- |
| `check` or `view` × `system` or `register` pages | Supported; each verb runs every level |
| Pages of both levels for one module | Supported; the view offers both and traces between them |
| Two pages of one module at one level | Supported when their names differ (for example datapath and control) |
| Several modules in one file; `.drawio` and `.drawio.svg` files together | Supported |
| Tracing into a module without a register level page | Supported; the trace continues in the RTL source |
| `scaffold` of a `register` page | Rejected: register blocks carry no widths or functions (section 6) |
| `scaffold` or `draft` onto an existing file | Rejected, naming the file |
| `draft` or `scaffold` with `--wave` | Rejected: they state structure and read no waveform |
| `--scope` without `--wave` | Rejected: a scope belongs to a waveform |
| X and Z values from a two-state simulator (Verilator) | Domain limit: the waveform holds no X or Z, so none is shown; the view does not claim more |
| Value of a signal the simulator did not record | Domain limit: shown as "no data"; the trace names the signal and continues through its drivers' recorded values where it can |
| An item present in only some parameterizations | Not implemented: planned `when` data on parameters; until then the absent build reports `unbound` |

### Example (proposed)

`circus.toml`:

```toml
[design]
sources = ["rtl/**/*.sv"]
include_dirs = ["rtl/include"]
top = "soc"

[diagrams]
paths = ["diagrams/*.drawio", "diagrams/*.drawio.svg"]
```

`diagrams/core.drawio`, page `fetch`, drawn in draw.io:

1. Open the Circus library (File > Open Library) and add a page named `fetch`.
2. With nothing selected, Edit Data: `module` = `core`, `level` = `register`.
3. Drag a Register shape, label it PC, and set its `rtl` to `pc_q`.
   Drag an Adder, label it +4, `rtl` = `pc_plus4`.
   Drag a Port, label it Instruction memory, `rtl` = `imem_addr imem_rdata`.
4. Connect PC to the port (`rtl` = `pc_q imem_addr`), PC to +4 (`rtl` left out:
   each block binds one signal), and +4 back to PC.
5. Drag an Omit note: `rtl` = `u_debug`, `reason` = `The debug module has its own system level diagram.`

Then run the testbench, `circus view circus.toml --out view.html`, open the
page and the waveform, step to the cycle where `imem_addr` is wrong, and trace
it: PC, then the load edge that wrote `pc_q`, then `pc_plus4` or the reset
branch of `pc_q`'s `always_ff`, with that line's values.

Checks that exercise composition, one dimension at a time and combined:

- Open a different waveform of the same design: findings are identical; values and traces change.
- Change only `--diagram`: each selected diagram's findings equal its findings in a full run.
- Restyle the +4 shape: findings and traces are identical.
- Change the page's `level`: the same data is rebound with the other level's meaning, or rejected for an illegal `kind`.
- Rename `pc_q` in the RTL: `check` reports `unbound` on PC and on its edges, and the diagram file is unchanged.
- Add a register between `pc_q` and `imem_addr` in the RTL (an extra cycle of fetch latency): `check` reports `unconnected` on the first edge and `undrawn` on the new register; a trace of `imem_addr` passes through the new register.
- Make `pc_q`'s reset active-high in a design whose testbench drives an active-low reset: the trace of the first wrong `imem_addr` ends at `pc_q`'s reset branch with the reset signal's value.
- Scaffold a system page, then run `check` on the result: no findings.
- Drag one end of a connector off its block: loading fails and names the connector.

## 10. Stack

**Decision: a Rust engine built for the command line and for WebAssembly** (stack
B below). A testbench run of a realistic design is too large to embed in a page,
so the view must read waveforms in the browser, and the tracer must run beside it.
wellen reads VCD, FST and GHW in Rust, and the Surfer viewer already runs
in the browser as WebAssembly.

| Stack | Components | Outcome |
| --- | --- | --- |
| A. Python engine, static page with embedded values | pyslang or Yosys, pywellen, plain JavaScript viewer | Rejected: values must be embedded, so runs are windowed and the tracer cannot run in the page |
| B. Rust engine, native and WebAssembly | Rust crate with wellen, the loader, binder, checker, tracer and scaffolder; a native elaborator step; a JavaScript shell for the page | Chosen |
| C. Extend Surfer | Diagram pane inside the Surfer waveform viewer (Rust, egui) | Not chosen: depends on upstream accepting a pane it was not designed for; immediate-mode GUI suits rich diagrams poorly. Embedding Surfer beside the diagram for raw waveforms remains an option |
| D. Extend DigitalJS or netlistsvg | Generated schematic with values | Rejected: generation only, so no intent and no mismatch checking; DigitalJS runs its own simulator |

Commercial debuggers (Synopsys Verdi's active annotation and temporal flow view)
are the baseline for tracing features, not dependencies.

**Elaborator (provisional, P1).** Elaboration needs a full SystemVerilog
frontend, which runs natively and writes the implementation graph:

- slang with `--ast-json` and source information, converted to the graph in Rust;
- slang-netlist, a netlist built on slang;
- Yosys with the slang frontend, `write_json` after `proc` without flattening;
- Verilator `--json-only`.

### Rendering a page in the view (provisional, P2)

| Option | How | Strengths | Costs |
| --- | --- | --- | --- |
| R1. Circus renderer | Draw each page from its geometry with Circus's own SVG code | Full control of appearance, light and dark themes, animation | draw.io computes orthogonal connector routes when it draws; a faithful renderer must reproduce its router and every shape the author used |
| R2. draw.io viewer | Embed draw.io's read-only viewer (Apache-2.0) in the page and restyle cells by id each cycle | The view matches the editor exactly | Larger page; appearance limited to what draw.io styles express |

The view implements R1, chosen without running P2: it draws each block's
outline from its draw.io style and routes connectors as draw.io does
(`docs/contracts.md`, diagram model). P2 would still compare it with R2.

## 11. Open questions and prototypes

Each prototype holds its inputs and correctness checks constant and reports
failures alongside successes. P1, P2, P3 and P5 have not been run; P4 has run
only on the two examples' seeded bugs (see Implementation status).

| ID | Question | Method | Decides |
| --- | --- | --- | --- |
| P1 | Which elaborator gives a usable implementation graph? | Run the four candidates on the three representative designs. Measure elaboration success; the fraction of registers and bound signals that resolve to a waveform signal from Verilator and Icarus runs; register clock, enable and reset (signal, polarity, kind, value) against hand-checked lists; assignment conditions and source spans; run time | Elaborator |
| P2 | Does draw.io carry diagrams well, and how should the view render them? | Build the shape library; draw one pipelined datapath and one SoC in draw.io desktop and the VS Code extension; confirm where page and shape data are stored and that the loader reads `.drawio`, `.drawio.svg` and compressed pages; render both with R1 and R2 and compare fidelity, page size and restyling control; check that drafts are readable | Shape library, loader rules, rendering option |
| P3 | Is the WebAssembly engine fast enough in the browser? | Open FST and VCD runs of 10^4 to 10^7 cycles in the page; measure open time, memory, cycle step and trace step against the objective 4 targets, loading only the signals in view | Value source design, browser limits to document |
| P4 | Does tracing reach real bugs? | Seed bugs from the CirFix scenarios and hand-written mutations (wrong comb expression, missing register, extra bypass, wrong reset polarity or value, swapped bundle, unsynchronized crossing) into the representative designs; trace from the first wrong output and count steps | Tracer behavior and the bug-legibility target |
| P5 | Is scaffolded RTL useful? | Scaffold the representative SoC page; compile the result and its testbench with Verilator and Icarus; confirm `check` reports nothing and `view` derives the scope from the testbench's waveform | Interface type format, testbench template |

## 12. Risks

| Risk | Effect | Mitigation |
| --- | --- | --- |
| Elaborated names differ from waveform names (flattened structs, renamed or optimized signals) | Values cannot be placed or traced | Choose the elaborator in P1 by measured name fidelity; derive field bit ranges from types; show "no data" explicitly |
| An elaborator loses assignment conditions or reset details | Traces stop at a register without saying why it loaded | P1 measures these directly; a trace step that lacks them says so |
| Browser memory limits on very large waveforms | Large runs fail to open | Load only signals in view or on the trace; P3 records the limit |
| Diagram authoring cost | Nobody keeps diagrams current | draw.io instead of text; `draft`; `scaffold`; omissions with reasons; findings that name the page and cell to edit |
| draw.io changes its file format or data storage | Loader breaks | The loader reads only ids, geometry, connections and data; fixtures pin tested draw.io versions |
| Diffs of draw.io XML are noisy (geometry) | Reviews of diagram changes are harder | `.drawio.svg` renders in pull requests; `check` output states what the change means |
| Reachability analysis is too coarse or too fine (for example a path through a mux whose select is constant) | False `unconnected` or `undrawn` | Regression fixtures with reintroduced mistakes; record unsupported constructs as not checked |

## 13. Staged plan

| Stage | Delivers | Exit criterion |
| --- | --- | --- |
| 0 | Prototypes P1 to P3; seeded-bug corpus; schemas for the two contracts; the Circus shape library | Recorded decisions replace every "provisional" label above |
| 1 | Diagram loader; `check` at system level; `draft` at system level | Every load-time rule and static system rule has a passing case and a reintroduced-mistake case |
| 2 | `view`: system pages, values per cycle, lit active paths, drill-down, and tracing from system pages into RTL source | P3 targets met; P4 bugs in system-level corpus designs reached by tracing |
| 3 | Register level `check`, register pages in the view and the trace; register level `draft` | Register rules have passing and reintroduced-mistake cases; P4 target met on the pipelined core |
| 4 | `scaffold` and the testbench template | P5 passes |

## 14. Documentation plan

Documentation ships with each stage, for an RTL designer who has never used
Circus.

- README: what Circus does and the shortest path to tracing a bug in `view`.
- Task guides: draw a diagram in draw.io; trace a wrong output; start a design
  with `scaffold`; check diagrams in CI. Each states the outcome, prerequisites,
  complete inputs, commands and expected output.
- Reference: manifest keys, page and shape data, kinds per level, interface
  type files, every rule with an example finding.
- A worked example design in `examples/` with a seeded bug for each rule and
  for each kind of trace ending (comb block, register load, reset).
