# Viewer

The page `circus view` writes: plain JavaScript modules and CSS, joined into
one HTML file that opens from disk with no network.

| Path | Holds |
| --- | --- |
| `src/index.html` | The page, with placeholders for the styles, the script, the view bundle, a waveform, the engine and its glue |
| `src/app.js` | Page list, stepper, values, findings, tracing |
| `src/diagram.js` | Draws one page from the intent model geometry and places its value tags, badges and finding marks |
| `src/model.js` | The bundle indexed: instances, pages, which signals each element shows |
| `src/engine.js` | Wrapper over the WebAssembly `Session` (docs/contracts.md) |
| `src/main-wasm.js`, `src/main-mock.js` | Entry points over the real engine and the mock |
| `mock/` | A hand-made bundle and a `Session` stand-in that plays a fixed run |
| `test/` | Page builder, end-to-end test and screenshots over the real engine |
| `build.mjs` | Joins the modules and writes `dist/` |

## Values on the diagram

`diagram.js` gives each value one fixed place, so stepping never moves it:

- A wire's value sits beside the wire. Wires of one signal that leave a block
  at the same point show it once.
- A value with no room beside its wire moves to the nearest free space, with a
  dotted leader and a dot on the wire. A leader crosses no other leader,
  label or unrelated wire as long as a place without one exists.
- A label that the diagram's author left on a wire gets an opaque plate of the
  page colour, so the wire does not run through the text.

A click on a value traces it at the time the diagram shows: the run cursor, or
the selected trace step's time. The run cursor does not move.

## Build

```sh
node viewer/build.mjs          # dist/template.html and dist/mock.html
scripts/build-view.sh          # also the engine: dist/circus_wasm_bg.wasm, dist/circus_wasm.js
```

`dist/mock.html` runs without the engine. Open it, then open any file as the
waveform: the mock ignores the bytes and plays its own run of a small SoC whose
fetch runs past the end of its ROM, so X values reach the PC from cycle 12.

`circus view` fills `dist/template.html` with the bundle, the engine and an
optional waveform. Set `CIRCUS_VIEW_DIST` to read these files from another
directory.

## Tests

```sh
scripts/test-view.sh
```

Builds the view and the CLI, simulates minisoc clean and with the bugs
`alu-op`, `reset-polarity` and `swapped-bundle`, and spectrum-soc clean and
with `forward-ex-disconnected`, `ex-reset-polarity` and `cdc-bridge-bypassed`,
writes one page per run and drives them in headless Chrome (`test/e2e.py`)
through their visible controls:

- every page renders with its labels inside their blocks; the cycle steps by
  button and arrow key with values matching the engine;
- the findings panel lists and highlights the swapped-bundle edges, a canvas
  mark selects its finding, and the not-checked list and the per-rule
  not-applicable counts are collapsed;
- opening a refused file keeps the run; a waveform whose scope matches
  nothing (`test/fixtures/wrong-scope.vcd`), or whose scope choice is
  cancelled (`ambiguous.vcd`), leaves no value, time or trace of the
  previous run;
- values name the waveform's own bit range (`range.vcd`), a width mismatch
  is marked, x and z in a vector are styled (`sparse.vcd`);
- a click on any value, and the Trace button of any bundle or block member,
  opens the step with the value and time it showed, at the run cursor and at
  an earlier trace step;
- a value's open tooltip follows the value while the run steps, and closes
  with it;
- a register that no edge certainly loaded whole (`test/fixtures/edges/`)
  lists its candidate edges and shows no load; sources are sampled just before
  the only candidate; guards and statements after non-ASCII text are marked
  exactly;
- wrapped source keeps the selected line in view and the panel's width; a
  guard names the recorded signals it reads; without a waveform the hint to
  open one covers no part of the diagram;
- a bundle tag lists its members; an edge the RTL does not connect is never
  lit;
- a trace from `gpio_out` that follows the inputs differing from the clean
  run ends at each minisoc bug's seeded line, with the diagram at the
  selected step's time; history back, forward and jump; inspecting a signal
  at another time;
- the spectrum-soc walks reach their documented lines with the step-back
  buttons and the time field only; changing the clock keeps the time;
- Space, Enter and arrow keys, focus kept across cycles, one-click open, and
  collapsible, resizable panels at 1280x800.

It prints the step count per bug and exits non-zero on any failure or page
error.

It then runs the layout test (`test/layout.py`) over the minisoc pages and the
spectrum-soc pages (clean and `cdc-bridge-bypassed`, which needs Verilator).
On every diagram page, at 1600x940 and 1280x800, at several cycles, after a
step back, with a trace active and after a reload, it checks that value tags,
badges and finding marks overlap no other overlay, block, label or wire of
another signal; that no wire strikes through a label; that a value away from
its wire has a leader, which crosses no other leader, label or unrelated wire;
that every wire ends on its block's drawn outline; that
everything drawn lies inside the page's extent; that a click on each value
traces that value (a value that stands for a bundle opens its member list,
whose Trace button traces it); and that values stay at the same place. It first draws
each of these mistakes into a page and expects its check to report it.
A value with no place on the diagram fails the test, and so does authored
draw.io geometry with blocks that overlap, wires through blocks that are not
their ends, or wire ends off the outline. A wire that crosses a pipeline bar
straight, with the flow, shows a register boundary: it is counted as a bar
crossing and is not a mistake. Labels on other wires or blocks are only listed:

```text
spectrum-soc diagrams/core.drawio#datapath
  viewer-created: overlay/overlay 0, overlay/shape 0, overlay/wire 0, overlay/label 0, label/wire 0, leader 0, wire end 0, extent 0, click 0; values only in the inspector: 0; values on a leader: 1
  authored: block/block 0, wire through block 0, bar crossing 5, authored wire end 0, label 0
```

Set `PYTHON` to an interpreter with Playwright for Python. The tests use
Google Chrome; set `CIRCUS_BROWSER_CHANNEL=` (empty) to use Playwright's own
Chromium instead.

## Screenshots

```sh
viewer/test/pages.sh /tmp/pages
python3 viewer/test/screenshots.py /tmp/pages screenshots
```

`test/pages.sh OUT_DIR` writes the minisoc pages; `test/screenshots.py
PAGES_DIR OUT_DIR` writes the shots listed in `screenshots/README.md`
(`--viewport 1280x800` for a laptop-sized window). With
`--example spectrum-soc` on both, they write the spectrum-soc pages (clean and
three bugs) and the spectrum-soc shots.
