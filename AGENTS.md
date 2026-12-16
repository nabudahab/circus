# Circus engineering standards

Circus is a native **C++20 + Qt6** desktop application (`circus-qt/`) that
compares functional block diagrams (`.circus.json`) with SystemVerilog RTL and
places cycle-by-cycle simulation values on those diagrams. Readers are RTL
designers debugging their own designs.

## Start here

Read `README.md` and `circus-qt/README.md` for prerequisites, architecture,
and the file-by-file codebase map.

## Design rules

- A diagram is the designer's statement of intent. Never edit a diagram or RTL
  to make them agree; report a finding. Generated RTL (`RtlGenerator`) belongs
  to the user once written and never overwrites existing files unless explicitly
  requested.
- Every shown value names its waveform signal, bit range, and time. Show missing
  data as missing (`—`), and 4-state `x`/`z` accurately.
- Core logic (`circus-qt/src/core/`) stays completely free of Qt dependencies so
  it compiles and tests independently as `libcircus_core`. UI code lives in
  `circus-qt/src/ui/` (`libcircus_ui` + `circus-qt`).
- Keep C++20/Qt6 code clear and readable with brief purpose comments above
  non-obvious functions and edge cases. Avoid unnecessary template metaprogramming
  or speculative plugin abstractions.

## Engineering rules

- Findings, layout, and generated RTL are deterministic: sort by stable keys,
  never by pointer address or hash order.
- Inputs are read-only. Test fixtures under `examples/` are small, tracked RTL
  and diagrams; generated output and `.vcd` waveforms stay out of tracked files.
- All targets must build with zero warnings under `-Wall -Wextra -Wpedantic`
  and pass `ctest --test-dir circus-qt/build --output-on-failure` before a commit:
  - `circus_core_tests` (`circus-qt/tests/test_core.cpp`)
  - `circus_ui_tests` (`circus-qt/tests/test_ui.cpp`)
- Every finding rule in `MismatchChecker` has a passing case and a case that
  reintroduces the mistake it catches.
- Preserve existing workspace changes. Name feature branches descriptively
  (e.g., `feat/fsm-generator`).
- Do not add tool or agent attribution to commits or pull requests: no
  `Co-Authored-By:` trailers or generated-by lines.
