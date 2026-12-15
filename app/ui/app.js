// The editor window: project, page, selection, undo, and the commands
// (save, generate RTL, check, run). Meaning is the engine's: every change is
// validated by it, and every file is written by it.

import { call, inApp } from './bridge.js';
import { Canvas } from './canvas.js';
import { renderInspector } from './inspector.js';
import { editInterface, blankModel, roleOf } from './iface.js';
import { fromSketch, toSketch, History, uid, ids, snap, isInst, isPin, wireWidth, hue } from './model.js';

const $ = (s) => document.querySelector(s);
const esc = (s) => String(s ?? '').replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' })[c]);

const app = {
  project: null,
  file: null,
  doc: null,
  sel: null,
  dirty: false,
  ifaces: [],
  live: [],      // engine errors for the current drawing
  findings: [],  // the last `circus check`
  history: new History(),

  byId(id) { return this.doc && this.doc.blocks.find((b) => b.id === id); },
  wire(id) { return this.doc && this.doc.wires.find((w) => w.id === id); },
  width(w) { return wireWidth(this.doc, w); },
  ifaceEntry(name) { return this.ifaces.find((i) => i.name === name); },
  canTarget(id) {
    const b = this.byId(id);
    return b && (isInst(b) || b.kind === 'output');
  },
  badIds() { return new Set(this.live.map((p) => p.cell).filter(Boolean)); },

  select(sel) {
    this.sel = sel;
    canvas.render();
    renderInspector(this);
  },
  checkpoint() { if (this.doc) this.history.push(this.doc); },
  changed({ inspector = false } = {}) {
    this.dirty = true;
    $('#dirty').hidden = false;
    canvas.render();
    if (inspector) renderInspector(this);
    validateSoon();
  },
  focusInspector() {
    const input = $('#inspector input:not([type=checkbox]), #inspector textarea');
    if (input) input.select ? input.select() : input.focus();
  },

  addBlock(kind, at) {
    const taken = ids(this.doc);
    const names = new Set(this.doc.blocks.map((b) => b.module || b.name));
    const fresh = (base) => { let n = 1; while (names.has(`${base}${n}`)) n++; return `${base}${n}`; };
    const size = { module: [170, 84], sync: [170, 84], input: [140, 36], output: [140, 36], note: [200, 60] }[kind];
    const geom = { x: snap(at[0] - size[0] / 2), y: snap(at[1] - size[1] / 2), w: size[0], h: size[1] };
    let b;
    if (kind === 'module' || kind === 'sync') {
      const module = fresh('block');
      b = { id: uid('b', taken), kind, module, instance: `u_${module}`, geom, description: [] };
    } else if (kind === 'input' || kind === 'output') {
      b = { id: uid('p', taken), kind, name: fresh(kind === 'input' ? 'in' : 'out'), width: 1, geom, description: [] };
    } else {
      b = { id: uid('n', taken), kind: 'note', text: 'Note', geom, description: [] };
    }
    this.checkpoint();
    this.doc.blocks.push(b);
    this.sel = { type: 'block', id: b.id };
    this.changed({ inspector: true });
    this.focusInspector();
  },

  connect(from, to) {
    const s = this.byId(from);
    const t = this.byId(to);
    if (!s || !t || !this.canTarget(to)) return;
    let carries;
    if (isPin(s) || isPin(t)) carries = { type: 'pin', port: null };
    else {
      const used = new Set(this.doc.wires.flatMap((w) => [w.carries.from, w.carries.to]));
      let n = 1;
      while (used.has(`sig${n}`)) n++;
      carries = { type: 'signal', width: 1, from: `sig${n}`, to: `sig${n}` };
    }
    const w = { id: uid('w', ids(this.doc)), source: from, target: to, carries, points: [] };
    this.checkpoint();
    this.doc.wires.push(w);
    this.sel = { type: 'wire', id: w.id };
    this.changed({ inspector: true });
    this.focusInspector();
  },

  remove(sel) {
    if (!sel) return;
    this.checkpoint();
    if (sel.type === 'wire') this.doc.wires = this.doc.wires.filter((w) => w.id !== sel.id);
    else {
      this.doc.blocks = this.doc.blocks.filter((b) => b.id !== sel.id);
      this.doc.wires = this.doc.wires.filter((w) => w.source !== sel.id && w.target !== sel.id);
    }
    this.sel = null;
    this.changed({ inspector: true });
  },

  duplicate(b) {
    if (!b || !isInst(b)) return;
    const taken = ids(this.doc);
    const names = new Set(this.doc.blocks.filter(isInst).map((x) => x.instance));
    let n = 2;
    while (names.has(`${b.instance}_${n}`)) n++;
    const copy = { ...structuredClone(b), id: uid('b', taken), instance: `${b.instance}_${n}` };
    copy.geom.x += 30;
    copy.geom.y += 30;
    this.checkpoint();
    this.doc.blocks.push(copy);
    this.sel = { type: 'block', id: copy.id };
    this.changed({ inspector: true });
  },

  async act(what, item) {
    if (what === 'delete') return this.remove(this.sel);
    if (what === 'dup') return this.duplicate(item);
    if (what === 'reverse') {
      this.checkpoint();
      [item.source, item.target] = [item.target, item.source];
      if (item.carries.from !== undefined) [item.carries.from, item.carries.to] = [item.carries.to, item.carries.from];
      if (isPin(this.byId(item.target)) && this.byId(item.target).kind === 'input') {
        status('An input pin can only start a wire.', 'bad');
        [item.source, item.target] = [item.target, item.source];
        return;
      }
      return this.changed({ inspector: true });
    }
    if (what === 'edit-iface') return this.openInterface(this.ifaceEntry(item.carries.interface));
    if (what === 'create-iface') {
      const done = await this.openInterface(null, blankModel(item.carries.interface));
      if (done) renderInspector(this);
      return;
    }
    if (what === 'make-iface') return this.newInterfaceForWire(item);
    if (what === 'migrate') {
      const model = { iface: structuredClone(item.iface), modports: ['initiator', 'target'] };
      const done = await this.openInterface(null, model);
      if (done) {
        this.checkpoint();
        this.doc.blocks = this.doc.blocks.filter((b) => b.id !== item.id);
        this.sel = null;
        this.changed({ inspector: true });
      }
    }
  },

  /** Defines a new interface and puts it on `w`; a signal wire seeds it. */
  async newInterfaceForWire(w) {
    const c = w.carries;
    const taken = new Set(this.ifaces.map((i) => i.name));
    let name = 'bus';
    for (let n = 2; taken.has(name); n++) name = `bus${n}`;
    const seed = c.type === 'signal'
      ? blankModel(name, { name: c.from, role: roleOf(c.from), dir: 'out', width: c.width })
      : blankModel(name);
    const done = await this.openInterface(null, seed);
    if (!done) return renderInspector(this);
    this.checkpoint();
    const port = c.type === 'signal' ? done.model.iface.name : c.from;
    w.carries = { type: 'interface', interface: done.model.iface.name, from: c.type === 'interface' ? c.from : port, to: c.type === 'interface' ? c.to : port };
    this.changed({ inspector: true });
  },

  async openInterface(entry, seed) {
    const uses = entry ? this.doc.wires.filter((w) => w.carries.type === 'interface' && w.carries.interface === entry.name).length : 0;
    const done = await editInterface({ entry, seed, taken: new Set(this.ifaces.map((i) => i.name)), uses });
    if (!done) return null;
    setProject(done.project, { keepPage: true });
    if (done.renamedFrom && this.doc) {
      this.checkpoint();
      for (const w of this.doc.wires) {
        if (w.carries.type === 'interface' && w.carries.interface === done.renamedFrom) w.carries.interface = done.model.iface.name;
      }
      this.changed({ inspector: true });
    } else {
      canvas.render();
      renderInspector(this);
    }
    status(`Saved interface ${done.model.iface.name}.`, 'ok');
    return done;
  },
};

const canvas = new Canvas($('#canvas'), app);

// ---- engine validation ----------------------------------------------------

let vtimer = 0;
function validateSoon() {
  clearTimeout(vtimer);
  vtimer = setTimeout(validate, 250);
}

async function validate() {
  if (!app.doc) return;
  try {
    const messages = await call('validate_sketch', { sketch: toSketch(app.doc) });
    app.live = messages.map((m) => ({ text: m, cell: (m.match(/cell "([^"]+)"/) || [])[1] || null }));
  } catch (err) {
    app.live = [{ text: String(err), cell: null }];
  }
  renderProblems();
  canvas.render();
}

function renderProblems() {
  const list = $('#problems');
  const items = [
    ...app.live.map((p) => `<li ${p.cell ? `data-cell="${esc(p.cell)}"` : ''}><span class="sev"></span><span>${esc(p.text.replace(/^[^:]+: page "[^"]+": /, ''))}</span><span class="src">drawing</span></li>`),
    ...app.findings.map((f) => `<li><span class="sev finding"></span><span>${esc(f)}</span><span class="src">check</span></li>`),
  ];
  list.innerHTML = items.join('') || '<li><span class="none">No problems. The engine reads this drawing as written.</span></li>';
  const n = app.live.length + app.findings.length;
  $('#nprob').textContent = n;
  $('#nprob').classList.toggle('bad', n > 0);
  list.querySelectorAll('[data-cell]').forEach((li) => {
    li.onclick = () => {
      const id = li.dataset.cell;
      app.select(app.byId(id) ? { type: 'block', id } : app.wire(id) ? { type: 'wire', id } : null);
    };
  });
}

// ---- project and pages -----------------------------------------------------

function setProject(project, { keepPage = false } = {}) {
  app.project = project;
  app.ifaces = project.interfaces;
  renderIfaces();
  const sel = $('#page');
  const options = project.diagrams.flatMap((d) => d.pages.map((p) => ({ value: `${d.file}#${p}`, label: `${p} — ${d.file}` })));
  sel.innerHTML = options.map((o) => `<option value="${esc(o.value)}">${esc(o.label)}</option>`).join('');
  sel.disabled = !options.length;
  for (const id of ['#save', '#scaffold', '#check', '#run']) $(id).disabled = false;
  $('#empty').hidden = true;
  document.title = `Circus — ${project.top}`;
  if (keepPage && app.file) sel.value = `${app.file}#${app.doc.page}`;
  else if (options.length) {
    const top = options.find((o) => o.value.endsWith(`#${project.top}`)) || options[0];
    sel.value = top.value;
    loadPage(top.value);
  }
  if (project.problems.length) out(project.problems.join('\n'));
}

async function loadPage(value) {
  if (app.dirty && !confirm('Discard unsaved changes to this drawing?')) {
    $('#page').value = `${app.file}#${app.doc.page}`;
    return;
  }
  const i = value.lastIndexOf('#');
  const file = value.slice(0, i);
  const page = value.slice(i + 1);
  try {
    const sketch = await call('load_sketch', { file, page });
    app.file = file;
    app.doc = fromSketch(sketch);
    app.sel = null;
    app.dirty = false;
    app.findings = [];
    app.history = new History();
    $('#dirty').hidden = true;
    canvas.render();
    canvas.fit();
    renderInspector(app);
    validate();
    status(`Opened ${page}.`);
  } catch (err) {
    app.doc = null;
    canvas.render();
    renderInspector(app);
    status(`${page} cannot be edited here.`, 'bad');
    out(String(err));
    showTab('output');
  }
}

function renderIfaces() {
  const ul = $('#ifaces');
  if (!app.ifaces.length) {
    ul.innerHTML = '<li class="empty-note">None yet. Define one, or pick Interface on a wire.</li>';
    return;
  }
  ul.innerHTML = app.ifaces.map((i, k) => {
    const n = i.model ? i.model.iface.signal.length : null;
    return `<li data-k="${k}" title="${esc(i.error || '')}">
      <span class="swatch" style="background:${hue(i.name)}"></span>
      <span class="name">${esc(i.name)}</span>
      ${n === null ? '<span class="badge warn">text only</span>' : `<span class="meta">${n} signal${n === 1 ? '' : 's'}</span>`}
      <span class="file">${esc(i.file)}</span>
    </li>`;
  }).join('');
  ul.querySelectorAll('li[data-k]').forEach((li) => {
    li.onclick = () => app.openInterface(app.ifaces[Number(li.dataset.k)]);
  });
}

async function openProject() {
  const dir = await call('pick_folder');
  if (!dir) return;
  try {
    setProject(await call('open_project', { dir }));
  } catch (err) {
    status('That folder has no usable circus.toml.', 'bad');
    out(String(err));
    showTab('output');
  }
}

async function newProject() {
  const dir = await call('pick_folder');
  if (!dir) return;
  const top = await ask('New project', 'Top module name', 'top', `Writes circus.toml and diagrams/<name>.drawio in ${dir}.`);
  if (!top) return;
  try {
    setProject(await call('new_project', { dir, top }));
  } catch (err) {
    status('Could not start the project.', 'bad');
    out(String(err));
    showTab('output');
  }
}

function ask(title, label, value, help) {
  const el = $('#prompt');
  return new Promise((resolve) => {
    el.innerHTML = `<form class="card small"><header><h3>${esc(title)}</h3></header>
      <div class="content"><label class="field"><span>${esc(label)}</span><input class="mono" value="${esc(value)}" spellcheck="false"><small>${esc(help)}</small></label></div>
      <footer><span class="grow"></span><button type="button" data-x>Cancel</button><button class="primary">Create</button></footer></form>`;
    el.hidden = false;
    const input = el.querySelector('input');
    input.select();
    const done = (v) => { el.hidden = true; el.innerHTML = ''; resolve(v); };
    el.querySelector('[data-x]').onclick = () => done(null);
    el.querySelector('form').onsubmit = (e) => { e.preventDefault(); done(input.value.trim()); };
  });
}

// ---- commands ---------------------------------------------------------------

async function save() {
  if (!app.doc) return false;
  try {
    await call('save_sketch', { file: app.file, sketch: toSketch(app.doc) });
    app.dirty = false;
    $('#dirty').hidden = true;
    status(`Saved ${app.file}.`, 'ok');
    return true;
  } catch (err) {
    status('Not saved.', 'bad');
    out(String(err));
    showTab('output');
    return false;
  }
}

async function circus(verb, args, label) {
  if (app.dirty && !(await save())) return null;
  const buttons = ['#save', '#scaffold', '#check', '#run'].map((s) => $(s));
  buttons.forEach((b) => { b.disabled = true; });
  status(`${label}…`);
  out(`$ circus ${verb} circus.toml ${args.join(' ')}`, true);
  try {
    const r = await call('circus', { verb, args });
    out([r.stdout.trimEnd(), r.stderr.trimEnd()].filter(Boolean).join('\n') || '(no output)');
    return r;
  } catch (err) {
    out(String(err));
    status(`${label} could not start.`, 'bad');
    showTab('output');
    return null;
  } finally {
    buttons.forEach((b) => { b.disabled = false; });
  }
}

async function scaffold() {
  const r = await circus('scaffold', ['--diagram', app.doc.page, '--out', 'rtl'], 'Generating RTL');
  if (!r) return;
  if (r.code === 0) {
    status('Wrote the SystemVerilog. Fill in the module bodies, then Run.', 'ok');
    setProject(await call('refresh'), { keepPage: true });
  } else if (/already exists in the design sources/.test(r.stderr)) {
    status('This design already has RTL. Generate RTL starts new designs; add new blocks to the RTL by hand, then Check.', 'bad');
  } else {
    status('Generate RTL stopped; see Output.', 'bad');
    showTab('output');
  }
}

async function check() {
  const r = await circus('check', ['--diagram', app.doc.page], 'Checking');
  if (!r) return;
  app.findings = r.code === 1 ? r.stdout.split('\n').map((l) => l.trim()).filter(Boolean) : [];
  renderProblems();
  if (r.code === 0) status('The drawing and the RTL agree.', 'ok');
  else if (r.code === 1) { status(`${app.findings.length} finding${app.findings.length === 1 ? '' : 's'}.`, 'bad'); showTab('problems'); }
  else { status('Check could not run; see Output.', 'bad'); showTab('output'); }
}

async function run() {
  const r = await circus('run', [], 'Simulating');
  if (!r) return;
  if (r.code === 2) { status('The run did not produce a waveform; see Output.', 'bad'); return showTab('output'); }
  status(r.code === 0 ? 'Simulated; the run is open.' : 'The testbench failed; the run is open to trace it.', r.code === 0 ? 'ok' : 'bad');
  try {
    await call('open_view', { file: 'build/run/view.html' });
  } catch (err) {
    out(String(err));
    showTab('output');
  }
}

// ---- chrome -----------------------------------------------------------------

function status(text, kind = '') {
  const s = $('#status');
  s.textContent = text;
  s.className = `status ${kind}`;
}

function out(text, command = false) {
  const pre = $('#output');
  const line = command ? `<b>${esc(text)}</b>\n` : `${esc(text)}\n\n`;
  pre.innerHTML += line;
  pre.parentElement.scrollTop = pre.parentElement.scrollHeight;
}

function showTab(name) {
  document.querySelectorAll('.dock nav [data-tab]').forEach((b) => b.classList.toggle('on', b.dataset.tab === name));
  $('#tab-problems').hidden = name !== 'problems';
  $('#tab-output').hidden = name !== 'output';
}

document.querySelectorAll('.dock nav [data-tab]').forEach((b) => { b.onclick = () => showTab(b.dataset.tab); });
document.querySelectorAll('[data-add]').forEach((b) => {
  b.onclick = () => app.doc && app.addBlock(b.dataset.add, canvas.center());
  b.addEventListener('dragstart', (e) => e.dataTransfer.setData('text/x-circus-add', b.dataset.add));
});
$('#open').onclick = openProject;
$('#empty-open').onclick = openProject;
$('#new').onclick = newProject;
$('#empty-new').onclick = newProject;
$('#page').onchange = (e) => loadPage(e.target.value);
$('#save').onclick = save;
$('#scaffold').onclick = scaffold;
$('#check').onclick = check;
$('#run').onclick = run;
$('#zoom-in').onclick = () => canvas.zoomBy(1.2);
$('#zoom-out').onclick = () => canvas.zoomBy(1 / 1.2);
$('#zoom-fit').onclick = () => canvas.fit();
$('#new-iface').onclick = () => {
  if (!app.project) return;
  const taken = new Set(app.ifaces.map((i) => i.name));
  let name = 'stream';
  for (let n = 2; taken.has(name); n++) name = `stream${n}`;
  app.openInterface(null, blankModel(name));
};
$('#theme').onclick = () => {
  const root = document.documentElement;
  const dark = root.dataset.theme ? root.dataset.theme === 'dark' : matchMedia('(prefers-color-scheme: dark)').matches;
  root.dataset.theme = dark ? 'light' : 'dark';
  localStorage.setItem('circus-theme', root.dataset.theme);
  canvas.render();
};
if (localStorage.getItem('circus-theme')) document.documentElement.dataset.theme = localStorage.getItem('circus-theme');

document.addEventListener('keydown', (e) => {
  if (!$('#sheet').hidden || !$('#prompt').hidden) return;
  const typing = e.target.closest('input, textarea, select');
  const mod = e.ctrlKey || e.metaKey;
  if (mod && e.key.toLowerCase() === 's') { e.preventDefault(); save(); return; }
  if (mod && e.key.toLowerCase() === 'o') { e.preventDefault(); openProject(); return; }
  if (typing || !app.doc) return;
  if (mod && e.key.toLowerCase() === 'z') {
    e.preventDefault();
    const next = e.shiftKey ? app.history.redo(app.doc) : app.history.undo(app.doc);
    if (next) { app.doc = next; app.sel = null; app.changed({ inspector: true }); }
  } else if (mod && e.key.toLowerCase() === 'y') {
    e.preventDefault();
    const next = app.history.redo(app.doc);
    if (next) { app.doc = next; app.sel = null; app.changed({ inspector: true }); }
  } else if (mod && e.key.toLowerCase() === 'd') {
    e.preventDefault();
    if (app.sel && app.sel.type === 'block') app.duplicate(app.byId(app.sel.id));
  } else if (e.key === 'Delete' || e.key === 'Backspace') {
    e.preventDefault();
    app.remove(app.sel);
  } else if (e.key === 'Escape') app.select(null);
  else if (e.key === 'f' || e.key === 'F') canvas.fit();
  else if (e.key === '+' || e.key === '=') canvas.zoomBy(1.2);
  else if (e.key === '-') canvas.zoomBy(1 / 1.2);
});
window.addEventListener('resize', () => canvas.applyView());
window.addEventListener('beforeunload', (e) => { if (app.dirty) e.preventDefault(); });

// Start: empty until a project opens. Outside the app, the mock opens one.
$('#empty').hidden = false;
renderInspector(app);
renderProblems();
call(inApp ? 'start_project' : 'open_project', { dir: 'examples/pipe' }).then((p) => p && setProject(p), (err) => out(String(err)));
globalThis.circusApp = app;
