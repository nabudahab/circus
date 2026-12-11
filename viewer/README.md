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
`alu-op`, `reset-polarity` and `swapped-bundle`, writes one page per run and
drives them in headless Chrome (`test/e2e.py`): every page renders with its
labels inside their blocks, the cycle steps by button and arrow key with
values matching the engine, the findings panel lists and highlights the
swapped-bundle edges, and a trace from `gpio_out` that follows the inputs
differing from the clean run ends at each bug's seeded line. It prints the
step count per bug and exits non-zero on any failure or page error. Set
`PYTHON` to an interpreter with Playwright for Python; the test uses Google
Chrome.

## Screenshots

```sh
viewer/test/pages.sh /tmp/pages
python3 viewer/test/screenshots.py /tmp/pages screenshots
```

`test/pages.sh OUT_DIR` writes the minisoc pages; `test/screenshots.py
PAGES_DIR OUT_DIR` writes the shots listed in `screenshots/README.md`. With
`--example spectrum-soc` on both, they write the spectrum-soc pages (clean and
three bugs) and the spectrum-soc shots.
