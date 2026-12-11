# Viewer

The page `circus view` writes: plain JavaScript modules and CSS, joined into
one HTML file that opens from disk with no network.

| Path | Holds |
| --- | --- |
| `src/index.html` | The page, with placeholders for the styles, the script, the view bundle, a waveform, the engine and its glue |
| `src/app.js` | Page list, stepper, values, findings, tracing |
| `src/diagram.js` | Draws one page from the intent model geometry, by `kind` |
| `src/model.js` | The bundle indexed: instances, pages, which signals each element shows |
| `src/engine.js` | Wrapper over the WebAssembly `Session` (docs/contracts.md) |
| `src/main-wasm.js`, `src/main-mock.js` | Entry points over the real engine and the mock |
| `mock/` | A hand-made bundle and a `Session` stand-in that plays a fixed run |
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

## Screenshots

```sh
python3 viewer/mock/screenshots.py viewer/dist/mock.html screenshots/mock
```

Needs Playwright for Python with Chromium.
