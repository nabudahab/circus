#!/usr/bin/env bash
# Builds what `circus view` embeds in its page, into viewer/dist/:
#   template.html          the viewer page with placeholders (viewer/build.mjs)
#   circus_wasm_bg.wasm    the engine
#   circus_wasm.js         its wasm-bindgen glue (--target web)
#   mock.html              the viewer over the mock engine, for development
# Needs: cargo with the wasm32-unknown-unknown target, wasm-bindgen-cli 0.2.100
# (the version pinned for the wasm-bindgen crate) and node.
set -euo pipefail
cd "$(dirname "$0")/.."

want=0.2.100
have=$(wasm-bindgen --version 2>/dev/null | awk '{print $2}') || true
if [ "$have" != "$want" ]; then
  echo "build-view.sh: wasm-bindgen $want is required (found: ${have:-none}); cargo install wasm-bindgen-cli --version $want" >&2
  exit 1
fi

cargo build -p circus-wasm --release --target wasm32-unknown-unknown
out=target/wasm-bindgen
rm -rf "$out"
wasm-bindgen --target web --out-dir "$out" --out-name circus_wasm \
  target/wasm32-unknown-unknown/release/circus_wasm.wasm
node viewer/build.mjs --wasm-dir "$out" --out-dir viewer/dist
