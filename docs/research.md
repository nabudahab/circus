# Research survey

Sources behind [foundation.md](foundation.md). Each entry says what it changes
about the design. Claims are as reported by the source; none has been
reproduced for Circus yet.

## Reading list, in priority order

1. **Schulze, Spönemann, von Hanxleden. "Drawing layered graphs with port
   constraints." Journal of Visual Languages and Computing, 2014.**
   [doi:10.1016/j.jvlc.2013.11.005](https://doi.org/10.1016/j.jvlc.2013.11.005),
   [preprint](https://rtsys.informatik.uni-kiel.de/~biblio/downloads/papers/jvlc13.pdf).
   Extends Sugiyama-style layered layout with port constraints for data-flow
   diagrams; the basis of ELK Layered and elkjs. *Changes:* draft layout is
   layered in the same way, with fixed port sides (inputs left, outputs
   right) and one pin per connection; it is Circus's own code, not ELK. P2
   would test whether partly pinned layouts stay stable.
2. **Klemmer, Große. "WAL: A Novel Waveform Analysis Language for Advanced
   Design Understanding and Debugging." ASP-DAC 2022, 358–364.**
   [paper](https://ics.jku.at/files/2022ASPDAC_WAL.pdf),
   [code](https://github.com/ics-jku/wal). Treats waveforms as data queried by
   a language; case studies extract AXI throughput and RISC-V pipeline
   instruction flow. *Changes:* Circus does not assert on waveforms, but WAL
   shows that per-cycle views such as pipeline occupancy can be computed from
   bound signals; a candidate overlay for the view, not planned.
3. **Ma, Zuo, Loughlin, Zhang, Quinn, Kasikci. "Debugging in the Brave New
   World of Reconfigurable Hardware." ASPLOS 2022.**
   [doi:10.1145/3503222.3507701](https://doi.org/10.1145/3503222.3507701),
   [dataset](https://zenodo.org/record/5829937). A study of FPGA design bugs
   with tools for data-loss localization; ships 13 reproducible bugs.
   *Changes:* candidate corpus for P4; data loss is a case the trace must
   follow across interfaces.
4. **Ahmad, Huang, Weimer. "CirFix: Automatically Repairing Defects in Hardware
   Design Code." ASPLOS 2022.**
   [paper](https://par.nsf.gov/servlets/purl/10384022),
   [benchmark](https://github.com/hammad-a/verilog_repair). 32 defect scenarios
   in 11 open Verilog projects, transplanted by hardware engineers from bugs
   they had seen. *Changes:* the seeded-bug corpus for P4 and the
   bug-legibility objective.
5. **Zhang, Asgar, Horowitz. "Bringing Source-Level Debugging Frameworks to
   Hardware Generators." DAC 2022, 1171–1176.**
   [arXiv:2203.05742](https://arxiv.org/abs/2203.05742),
   [code](https://github.com/Kuree/hgdb). Maps simulation state back to
   generator source through a symbol table, on commercial simulators and trace
   files. *Changes:* supports binding through an explicit name table rather
   than guessing; a later frontend for Chisel or other generators would bind
   through such a table.
6. **Surfer waveform viewer.** Springer chapter
   [doi:10.1007/978-3-031-98685-7_19](https://link.springer.com/chapter/10.1007/978-3-031-98685-7_19)
   (Skarman, Klemmer, Große, Gustafsson and others),
   [Zenodo release](https://zenodo.org/records/10653541). An embeddable viewer
   in Rust that runs natively and on the web, with translators that decode
   semantic values from bit vectors. Its web build runs as WebAssembly and can
   be embedded in a page as an iframe controlled by postMessage.
   *Changes:* evidence that a Rust waveform engine runs well in the browser;
   Circus can embed Surfer beside a diagram for raw waveforms instead of
   becoming a waveform viewer.
7. **wellen** ([crate](https://docs.rs/crate/wellen/latest),
   [pywellen](https://pypi.org/project/pywellen/)), by Kevin Laeufer.
   Reads VCD, FST and GHW into one hierarchy model, optimized for loading a
   subset of signals; BSD-3-Clause. *Changes:* the value source of the Rust
   engine; loading only signals in view or on a trace keeps large runs
   tractable in the browser.
8. **IEEE 1685-2022 (IP-XACT).** [standard](https://standards.ieee.org/ieee/1685/10583),
   [Accellera user guide](https://ovi.org/images/downloads/standards/ip-xact/IPXACT-2022_user_guide.pdf).
   Standard metadata for components, bus interfaces with port maps, and design
   connections. *Changes:* the system-level model (instances, bundles, typed
   connections) follows IP-XACT's concepts so its files can be imported.

## Elaboration frontends

| Tool | What it provides | Relevance |
| --- | --- | --- |
| [slang](https://github.com/MikePopoloski/slang) (MIT) | Full SystemVerilog parsing, type checking and elaboration; `--ast-json` dumps the elaborated AST, optionally with source file and line | Exact source names, assignment conditions and source spans for tracing; Circus converts the JSON to its graph in Rust. P1 candidate |
| [slang-netlist](https://github.com/jameshanlon/slang-netlist) | A netlist of signals and their dependencies built on slang | May supply the dataflow graph directly. P1 candidate |
| [Yosys](https://yosyshq.net/yosys/) with [yosys-slang](https://github.com/povik/yosys-slang) (ISC) | `read_slang` elaborates synthesizable SV; after `proc`, `write_json` gives registers as `$dff`-family cells with clock, enable and reset, and muxes as `$mux` cells | Registers and resets come for free; optimization can rename or remove signals and drop source conditions. P1 candidate |
| [Verilator](https://veripool.org/guide/latest/exe_verilator.html) `--json-only` | Writes its AST as `.tree.json`; `--xml-only` is deprecated in its favor | Names match Verilator waveforms; the AST format is tool-internal. P1 candidate |
| [sv-parser](https://github.com/dalance/sv-parser) | SystemVerilog parser in Rust | Parses but does not elaborate, so it cannot resolve parameters, generates or hierarchy. Not a candidate |

## Diagram editors

| Editor | Format | Fit |
| --- | --- | --- |
| [draw.io](https://www.drawio.com) (Apache-2.0) | [Documented XML](https://www.drawio.com/docs/reference/file-format/): pages of cells, connectors glued by id, [shape data](https://www.drawio.com/docs/manual/shapes/shape-data/) as attributes, page-level data, [custom shape libraries](https://www.drawio.com/docs/reference/format-custom-shape-library); editable `.drawio.svg`; desktop, web and a VS Code extension; [embed mode](https://www.drawio.com/docs/reference/embed-mode/) and a read-only viewer | Chosen: carries kinds and bindings as data, edges as glued connectors, one diagram per page |
| [Excalidraw](https://github.com/excalidraw/excalidraw) (MIT) | JSON; elements carry custom data; arrows bind to shapes | Hand-drawn look by default; one canvas per file; no ports or containers in the hardware sense |
| yEd | GraphML with custom data keys | Good automatic layout, but the editor is closed source |
| [Kactus2](https://github.com/kactus2/kactus2dev) (GPL) | IP-XACT | Native system-level design with bus interfaces, but no register level and a heavy desktop tool |
| Own editor (for example on React Flow) | Circus-defined | Full control at the cost of building and maintaining an editor; possible later because intent lives in the file, not the editor |
## Schematic generation and value annotation

| Tool | What it does | What Circus takes from it |
| --- | --- | --- |
| [netlistsvg](https://github.com/nturley/netlistsvg) | SVG schematic of one module from Yosys JSON, laid out with elkjs; accepts non-Yosys JSON too | Considered for drafts, not used; evidence that full netlists read poorly at architecture scale |
| [DigitalJS](https://github.com/tilk/digitaljs) (Materzok, CSERC 2019, [doi:10.1145/3375258.3375272](https://doi.org/10.1145/3375258.3375272)) | Simulates Yosys output in the browser and animates values on the schematic | Values on wires make behavior legible; but it runs its own simulator, not the user's |
| [d3-hwschematic](https://github.com/Nic30/d3-hwschematic) | Hierarchical ELK JSON schematics with expand-on-click and net highlighting | Drill-down and net highlighting as interaction patterns |
| Synopsys Verdi ([product page](https://www.synopsys.com/verification/debug/verdi.html)) | Schematic and source with active annotation of simulation values; driver tracing; temporal flow view combining time and structure for cause-and-effect tracing | The commercial baseline for Circus's trace, which follows the same cause-and-effect steps across the designer's own diagrams |

## Mismatch checking

No published tool was found that checks an architecture-level block diagram
against RTL. Two neighbours frame the gap:

- Layout-versus-schematic checking in physical design compares two independently
  authored representations of one circuit. Circus applies the same idea one
  level up.
- Recent work generates RTL from architectural text ([ArchCraft,
  arXiv:2511.06067](https://arxiv.org/abs/2511.06067)) or specifications from RTL
  ([SpecLoop, arXiv:2603.02895](https://arxiv.org/abs/2603.02895)). Both check
  consistency inside a generation loop rather than giving a designer a standing
  check against their own diagram.

Circus's structural rules are four questions any reviewer asks of a datapath
drawing: does each named signal exist, does each drawn wire connect its signals
within one cycle, does each block sit in the pipeline stage of its signals, and
is every unit drawn or deliberately left out. Each rule ships with a regression
test that reintroduces a known drawing mistake and expects the finding.

## Unknowns

- Name fidelity between each elaborator and Verilator or Icarus waveforms (P1).
- Where draw.io stores page data, and whether the view should render pages itself or embed draw.io's viewer (P2).
- Open time, memory and step latency of the WebAssembly engine on 10^7-cycle runs (P3).
- How many trace steps separate the first wrong output from the seeded defect
  in the CirFix and FPGA-study bugs (P4).
- Whether every elaborator candidate keeps assignment conditions and reset
  details, which the trace needs (P1).
