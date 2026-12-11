// Entry point of the page `circus view` writes: load the embedded
// wasm-bindgen glue and engine, then start the viewer over the bundle.

import { start, base64Bytes } from './app.js';

async function boot() {
  const glue = document.getElementById('circus-glue');
  const wasm = document.getElementById('circus-wasm');
  if (!glue || !wasm || !glue.textContent.trim() || glue.textContent.trim().startsWith('@@')) {
    throw new Error('this page holds no Circus engine');
  }
  // The glue is an ES module, embedded as base64; a data: URL imports it from
  // file:// with no network.
  const source = new TextDecoder().decode(base64Bytes(glue.textContent));
  const mod = await import('data:text/javascript;charset=utf-8,' + encodeURIComponent(source));
  mod.initSync({ module: base64Bytes(wasm.textContent) });
  start(mod.Session);
}

boot().catch((e) => {
  document.body.textContent = 'Circus view: the engine failed to start: ' + (e && e.message ? e.message : String(e));
});
