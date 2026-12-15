# Internal contracts

The data exchanged between Circus components. Every JSON document carries a
`schema` string; a change that removes or renames a field bumps its version.
Rust types for these live in `crates/circus-core/src/` and are the source of
truth; this file describes them for readers and reviewers.

JSON Schemas (draft 2020-12) generated from those types are committed under
`schemas/`: `circus-impl-graph`, `circus-diagram`, `circus-check`,
`circus-view`, `circus-sketch`, and one per WebAssembly API result in
`schemas/wasm/`. Each describes the document as Circus writes it. `cargo test
-p circus-wasm schemas` fails when a committed schema differs from the types;
after a contract change, rewrite them with

```sh
CIRCUS_WRITE_SCHEMAS=1 cargo test -p circus-wasm schemas
```

and commit them with the version bump, the fixtures and this file.

Version 2 of every contract (this file) adds, to version 1: source columns,
processes, `?:` arms, guard and connection ranges and `ceq`/`cne` in the graph; block
outlines, edge styles and label positions in the diagram model;
`not_applicable` in the check report; and in the WebAssembly API the value
provenance fields, `changes`, and the trace step's `span`, `unresolved` and
`candidates`. Each reader accepts only its own version.

All names inside a module are module-local. A full name is
`<instance path>.<signal>`, where the instance path starts at the design top
(`soc.u_core.pc_q`). A waveform name is `<scope>.<instance path below top>.<signal>`.

## Implementation graph (`circus-impl-graph/2`)

Written by `circus-elab` (native only). Read by everything else.

```json
{
  "schema": "circus-impl-graph/2",
  "top": "soc",
  "files": { "rtl/core.sv": "<full text>" },
  "modules": {
    "core": {
      "definition": "core",          // left out when it equals the key
      "source": { "file": "rtl/core.sv", "line": 1, "end_line": 120 },
      "ports": [ { "name": "imem_addr", "dir": "out", "width": 32, "source": {...} } ],
                                   // a signed port or signal adds "signed": true
      "signals": [ { "name": "pc_q", "width": 32, "source": {...} } ],
      "registers": [
        {
          "signal": "pc_q",
          "clock": "clk", "edge": "pos",
          "reset": { "signal": "rst_n", "active": "low", "kind": "async", "value": "32'h0" },
          "source": {...}
        }
      ],
      "clocked": [
        { "process": 3, "events": [ { "text": "posedge clk", "signal": "clk", "edge": "pos", "source": {...} } ] }
      ],
      "assignments": [
        {
          "id": "core#12",
          "target": "pc_q", "bits": null,
          "kind": "seq",
          "reset": false,
          "sources": ["pc_plus4"],
          "conditions": [ { "expr": <Expr>, "taken": true, "source": {...} } ],
          "rhs": <Expr>,
          "source": { "file": "rtl/core.sv", "line": 40, "end_line": 40, "column": 7, "end_column": 24 },
          "text": "pc_q <= pc_plus4;",
          "process": 3
        }
      ],
      "instances": [
        {
          "name": "u_alu", "module": "alu",
          "connections": [ { "port": "a", "expr": <Expr>, "sources": ["rs1_val"],
                             "source": { "file": "rtl/core.sv", "line": 88, "end_line": 88, "column": 12, "end_column": 19 } } ],
          "source": {...}
        }
      ]
    }
  }
}
```

- `kind` is `comb` (continuous assign or `always_comb`/`always @*`) or `seq`
  (assigned in a clocked block: one with an edge in its event list). Every
  `seq` target appears in `registers`.
- `clocked` lists, for each clocked `process`, the events that run it, as the
  RTL writes them. `edge` is left out for both edges or any change; `bit`
  (left out otherwise) is the selected bit of `signal`, counted from the
  least significant; `signal` is left out for an event Circus does not
  evaluate: an expression, an `iff`, or a wait inside the block. The
  asynchronous reset that the registers name is not an event: it is an edge
  in the list that the `if` of every statement of the block tests. A block
  with more than one event has no single clock, and `registers[].clock` names
  only the first. A graph without `clocked` names each register's one clock
  there.
- `bits` is the constant range an assignment writes (`null`: all of
  `target`). `indexed: true` (left out otherwise) says the target is selected
  by an index the graph does not resolve (`mem[addr] <= d`).
- `process` numbers, from 1 within the module, the statement that makes the
  assignment: one `always` block, one continuous `assign`, one net
  initialiser or one interface port connection. Assignments of one process
  run in source order; different processes are independent drivers. A graph
  without `process` counts as one process per module.
- A `source` of a statement or expression carries `column` and `end_column`
  (1-based, counted in UTF-8 bytes; `end_column` is just past the end on
  `end_line`); a declaration's
  `source` is its line. `arm` (left out when absent) is the range of the
  selected side of a `?:` the assignment was split from. A connection's
  `source` is the range of its expression.
- `conditions` lists, outermost first, every `if`/`case`/`?:` guard that must
  hold for this assignment to apply; `taken: false` means the else side.
  A `case` item becomes a `ceq` (`===`) condition between the case
  expression and the item (several items → `or`, nested two at a time),
  preceded by a `taken: false` condition on the `or` of every earlier item:
  the first matching item wins. A condition's `source` (left out when
  unknown) is the range of the guard's text: the `if` or `?:` condition, the
  matching `case` item's expressions, or the `case` selector when no earlier
  item matched; a loop's is its line, without columns. `reset: true` marks the reset branch of a
  register: the side of the block's top `if` that loads only constants, or,
  when both or neither do, the side the test selects at the reset's active
  level. An async reset's `active` level comes from its sensitivity edge
  (`negedge rst_n`: `low`), so a constant branch on the other level
  (`if (rst_n) q <= 0;`) stays visible as a mis-polarized reset.
- A condition or right-hand side that reads a variable whose value at that
  point of its block differs from the waveform's (after a blocking write in
  a clocked block; before a later write in a combinational block) reads it
  as an `opaque` expression naming why, so it is never evaluated.
- `sources` lists every signal read by `rhs` and by `conditions`, including
  the module signals a called function reads in its body.
- Later assignments to the same target in one block override earlier ones
  (SystemVerilog semantics); order in the array is source order.
- `modules` is keyed by module name. A module elaborated with parameter
  values or types other than its first instance's gets its own key, the name
  with the differing ones (`pipeline_register(DATA_WIDTH=39)`,
  `fifo(T=logic[1:0])`), and `definition` holds the declared name. An
  interface port counts as a parameter: its members have the widths of the
  connected interface instance (`child(b=bus(W=16))`). `instances[].module` is the key; diagrams, the
  `module` rule and block bindings use the declared name.
- `files` holds every source file's text so the view can show lines.

### `Expr`

A small expression tree the tracer can evaluate on waveform values.

```json
{ "sig": "pc_q", "bits": [31, 2] }          // bits optional: [msb, lsb]
{ "const": "32'h4" }                         // SystemVerilog literal text, sized or not
{ "op": "add", "args": [<Expr>, <Expr>] }
{ "op": "opaque", "text": "foo(a, b)", "sources": ["a", "b"] }
```

`bits` counts from the signal's least significant bit, whatever range it
declares: `x[5]` of `logic [7:4] x` is `[1, 1]`. A constant element or slice
of a packed array is its bit range (`g[1]` of `logic [1:0][2:0] g` is
`[5, 3]`); an element at a variable index is a `concat` of one `index` per
bit.

Ops: `not` (logical), `bnot`, `neg`, `and`, `or` (logical), `band`, `bor`,
`bxor`, `eq`, `ne`, `ceq` and `cne` (`===`, `!==`: x and z compare as values),
`lt`, `le`, `gt`, `ge`, `add`, `sub`, `mul`, `shl`, `shr`,
`ashr`, `concat`, `repl` (`args[0]` is the count), `cond` (`?:`, three args),
`redand`, `redor`, `redxor`, `index` (`args[1]` is the index). Anything else
is `opaque`; the tracer reports it as "not evaluated" and still lists its
sources.

## Diagram intent model (`circus-diagram/2`)

Written by the draw.io loader in `circus-core`.

```json
{
  "schema": "circus-diagram/2",
  "pages": [
    {
      "file": "diagrams/core.drawio", "page": "fetch", "page_id": "x1",
      "module": "core", "level": "register",
      "width": 900, "height": 600,
      "blocks": [
        { "id": "pc", "kind": "reg", "label": "PC", "rtl": ["pc_q"], "module": null,
          "x": 40, "y": 80, "w": 60, "h": 90, "parent": null, "style": { "shape": "..." },
          "outline": [[40, 80], [100, 80], [100, 170], [40, 170]] }
      ],
      "edges": [
        { "id": "e1", "source": "pc", "target": "imem", "rtl": ["pc_q", "imem_addr"],
          "points": [[100, 125], [180, 125]], "label": "pc", "style": { "edgeStyle": "..." },
          "labels": [{ "text": "pc", "x": 140, "y": 125 }] }
      ],
      "omissions": [ { "id": "n1", "rtl": ["u_debug"], "reason": "..." } ],
      "decorations": [ { "id": "t1", "label": "Fetch", "x": 0, "y": 0, "w": 0, "h": 0, "style": {} } ]
    }
  ]
}
```

Labels are plain text with one line per line of the draw.io label, joined
with `\n`. An HTML label (style `html=1`, or markup such as `<br>` in the
text) breaks lines at line feeds, `<br>`, `<div>`, `<p>` and `<li>`, resolves
entities and collapses spaces. A plain label keeps its spaces and inner empty
lines, so a monospace note keeps its columns.

`blocks[].outline` is the closed outline draw.io draws for the block's style,
corner points in page units: the bounding box for rectangles (rounded or not),
notes and unknown shapes; a polygon for `ellipse` (64 corners), `trapezoid`,
`hexagon`, `parallelogram`, `rhombus`, `triangle` and `cylinder3`, honouring
`size`, `fixedSize`, `direction`, `flipH`, `flipV` and `rotation`. The viewer
draws this outline.

`edges[].points` is the full routed polyline from the source's outline to the
target's outline, computed by the loader from draw.io geometry (waypoints,
exit/entry points, orthogonal style). Routes are found between bounding boxes;
each end then moves onto the outline, along its last segment for an
orthogonal edge and along the line from the shape's centre for a straight one,
as draw.io's perimeters place it. An exit or entry point with
`exitPerimeter=0` or `entryPerimeter=0` is the author's exact point and stays,
on the outline or not. draw.io turns an exit or entry point with its
shape's `direction` unless the shape's style sets `anchorPointDirection=0`;
the loader turns it the same way. The library's mux and ALU styles, and so
drafts, set `anchorPointDirection=0`, so points read as written. The viewer
draws the route as given.

`edges[].label` is all label text of the edge, joined with spaces.
`edges[].labels` lists each drawn label (the edge's own value and every label
cell on it) with the centre draw.io places it at: `x` of the label geometry
along the route (-1 source, 0 middle, 1 target), `y` across it and the
geometry's `offset`.

### Kinds

| Level | Kinds |
| --- | --- |
| `system` | `module`, `port`, `sync`, `omit` |
| `register` | `reg`, `bar`, `mux`, `add`, `alu`, `logic`, `mem`, `port`, `sync`, `omit` |

The shape library `library/circus-shapes.xml` has one shape per kind, each
with its `kind` data preset and an empty `rtl`. Its styles use stock draw.io
shapes (rectangle, trapezoid, hexagon, note) so files open in any draw.io. The
style never carries meaning: it decides only the outline drawn (see
`blocks[].outline`); the kind decides what Circus checks and traces, and the
viewer's colour and glyphs.

## Interface type files

TOML files listed in `circus.toml` under `[interfaces] paths` (globs relative
to the manifest; default none). They declare interface types and port
bundles once for `check`, `draft` and `scaffold`. Unknown keys are rejected.
A text page (`docs/text-pages.md`) declares the same types and bundles, and the
direction and width of each port that is one wire. SystemVerilog `interface`
declarations in `[design] sources` that fit the editable subset
(`docs/text-pages.md`, "SystemVerilog interfaces") declare interface types too;
an interface outside that subset is skipped unless a diagram names it. All
sources are joined: stating the same interface identically in two places is
fine, stating it differently is an error naming both, and a connector may use
a type from any of them.

```toml
[[interface]]
name = "mem"             # interface type name; scaffold writes `interface mem`
clock = "clk"            # clock role: an input on both sides
reset = "rst_n"          # reset role: an input on both sides
reset_active = "low"     # low | high
modports = ["initiator", "target"]  # optional; default ["initiator", "target"]
signal = [
  { name = "valid", role = "valid", dir = "out", width = 1 },
  { name = "ready", role = "ready", dir = "in",  width = 1 },
  { name = "addr",  role = "data",  dir = "out", width = 32 },
  { name = "rdata", role = "data",  dir = "in",  width = 32 },
]

[[bundle]]
module = "core"          # the module whose ports form the bundle
name = "dmem"            # the name diagrams use: u_core.dmem
interface = "mem"
side = "initiator"       # initiator | target
prefix = "dmem_"         # plain ports dmem_valid, dmem_addr, ...
```

- `dir` is seen from the initiator: `out` is driven by the initiator, `in`
  by the target. A target-side bundle has every direction reversed.
- `role` is `data`, `valid` or `ready`. The testbench template holds
  `valid` low on the bundles it drives.
- A bundle without `prefix` is a SystemVerilog interface port named `name`
  of the declared interface type. The elaborator flattens it to one port per
  member (`out.valid`), which the bundle's signals pair with.
- A name used in an edge's `rtl` that is not a declared bundle is a single
  port of that module.

## Binding names

`rtl` data holds names separated by spaces (or commas). What a name means
depends on the page level and the block kind.

| Element | `system` level | `register` level |
| --- | --- | --- |
| `module` or `sync` block | One instance of the page module (`u_core`) | (`sync` only) signals, registers or instances |
| `port` block | Bundles or ports of the page module (`dmem`, `irq`) | Ports of the page module |
| Other blocks | (not legal) | Signals, registers or instances; `*` matches any characters (`ifid_*`) |
| Edge | Two endpoints, source first: `u_core.dmem u_xbar.m0`; an endpoint on a `port` block is the bundle alone (`dmem`) | Two signals, source first: `pc_q imem_addr` |
| `omit` block | Instances, ports, bundles (`u_core.dmem`) | Signals, registers, instances |

When an edge's `rtl` is left out, the binder derives it if exactly one
candidate pair connects: at register level a signal of the source block that
reaches a signal of the target block; at system level a bundle or port of the
source block wired to one of the target block. Otherwise the edge is
`unbound`, and the finding lists the candidates. One exception: at register
level, when each block binds exactly one signal, the edge names that pair
even if the RTL does not connect it, so the finding is `unconnected`.

At system level a bundle name (`dmem` in `u_core.dmem`) resolves, in order, to
a bundle declared in an interface type file, a port of that name, the ports
named `dmem_*`, or the members of an interface port (`dmem.valid`). Two bundles pair their signals by the part after the prefix
(`dmem_valid` with `m_valid`) and connect when each pair shares a net in the
page module (`assign a = b;` joins two nets). A port wired to an expression
other than signals, slices and concatenations (`.x(!d)`) is on no net. A port of a plain-port bundle
that is a clock or reset input of its module (derived from the RTL) needs no
partner on the other side.

At register level an edge holds when its source signal reaches its
destination within one clock cycle: through combinational assignments and
combinational paths through child instances, optionally ending at a
register's D input (the register's clock and reset excluded). A child
instance's output driven combinationally by a register inside the child
counts as that register: an input that reaches the register's D input
reaches the output in one cycle.

## Bound model and findings (`circus-check/2`)

```json
{
  "schema": "circus-check/2",
  "bindings": {
    "diagrams/core.drawio#fetch": {
      "blocks": { "pc": { "signals": ["pc_q"] }, "imem": { "ports": ["imem_addr", "imem_rdata"] } },
      "edges":  { "e1": { "from": "pc_q", "to": "imem_addr" },
                  "e2": { "from": "pc_plus4", "to": "pc_q", "derived": true } },
      "omissions": { "n1": ["u_debug"] }
    },
    "diagrams/soc.drawio#soc": {
      "blocks": { "core": { "instance": "u_core", "module": "core" } },
      "edges":  { "e3": { "from": "u_core.dmem", "to": "u_xbar.m",
                          "pairs": [["u_core.dmem_valid", "u_xbar.m_valid"]] } }
    }
  },
  "findings": [
    { "file": "diagrams/core.drawio", "page": "fetch", "element": "e1",
      "rule": "unconnected", "message": "pc_q does not reach imem_addr within one clock cycle",
      "rtl": ["pc_q", "imem_addr"], "source": { "file": "rtl/core.sv", "line": 40 } }
  ],
  "not_checked": [
    { "file": "diagrams/core.drawio", "page": "fetch", "rule": "stage", "reason": "no blocks of kind bar on this page" }
  ],
  "not_applicable": [
    { "file": "diagrams/core.drawio", "page": "fetch", "rule": "crossing", "elements": ["e4"],
      "reason": "no register launches a value onto the edge and captures it within one cycle in this module or its children; a module port's clocks are compared on the parent's page" }
  ]
}
```

- Block bindings carry `instance` and `module` (system blocks), `signals` and
  `instances` (register blocks) or `ports` (`port` blocks); empty fields are
  left out. An unbound element has no binding and an `unbound` finding.
- Edge bindings carry `pairs` at system level (each connected port pair,
  source side first) and `derived: true` when the edge had no `rtl` data.
- `element` is a cell id, or empty for a finding about the page or the
  module as a whole (an undrawn register or instance).
- `not_checked` lists checks that could not run, with the cell id when the
  reason is one element. They are never counted as passed.
- `not_applicable` lists, per page, rule and reason, the elements a rule has
  nothing to compare on (`elements`, sorted cell ids). They are neither
  passed nor not checked. Left out when empty; a reader of an older report
  reads it as empty.

Rules: `unbound`, `module`, `unconnected`, `undrawn`, `stage`, `direction`,
`width`, `crossing` (see `docs/foundation.md` section 8). Findings are sorted
by file, page, element, rule, then message.

A page's module is checked in every parameterization the elaboration holds
(each `modules` key whose `definition` is the page module). The one keyed by
the module's name binds the page; each other parameterization adds the
findings, unrun checks and inapplicable elements the first lacks, with ` (in parameterization
KEY)` at the end of the message. Interface declarations name the declared
module, so a parameterization's ports use its module's bundles.

`direction` at system level takes a bundle's flow from its interface sides
or its `valid` port; without either, a bundle whose data pairs all flow
from the edge's target to its source is drawn backwards. A clock or reset
input on both ends is shared and drives neither.

`module` compares a system block's `module` data with the module its instance
is of. A block without `module` data states nothing to compare, so the rule
is `not_checked` on it.

`unconnected` at system level compares each port pair bit by bit: each bit
of the narrower port must be the same net bit as the wider port's bit in
that position, so disjoint or overlapping slices of one net and
concatenations in another order are not connected (a width difference is
the `width` rule's). A port wired to anything but signals, slices and
concatenations is a value of its own and connects to nothing. Two signals
are one net only through `assign a = b;` with no select, no condition and
the same declared width. Bit indices count from the least significant bit.

Coverage (`undrawn`) spans every page of a module at one level: a register
or instance drawn on any of them counts. A module-wide finding is reported on
the first such page (by file, then page name), so `--diagram` shows each page
exactly the findings it has in a full run. At register level a path counts
as drawn when any edge joins its two blocks in that direction; an instance
counts as drawn when a block names it or binds a signal it drives (a `port`
block binds the port, not what drives it). An edge joins two blocks of one
page, so a path between signals that no one page draws together cannot be
shown: the first page lists these paths as one `not_checked` `undrawn` item.
At system
level an input port that reaches an output port through the module's own
assignments, with no instance between, needs an edge between their `port`
blocks or an omission of either port.

`stage` compares each register-level edge with the pipeline bars it crosses
left to right (top to bottom for a horizontal bar) or ends at: a drawn
register boundary the RTL does not register, a register the drawing does not
show (an edge into a block that is not `reg`, `mem` or `bar`), or more than
one boundary on one edge. When the register that loads the destination lies
inside the child instance that drives it (the destination is a child output,
such as an ALU that registers its result), the destination block contains
that boundary: the edge may cross no bar, or one bar that marks where the
register sits. Where a block is drawn never changes what it means. Edges
crossing a bar backwards (bypass and feedback) are not compared. A page
without bars is `not_checked`. A block of kind `reg` is also a `stage`
finding when no register, here or in a child, holds any signal it binds (a
`mem` may be a combinational table, so it is not compared).

`crossing` compares the clocks that launch a value onto an edge with the
clocks that capture it. The launch clocks are those of the registers in the
source's combinational fan-in, registers inside child instances included.
The capture clocks are the destination register's clock, or, for a
combinational destination, the clocks of every register that loads from the
source through it within one cycle, here or in a child, except registers
drawn as `sync` blocks. At system level each connected port pair is compared:
the driving port's launch clocks against the receiving port's capture clocks,
following combinational paths through an instance to the registers beyond it.
An edge touching a `sync` block is never a crossing.

- Clocks belong to bit ranges. Each clocked block gives its clock to the bits
  it writes, and wiring, slices, concatenations, bitwise logic, `?:` arms and
  child instances keep the bits apart; any other operator joins them. The
  edge is a crossing when some bit is launched on one clock and captured on
  another; the message names the bits when they are not all of the signal.
- A clock is one net bit, named at its driver: `clks[0]`, also when it
  arrives through `assign ck = clks[0];` or a child's clock port. A clock
  made inside a child is `@instance.name`, unless the child sends it out: then
  it is the net on that output. An expression on a clock port
  (`.clk(ck & en)`) is named by its text; the same text is the same clock.
- `not_checked` gives the reason the clocks are not known: a block that runs
  on several events or on one Circus does not evaluate, a clock expression
  against any other clock, or a child that instantiates itself.
- An input of the design top that a register captures, here or in a child,
  with no registers launching it and no `sync` block on the edge, is
  `not_checked`: its launch clock lies outside the design.
- Any other edge with no bit launched by one register and captured by another
  (an output of the design, or a module port, which the parent's page
  compares) is `not_applicable`.
- Ports or signals that do not connect (an `unconnected` finding) have no
  path to compare: `stage` and `crossing` list the edge as `not_checked`,
  beside any crossing found on the pairs of the edge that do connect.

## View bundle (`circus-view/2`)

`circus view` writes one HTML file. It embeds, as JSON in a
`<script type="application/json" id="circus-view">` element:

```json
{ "schema": "circus-view/2", "graph": <impl graph>, "diagrams": <intent model>,
  "check": <bound model and findings>, "manifest": { "top": "soc" } }
```

plus the WebAssembly engine (base64) and the viewer script and styles inline.
The engine is built with `wasm-bindgen` 0.2.100 (crate and CLI pinned to the
same version) using `--target web`; the page instantiates it synchronously
with `initSync` from the embedded bytes.
`--wave FILE` additionally embeds that waveform (base64) so the page opens it
on load. The page works from `file://` with no network access.

## WebAssembly API

Exported by `crates/circus-wasm` with `wasm-bindgen`. Every method that
returns structured data returns a JSON string.

| Method | Returns |
| --- | --- |
| `Session.new(view_json)` | A session over the embedded bundle |
| `open_waveform(bytes, file_name)` | `{ scopes: [...candidates], scope: "TOP.tb.dut" or null, start, end, timescale }` |
| `set_scope(scope)` | Error text or empty |
| `clocks()` | `[ { path: "soc.clk", waveform: "TOP.tb.dut.clk" } ]` |
| `edges(clock_path, start, end)` | Active edge times `[u64]` for stepping |
| `values(paths_json, time)` | `[ { path, waveform, value, width, range, recorded_width, missing } ]` (below) |
| `changes(path, time)` | `{ path, waveform, last, next, missing }`: the time of the path's last change at or before `time` and of its first change after it (`null` when none) |
| `trace(path, time)` | One `TraceStep` (below) |

A value record names the waveform variable it read (`waveform`, the
attempted name when the variable is missing), the bit range the waveform
declares for it (`range`, `"[31:16]"`, or `null` when the file states none)
and its width there (`recorded_width`); `width` is the design's width.
`value` is `"0x1f"`, `"x"`, `"z"`, or binary with `x` or `z` digits when
mixed (`"0b01xz"`), written from the recorded bits as they are: a recorded
width that differs from the design's is shown by the two widths, never padded
or cut. When there is no value, `value` is `"no-data"` and `missing` says why
(`no data: the waveform has no signal ...`, `the design has no signal ...`).

`open_waveform` ranks scope candidates by a recorded module type equal to
the top, then by how many top ports the scope records with the design's
width, then by how many of the top's ports, signals and instances it holds.
It chooses the best when no other ranks equal, also when a port is recorded
with another width than the design's: `values` gives both widths, and the
view names those ports when it opens the waveform. Otherwise `scope` is
`null` and the reader picks one for `set_scope`.

### `TraceStep`

```json
{
  "path": "soc.u_core.imem_addr", "time": 1200, "value": "0x14",
  "element": "comb",            // comb | register | input | port | constant | unknown
  "module": "core", "instance": "soc.u_core",
  "assignment": "core#7",
  "branch": [ { "expr": "stall", "value": "0x0", "taken": false,
                "source": { "file": "rtl/core.sv", "line": 30, "end_line": 30, "column": 9, "end_column": 14 } } ],
  "source": { "file": "rtl/core.sv", "line": 31 },
  "inputs": [ { "path": "soc.u_core.pc_q", "time": 1200, "value": "0x14" } ],
  "load": { "edge_time": 1100, "enable": "0x1", "reset": false },
  "held": { "edge_time": 1150, "branch": [ { "expr": "en", "value": "0x0", "taken": false } ],
            "inputs": [ { "path": "soc.u_core.en", "time": 1149, "value": "0x0" } ] },
  "reset": { "signal": "soc.rst_n", "value": "0x1", "active": "low", "kind": "async", "reset_value": "32'h0" },
  "notes": [ "rhs not evaluated: opaque expression" ],
  "span": { "file": "rtl/core.sv", "line": 31, "end_line": 31, "column": 30, "end_column": 38 },
  "unresolved": "parts",
  "candidates": [ { "assignment": "core#7", "bits": [3, 0], "source": { "file": "rtl/core.sv", "line": 31 } } ]
}
```

- `source` and `span` may carry `end_line`, `column` and `end_column`, as in
  the graph. `span` (left out when absent) is the exact range the step
  stands for when narrower than `source`: the selected side of a `?:`, or a
  port connection.
- `branch[].expr` is the guard as the RTL writes it, or `selector === item`
  for a `case` item, which the RTL writes as the item alone. `source` (left
  out when the graph has none) is the condition's `source` in the graph.
  `held.branch` entries carry both the same way.
- The tracer never invents a single cause. `unresolved` (left out when the
  step names one assignment) says why it names none, and `candidates` lists
  every candidate, sorted, each with `assignment` or `driver` (a child
  output port's path), `bits` when it writes part of the signal, and
  `source`:
  - `ambiguous`: a condition is x or not evaluated, or an index selects the
    bits written.
  - `parts`: the value comes from several assignments, or from one that
    writes only some bits. Each candidate is certain, and `bits` are those no
    later assignment overrides; an assignment overridden in every bit is not
    listed, and one left with two ranges is listed once for each. A note
    names the bits nothing writes.
  - `not-run`: Circus does not trace the step. Several drivers (continuous
    assignments, child outputs) or several clocked processes write the
    signal; the block that writes it runs on several events, or on one
    Circus does not evaluate; the waveform has no data for the clock; or no
    combinational assignment applies now, so the value is held as in a
    latch. A `not-run` register step has no `load` and no `inputs`.

- `comb`: `inputs` are the taken assignment's sources at the same time. When
  no single assignment is certain, `assignment` is left out, `inputs` are the
  sources of every candidate and `source` is the first candidate's line;
  `unresolved` and `candidates` say why and list them.
- `register`: `load` is the one event that certainly loaded the whole value;
  it is `null` in every other case, so a reader may call it "the load".
  `load_candidates` (left out when empty, and whenever `load` is present)
  then lists the events that may have loaded it:
  `{ "event": "posedge clk", "signal": "soc.clk", "edge_time": 1100, "bits": [[3, 0]] }`.
  `edge_time` is the latest occurrence at or before `time`, left out when the
  waveform does not show it or Circus does not evaluate the event. `bits` are
  the bits certainly loaded then, left out when nothing is certain. One
  candidate with an `ambiguous` step is an edge that may or may not have
  loaded the register; its `inputs` are valued just before that edge.
- `load.edge_time` is the active clock edge that last changed or
  loaded the value at or before `time`; `inputs` are the sources of the
  assignment taken at that edge, valued just before the edge; `load.reset` is
  true when the reset branch applied. `held` (left out when absent) names the
  latest active edge after that load at which no assignment applied: every
  condition guarding the register's assignments and their sources, valued just
  before that edge. It answers why the register did not load.
- `port`: crossing an instance boundary; `inputs` holds the one signal on the
  other side (parent connection or child port). `source` is the port
  connection's line, not the instance header.
- `input`: a top-level input driven by the testbench; the trace ends.
- `path` names a signal inside a generate block with the block's dotted name
  (`soc.u_alu.datapath.stages`); the longest instance name that matches a
  prefix is the instance. A one-element unpacked array recorded as its
  element (`stages[0]`) is read as the signal itself.

## Sketch

The structured model of a text page (`circus_core::diagram::sketch`, JSON
Schema `schemas/circus-sketch.schema.json`), used to read and write draw.io
text pages without duplicating the text-page grammar.

```json
{
  "page": "pipe",
  "blocks": [
    {
      "id": "producer",
      "kind": "module",
      "module": "producer",
      "instance": "u_producer",
      "geom": { "x": 40.0, "y": 60.0, "w": 160.0, "h": 100.0 },
      "description": []
    },
    {
      "id": "filter",
      "kind": "module",
      "module": "filter",
      "instance": "u_filter",
      "geom": { "x": 400.0, "y": 60.0, "w": 160.0, "h": 100.0 },
      "description": ["Passes even bytes"]
    },
    {
      "id": "total",
      "kind": "output",
      "name": "total",
      "width": 16,
      "geom": { "x": 1080.0, "y": 90.0, "w": 200.0, "h": 40.0 },
      "description": []
    }
  ],
  "wires": [
    {
      "id": "e_raw",
      "source": "producer",
      "target": "filter",
      "carries": { "type": "interface", "interface": "stream", "from": "out", "to": "in" },
      "points": []
    },
    {
      "id": "e_total",
      "source": "consumer",
      "target": "total",
      "carries": { "type": "pin", "port": null },
      "points": []
    }
  ],
  "notes": []
}
```

- `blocks[]` flattens `BlockKind` (tagged by `kind`):
  - `module` and `sync`: `{ "kind": "module"|"sync", "module": "...", "instance": "..." }`.
    `instance` is always explicit in the model and written short when it equals
    `u_<module>`. `description` holds note lines after the first line of the box.
  - `input` and `output`: `{ "kind": "input"|"output", "name": "...", "width": 8 }`.
  - `omit`: `{ "kind": "omit", "names": ["u_dbg"], "reason": "..." }`.
  - `interface`: `{ "kind": "interface", "iface": <InterfaceType> }` (legacy
    `interface` box on a text page).
- `wires[].carries` (tagged by `type`):
  - `interface`: `{ "type": "interface", "interface": "stream", "from": "out", "to": "in" }`.
  - `signal`: `{ "type": "signal", "width": 8, "from": "a", "to": "b" }`.
  - `pin`: `{ "type": "pin", "port": null|"done" }` on connectors to or from an
    `input` or `output` box.
- `notes[]`: `{ "id": "...", "text": "...", "geom": { "x", "y", "w", "h" } }`
  for plain text boxes that start with no keyword.
