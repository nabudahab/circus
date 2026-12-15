# Circus desktop

The desktop app draws a system page as boxes and wires, generates its
SystemVerilog, simulates it with Verilator and opens the run, in one window.

- **Boxes:** modules, registered modules, input and output pins of the top
  module, and notes. Double-click the canvas to add a module, or drag one from
  the Add panel.
- **Wires:** drag from a block's ● handle onto another block. Click a wire to
  name it, set its width, or make it carry an interface.
- **Interfaces:** an interface is a SystemVerilog `interface` in the design
  sources, such as `rtl/stream.sv`. The app shows it as two modports with an
  arrow per signal, beside its SystemVerilog. Edit either side and the other
  follows; Save writes the `interface ... endinterface` text back into its file
  and leaves the rest of the file as it was.
- **Buttons:** Save writes the page; Generate RTL runs `circus scaffold`; Check
  runs `circus check` and lists findings under Problems; Run runs `circus run`
  and opens the run in its own window.

The drawing is a draw.io text page (`docs/text-pages.md`), written by the
engine, so `circus check`, `circus run` and draw.io read the same file. While
you draw, the engine reads the page after every change and lists what it
rejects under Problems.

## Run it

```sh
cd app
cargo build
CIRCUS_BIN=../target/debug/circus target/debug/circus-app ../examples/pipe
```

The argument is a project directory (holding `circus.toml`); without one, use
Open or New. The app runs the `circus` command named by `CIRCUS_BIN`, else the
one beside the app, else the one on `PATH`. `slang` and `verilator` must be on
`PATH`, and `circus run` needs `viewer/dist` (`scripts/build-view.sh`) or
`CIRCUS_VIEW_DIST`.

## Build

The app is a [Tauri 2](https://v2.tauri.app) program and builds on its own,
outside the Cargo workspace. It needs Rust 1.93 or newer and the system webview:

- **Linux:** WebKitGTK 4.1 and its development files:
  `sudo apt install libwebkit2gtk-4.1-dev libxdo-dev libssl-dev build-essential file`
  (Ubuntu 24.04).
- **Windows:** WebView2, included in Windows 10 and 11.
- **macOS:** nothing beyond Xcode's command-line tools.

## Develop the window in a browser

`ui/` is plain HTML, CSS and JavaScript modules with no build step. Served over
HTTP outside the app, the page uses `ui/mock.js`, an in-memory copy of the pipe
example, instead of the engine:

```sh
python3 -m http.server -d app 8000   # then open http://localhost:8000/ui/index.html
```

## Not yet

- Generate RTL starts a new design only. Once the design has RTL, add new
  blocks to it by hand and use Check to find what the RTL lacks.
- The app edits files with one text page. Files with several pages, and pages
  drawn with shape data, open in draw.io.
- Parameterized widths (`[W-1:0]`), structs and enums as signal types, and
  interfaces with parameters are edited as text only.
