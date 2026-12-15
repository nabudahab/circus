# Circus engineering standards

Circus compares functional block diagrams of an RTL design with the RTL itself
and places simulation values on those diagrams. Readers are RTL designers
debugging their own designs.

## Start here

Read `README.md`, then `docs/foundation.md` (objectives, architecture,
composition, plan) and `docs/research.md` (sources). The foundation is a
proposal: decisions marked provisional wait on its prototypes. Nothing is
implemented until the code and tests say so.

## Design rules

- A diagram is the designer's statement of intent. Never edit a diagram or RTL
  to make them agree; report a finding. A draft generated from RTL, and RTL
  scaffolded from a diagram, belong to the user once written; `draft` and
  `scaffold` never overwrite a file.
- Circus finds bugs by tracing a run, not by judging values. Every trace step
  names the element, its inputs or load edge, the taken branch and the RTL
  source line. Findings are static diagram-versus-RTL disagreements only.
- Every shown value names its waveform signal, bit range and time. Show missing
  data as missing. Report a check or trace step that could not run as not run,
  never as passed.
- Each choice has one owner (see the table in `docs/foundation.md` section 9).
  The manifest owns the design; each draw.io page owns its module, level,
  elements, omissions and layout; the view and commands own the waveform, scope
  and output.
  Derive everything else (clocks, enables, bit ranges, drill-down links) from
  the RTL.
- Diagrams are draw.io files. The desktop app (`app/`) edits a one-page text
  page as boxes and wires and saves it through the engine
  (`circus_core::diagram::sketch`); every other page is drawn in draw.io. Apart
  from that save, the engine reads draw.io XML itself and never rewrites a
  diagram file. An interface type has one definition: a SystemVerilog
  `interface` in the design sources (`docs/text-pages.md`), which the app
  reads and writes through `circus_core::bind::sv_iface`. Meaning comes from shape data
  (`kind`, `rtl`, `module`, `reason`), or on a text page from the text
  (`docs/text-pages.md`), never from shape appearance. A page uses one or the
  other, and text is turned into shape data before any other rule runs.
- Both levels use the same data keys; the level decides what a binding means.
  Add a key or rule to both levels or state why it applies to one.
- Reject unknown keys, illegal kind/level combinations and ambiguous scopes
  before elaboration, naming the legal alternatives. Distinguish domain limits
  (a two-state waveform has no X) from implementation limits.
- The engine is one Rust crate built natively and as WebAssembly. Only the
  elaborator is native-only; keep every other component free of native-only
  dependencies so the view can run it.
- The implementation graph and the bound model are versioned JSON contracts.
  Change a contract with its schema, fixtures and version together.
- Do not add options, plugin points or frontends for hypothetical needs.

## Engineering rules

- Findings, traces and layout are deterministic: sort by stable keys, never by hash
  order or time.
- Inputs are read-only. Test fixtures are small, tracked RTL and waveforms;
  generated output stays out of tracked files. Two exceptions are tracked on
  purpose: the curated screenshots under `screenshots/` (retake them with
  `viewer/test/screenshots.py` when the view changes; `screenshots/README.md`
  lists the scenes) and the JSON Schemas under `schemas/` (rewritten by the
  schema test, `docs/contracts.md`).
- Code is formatted with `cargo fmt` (`rustfmt.toml`); `cargo fmt --check`,
  `cargo clippy --workspace --all-targets` and `cargo test --workspace` pass
  before a commit.
- Every finding rule has a passing case and a case that reintroduces the
  mistake it catches.
- Preserve existing workspace changes. Name branches for the feature, such as
  `feat/system-check`.
- Do not add tool or agent attribution to commits or pull requests: no
  `Co-Authored-By:` trailers or generated-by lines.

## Documentation

Write for an RTL designer who knows a shell and has never used Circus. Use
short present-tense sentences and one name per concept (the terms table in
`docs/foundation.md`). Task guides state the outcome, then complete inputs,
commands and expected output. Describe unimplemented behavior only in
`docs/foundation.md` until it ships. Update guides with the behavior they
describe.
