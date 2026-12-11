#!/usr/bin/env node
// Builds the view page: inlines the viewer's ES modules and styles into one
// HTML file that works from file:// with no network.
//
//   node viewer/build.mjs [--wasm-dir DIR] [--out-dir DIR]
//
// Writes, in --out-dir (default viewer/dist):
//   template.html  the page with four placeholders left for `circus view`:
//                  @@CIRCUS_BUNDLE@@  the view bundle JSON (`<` written as <)
//                  @@CIRCUS_WAVE@@    {"name","scope","data"} JSON or empty
//                  @@CIRCUS_WASM@@    circus_wasm_bg.wasm, base64
//                  @@CIRCUS_GLUE@@    circus_wasm.js (wasm-bindgen --target web), base64
//   mock.html      the page over the mock bundle and mock session, for
//                  developing the viewer without the engine
// With --wasm-dir (the wasm-bindgen output directory), also copies
// circus_wasm_bg.wasm and circus_wasm.js into --out-dir, where `circus view`
// reads them.
//
// No npm dependencies: the modules are joined in dependency order, each in its
// own function scope, with imports rewritten to reads of the exporter's object.

import { readFileSync, writeFileSync, mkdirSync, copyFileSync, existsSync } from 'node:fs';
import { dirname, join, resolve, relative } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const here = dirname(fileURLToPath(import.meta.url));
const args = process.argv.slice(2);
const opt = (name) => {
  const i = args.indexOf(name);
  if (i < 0) return null;
  if (!args[i + 1]) fail(`${name} needs a value`);
  return args[i + 1];
};
for (const a of args) {
  if (a.startsWith('--') && !['--wasm-dir', '--out-dir'].includes(a)) fail(`unknown option ${a}; options are --wasm-dir DIR and --out-dir DIR`);
}
const outDir = resolve(opt('--out-dir') || join(here, 'dist'));
const wasmDir = opt('--wasm-dir');

function fail(msg) {
  console.error('build.mjs: ' + msg);
  process.exit(1);
}

const IMPORT = /^import\s*\{([^}]*)\}\s*from\s*'([^']+)';\s*$/;
const EXPORT = /^export\s+(?:async\s+)?(function|class|const|let)\s+([A-Za-z_$][\w$]*)/;

// Joins an entry module and everything it imports into one script.
function bundleModules(entry) {
  const order = [];
  const seen = new Map();
  const visit = (file, stack) => {
    if (seen.has(file)) return seen.get(file);
    if (stack.includes(file)) fail(`import cycle: ${[...stack, file].map((f) => relative(here, f)).join(' -> ')}`);
    const id = '__m' + seen.size;
    const mod = { file, id, exports: [], body: [] };
    seen.set(file, mod);
    const lines = readFileSync(file, 'utf8').split('\n');
    for (const line of lines) {
      const im = IMPORT.exec(line);
      if (im) {
        const dep = visit(resolve(dirname(file), im[2]), [...stack, file]);
        const names = im[1].split(',').map((s) => s.trim()).filter(Boolean);
        for (const n of names) {
          const name = n.split(/\s+as\s+/)[0];
          if (!dep.exports.includes(name)) fail(`${relative(here, file)} imports ${name}, which ${relative(here, dep.file)} does not export`);
        }
        names.forEach((n, i) => { names[i] = n.replace(/\s+as\s+/, ': '); });
        mod.body.push(`const { ${names.join(', ')} } = ${dep.id};`);
        continue;
      }
      if (/^\s*import\s/.test(line) || /^export\s*\{/.test(line) || /^export\s+default/.test(line)) {
        fail(`${relative(here, file)}: unsupported module syntax: ${line.trim()}`);
      }
      const ex = EXPORT.exec(line);
      if (ex) {
        mod.exports.push(ex[2]);
        mod.body.push(line.replace(/^export\s+/, ''));
      } else mod.body.push(line);
    }
    order.push(mod);
    return mod;
  };
  visit(resolve(entry), []);
  return order.map((m) => [
    `// ---- ${relative(here, m.file)}`,
    `const ${m.id} = (() => {`,
    m.body.join('\n'),
    `return { ${m.exports.join(', ')} };`,
    '})();',
  ].join('\n')).join('\n');
}

// Replaces one marker exactly once; a function replacement keeps `$` literal.
function fill(text, marker, value) {
  const at = text.indexOf(marker);
  if (at < 0 || text.indexOf(marker, at + 1) >= 0) fail(`template must hold ${marker} exactly once`);
  return text.slice(0, at) + value + text.slice(at + marker.length);
}

function checkInline(name, text) {
  if (/<\/script/i.test(text)) fail(`${name} contains "</script", which would end the inline script early`);
  if (/<!--/.test(text)) fail(`${name} contains "<!--", which changes how the inline script is parsed`);
}

function page(entry) {
  const css = readFileSync(join(here, 'src/styles.css'), 'utf8');
  const js = bundleModules(join(here, entry));
  checkInline(entry, js);
  if (/<\/style/i.test(css)) fail('styles.css contains "</style"');
  let html = readFileSync(join(here, 'src/index.html'), 'utf8');
  html = fill(html, '/*@@CIRCUS_STYLES@@*/', css);
  html = fill(html, '/*@@CIRCUS_SCRIPT@@*/', js);
  return html;
}

// JSON safe inside a <script> element: no `<` survives.
export function scriptJson(value) {
  return JSON.stringify(value).replace(/</g, '\\u003c');
}

mkdirSync(outDir, { recursive: true });

const template = page('src/main-wasm.js');
writeFileSync(join(outDir, 'template.html'), template);

const { bundle } = await import(pathToFileURL(join(here, 'mock/bundle.mjs')).href);
let mock = page('src/main-mock.js');
mock = fill(mock, '@@CIRCUS_BUNDLE@@', scriptJson(bundle));
mock = fill(mock, '@@CIRCUS_WAVE@@', '');
mock = fill(mock, '@@CIRCUS_WASM@@', '');
mock = fill(mock, '@@CIRCUS_GLUE@@', '');
writeFileSync(join(outDir, 'mock.html'), mock);

const wrote = ['template.html', 'mock.html'];
if (wasmDir) {
  for (const f of ['circus_wasm_bg.wasm', 'circus_wasm.js']) {
    const from = join(resolve(wasmDir), f);
    if (!existsSync(from)) fail(`${from} not found; run wasm-bindgen --target web --out-dir ${wasmDir} first`);
    copyFileSync(from, join(outDir, f));
    wrote.push(f);
  }
}
console.log(`wrote ${wrote.map((f) => relative(process.cwd(), join(outDir, f))).join(', ')}`);
