// The viewer application: page list, canvas, cycle stepper, findings, trace
// and source panels. `start(SessionClass)` runs it over the embedded bundle.
//
// Times: the run cursor is the clock edge the stepper is on. The diagram shows
// one sample time: the run cursor, or, while a trace step is selected, that
// step's own time. When the two differ the canvas says so.

import { html, clear, valueClass, formatValue, formatTime, recall, remember, reducedMotion, sortBy, localPath, provenanceLines, widthMismatch, installProvenance } from './util.js';
import { Design, pageKey } from './model.js';
import { Stage } from './stage.js';
import { DiagramView } from './diagram.js';
import { TracePanel } from './trace.js';
import { SourcePanel } from './source.js';
import { Engine, errorText } from './engine.js';

const $ = (sel) => document.querySelector(sel);
const PULSE_MS = 650;

function readEmbedded(id) {
  const el = document.getElementById(id);
  if (!el) return null;
  const text = el.textContent.trim();
  if (!text || text.startsWith('@@')) return null;
  return text;
}

export function base64Bytes(b64) {
  const bin = atob(b64.replace(/\s+/g, ''));
  const out = new Uint8Array(bin.length);
  for (let i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
  return out;
}

export function start(SessionClass) {
  const viewJson = readEmbedded('circus-view');
  if (!viewJson) { fatal('This page holds no Circus view bundle.'); return null; }
  let bundle;
  try { bundle = JSON.parse(viewJson); } catch (e) { fatal('The embedded view bundle is not valid JSON: ' + e.message); return null; }
  let engine;
  try { engine = new Engine(SessionClass, viewJson); } catch (e) { fatal('The engine could not load this bundle: ' + errorText(e)); return null; }
  const app = new App(bundle, engine);
  window.circus = app; // for scripted screenshots and debugging
  const wave = readEmbedded('circus-wave');
  if (wave) {
    try {
      const w = JSON.parse(wave);
      app.openBytes(base64Bytes(w.data), w.name, w.scope || null);
    } catch (e) { app.status('The embedded waveform could not be opened: ' + errorText(e), 'error'); }
  }
  return app;
}

function fatal(text) {
  document.body.replaceChildren(html('main', { class: 'fatal' }, [html('h1', { text: 'Circus view' }), html('p', { text })]));
}

// Index of the last element of a sorted list that is <= t, or -1.
function lastAtOrBefore(list, t) {
  let lo = 0, hi = list.length;
  while (lo < hi) { const mid = (lo + hi) >> 1; if (list[mid] <= t) lo = mid + 1; else hi = mid; }
  return lo - 1;
}

class App {
  constructor(bundle, engine) {
    this.design = new Design(bundle);
    this.engine = engine;
    this.wave = null;        // { name, scope, start, end, timescale, scopes }
    this.clocks = [];
    this.clock = null;
    this.times = [];
    this.cycle = 0;
    this.view = null;        // { key, inst }
    this.diagram = null;
    this.history = [];       // [{ kind: 'start'|'follow'|'time', step, wave, origin: { path, time } }]
    this.at = -1;            // the selected history entry
    this.follow = 'trace';   // the diagram shows the selected step's time ('trace') or the run cursor ('run')
    this.card = null;        // the selection shown above the trace: an instance or a bundle's members
    this.selectedFinding = null;
    this.valueCache = new Map();
    this.playing = null;
    this.lastValueEl = null;

    this.stage = new Stage($('#stage'));
    $('#stage-controls').appendChild(this.stage.controls);
    this.tracePanel = new TracePanel($('#trace-body'), {
      design: this.design,
      onStepBack: (inp) => this.stepBack(inp),
      onJump: (i) => this.moveTo(i),
      onBack: () => this.moveTo(this.at - 1),
      onForward: () => this.moveTo(this.at + 1),
      onOpenPage: (v) => this.show(v.key, v.inst),
      onClear: () => this.clearTrace(),
      onInspect: (how, value) => this.inspect(how, value),
      onTrace: (path) => this.startTrace(path),
      onCloseCard: () => this.setCard(null),
    });
    this.sourcePanel = new SourcePanel($('#source-body'), this.design);
    installProvenance(document.body);
    this.installChrome();
    this.installStageHooks();
    this.installPanels();
    this.renderPages();
    this.renderFindings();
    const first = this.design.views()[0];
    if (first) this.show(first.key, first.inst);
    else $('#stage').appendChild(html('p', { class: 'empty', text: 'The bundle holds no diagram pages.' }));
    this.renderRun();
  }

  /* ---------- chrome: waveform, stepper, theme, keyboard ---------- */

  installChrome() {
    const file = $('#wave-file');
    $('#open-wave').addEventListener('click', () => file.click());
    $('#open-wave-hint').addEventListener('click', () => file.click());
    file.addEventListener('change', () => { if (file.files[0]) this.openFile(file.files[0]); file.value = ''; });

    let depth = 0;
    window.addEventListener('dragenter', (e) => { if (hasFiles(e)) { depth++; document.body.classList.add('dropping'); } });
    window.addEventListener('dragleave', () => { depth = Math.max(0, depth - 1); if (!depth) document.body.classList.remove('dropping'); });
    window.addEventListener('dragover', (e) => { if (hasFiles(e)) e.preventDefault(); });
    window.addEventListener('drop', (e) => {
      if (!hasFiles(e)) return;
      e.preventDefault();
      depth = 0;
      document.body.classList.remove('dropping');
      const f = e.dataTransfer.files[0];
      if (f) this.openFile(f);
    });

    $('#clock').addEventListener('change', (e) => this.setClock(e.target.value));
    $('#cycle').addEventListener('input', (e) => this.setCycle(Number(e.target.value), true));
    $('#first').addEventListener('click', () => this.setCycle(0, false));
    $('#prev').addEventListener('click', () => this.setCycle(this.cycle - 1, true));
    $('#next').addEventListener('click', () => this.setCycle(this.cycle + 1, true));
    $('#last').addEventListener('click', () => this.setCycle(this.times.length - 1, false));
    $('#play').addEventListener('click', () => this.togglePlay());
    $('#time-note').addEventListener('click', (e) => {
      const b = e.target.closest('button[data-follow]');
      if (b) this.setFollow(b.dataset.follow);
    });
    // Arrow keys, Home and End step the run only while the diagram or the
    // stepper has focus; elsewhere they scroll and edit as usual.
    document.addEventListener('keydown', (e) => {
      const t = e.target;
      if (e.ctrlKey || e.metaKey || e.altKey) return;
      if (e.key === 'Escape' && this.history.length && !(t && t.closest && t.closest('dialog'))) { this.clearTrace(); return; }
      const onStage = t && t.closest && (t.closest('#stage') || t.closest('.run'));
      if (!onStage || (t.tagName === 'INPUT' && t.type === 'range') || t.tagName === 'SELECT') return;
      if (e.key === 'ArrowRight') { this.setCycle(this.cycle + 1, true); e.preventDefault(); }
      else if (e.key === 'ArrowLeft') { this.setCycle(this.cycle - 1, true); e.preventDefault(); }
      else if (e.key === 'Home') { this.setCycle(0, false); e.preventDefault(); }
      else if (e.key === 'End') { this.setCycle(this.times.length - 1, false); e.preventDefault(); }
    });

    const themeBtn = $('#theme');
    const applyTheme = (mode) => {
      if (mode === 'light' || mode === 'dark') document.documentElement.setAttribute('data-theme', mode);
      else document.documentElement.removeAttribute('data-theme');
      themeBtn.textContent = { light: 'Light', dark: 'Dark' }[mode] || 'Auto';
      themeBtn.title = 'Theme: ' + themeBtn.textContent + ' (click to change)';
    };
    let mode = recall('circus-theme') || 'auto';
    applyTheme(mode);
    themeBtn.addEventListener('click', () => {
      mode = { auto: 'light', light: 'dark', dark: 'auto' }[mode] || 'auto';
      remember('circus-theme', mode);
      applyTheme(mode);
    });
  }

  // Hooks on the diagram's own elements, taken at the stage so the diagram
  // module stays as it is: which value element was picked (a bundle tag opens
  // its member list), Space on a value, and one-click "open" on a module.
  installStageHooks() {
    const host = $('#stage');
    const valueEl = (t) => t && t.closest && t.closest('g.badge, g.wire-value');
    host.addEventListener('click', (e) => {
      const chip = e.target.closest && e.target.closest('.open-chip');
      const node = chip && chip.closest('g.node');
      if (node) { e.stopPropagation(); e.preventDefault(); this.openBlock(node.dataset.id); return; }
      this.lastValueEl = valueEl(e.target) || null;
    }, true);
    host.addEventListener('keydown', (e) => {
      const v = valueEl(e.target);
      if (!v || (e.key !== ' ' && e.key !== 'Enter')) return;
      this.lastValueEl = v;
      if (e.key === ' ') { e.preventDefault(); e.stopPropagation(); v.dispatchEvent(new MouseEvent('click', { bubbles: true })); }
    }, true);
  }

  // Side panels: collapse buttons and drag or arrow-key resize handles.
  installPanels() {
    const main = $('.main');
    const sizes = { side: Number(recall('circus-side-w')) || 0, inspect: Number(recall('circus-inspect-w')) || 0 };
    const apply = () => {
      if (sizes.side) main.style.setProperty('--side-w', sizes.side + 'px');
      if (sizes.inspect) main.style.setProperty('--inspect-w', sizes.inspect + 'px');
    };
    apply();
    for (const which of ['side', 'inspect']) {
      const btn = $(`#collapse-${which}`);
      const set = (closed) => {
        main.classList.toggle(`${which}-closed`, closed);
        btn.setAttribute('aria-expanded', String(!closed));
        btn.textContent = (which === 'side') === closed ? '›' : '‹';
        btn.title = (closed ? 'Show ' : 'Hide ') + (which === 'side' ? 'pages and findings' : 'trace and source');
        btn.setAttribute('aria-label', btn.title);
        remember(`circus-${which}-closed`, closed ? '1' : '');
      };
      set(recall(`circus-${which}-closed`) === '1');
      btn.addEventListener('click', () => set(!main.classList.contains(`${which}-closed`)));

      const handle = $(`#resize-${which}`);
      const panel = which === 'side' ? $('.side') : $('.inspect');
      const resize = (w) => {
        sizes[which] = Math.round(Math.max(180, Math.min(window.innerWidth * 0.45, w)));
        remember(`circus-${which}-w`, String(sizes[which]));
        apply();
        handle.setAttribute('aria-valuenow', String(sizes[which]));
      };
      handle.addEventListener('pointerdown', (e) => {
        e.preventDefault();
        handle.setPointerCapture(e.pointerId);
        const x0 = e.clientX, w0 = panel.getBoundingClientRect().width;
        const move = (ev) => resize(which === 'side' ? w0 + ev.clientX - x0 : w0 - (ev.clientX - x0));
        const up = () => { handle.removeEventListener('pointermove', move); handle.removeEventListener('pointerup', up); };
        handle.addEventListener('pointermove', move);
        handle.addEventListener('pointerup', up);
      });
      handle.addEventListener('keydown', (e) => {
        const w = panel.getBoundingClientRect().width;
        const grow = which === 'side' ? 1 : -1;
        if (e.key === 'ArrowRight') { resize(w + 24 * grow); e.preventDefault(); }
        else if (e.key === 'ArrowLeft') { resize(w - 24 * grow); e.preventDefault(); }
      });
    }
    $('#source-expand').addEventListener('click', (e) => {
      const on = !main.classList.contains('source-expanded');
      main.classList.toggle('source-expanded', on);
      e.currentTarget.setAttribute('aria-pressed', String(on));
    });
  }

  // A status line, with an optional action button ({ label, run }).
  status(text, kind, action) {
    const el = $('#status');
    clear(el);
    el.appendChild(html('span', { class: 'status-text', text: text || '' }));
    if (action) el.appendChild(html('button', { type: 'button', class: 'link status-action', text: action.label, onclick: action.run }));
    el.className = 'status' + (kind ? ' ' + kind : '');
  }

  /* ---------- waveform ---------- */

  async openFile(file) {
    this.status(`Reading ${file.name}…`);
    try {
      const buf = new Uint8Array(await file.arrayBuffer());
      this.openBytes(buf, file.name, null);
    } catch (e) { this.status(`${file.name}: ${errorText(e)}`, 'error'); }
  }

  // Opening a waveform is one transaction: when the engine refuses the file,
  // the previous run stays open and the status says so; once it accepts it,
  // everything of the previous run (times, clocks, values, trace) is dropped
  // before the new file's scope and clocks are resolved.
  openBytes(bytes, name, scope) {
    this.stopPlay();
    let info;
    try { info = this.engine.openWaveform(bytes, name); } catch (e) {
      const keep = this.wave ? ` The previous waveform ${this.wave.name} stays open.` : ' No waveform is open.';
      this.status(errorText(e) + '.' + keep, 'error');
      return;
    }
    this.resetRun({ name, scope: null, start: Number(info.start), end: Number(info.end), timescale: info.timescale, scopes: info.scopes || [] });
    if (scope) this.chooseScope(scope);
    else if (info.scope) this.chooseScope(info.scope);
    else if (!this.wave.scopes.length) {
      this.status(`${name}: no scope in this waveform has every port of ${this.design.top}. Values are not shown; open a waveform of this design.`, 'error');
    } else this.promptScope();
  }

  // Forget the run: no times, clocks, values or trace until the new one is usable.
  resetRun(wave) {
    this.wave = wave;
    this.clocks = [];
    this.clock = null;
    this.times = [];
    this.cycle = 0;
    this.valueCache.clear();
    clear($('#clock'));
    $('#cycle').max = '0';
    $('#cycle').value = '0';
    $('#wave-name').textContent = wave ? wave.name : '';
    this.clearTrace();
    this.setCard(null);
    this.renderRun();
    this.refresh(false);
  }

  promptScope() {
    const scopes = this.wave.scopes;
    const dlg = $('#scope-dialog');
    const list = clear($('#scope-list'));
    // The engine ranks the candidates (module type, port widths, names); the first is its best guess.
    scopes.forEach((s, i) => {
      list.appendChild(html('label', { class: 'scope-opt' }, [
        html('input', { type: 'radio', name: 'scope', value: s, checked: i === 0 }), html('code', { text: s }),
      ]));
    });
    $('#scope-top').textContent = this.design.top;
    dlg.returnValue = '';
    dlg.onclose = () => {
      if (dlg.returnValue !== 'ok') { this.noScope(`${this.wave.name}: no scope chosen; values are not shown.`, 'warn'); return; }
      const picked = list.querySelector('input:checked');
      if (picked) this.chooseScope(picked.value);
    };
    if (dlg.showModal) dlg.showModal(); else dlg.setAttribute('open', '');
  }

  noScope(text, kind) {
    this.wave.scope = null;
    this.renderRun();
    this.refresh(false);
    this.status(text, kind, this.wave.scopes.length ? { label: 'Choose scope', run: () => this.promptScope() } : null);
  }

  chooseScope(scope) {
    let err;
    try { err = this.engine.setScope(scope); } catch (e) { err = errorText(e); }
    if (err) { this.noScope(`Scope ${scope}: ${err}`, 'error'); return; }
    this.wave.scope = scope;
    this.waveReady();
  }

  waveReady() {
    try { this.clocks = this.engine.clocks(); } catch (e) { this.status('Clocks: ' + errorText(e), 'error'); this.clocks = []; }
    const sel = clear($('#clock'));
    for (const c of this.clocks) sel.appendChild(html('option', { value: c.path, text: c.path }));
    this.status(`${this.wave.name} · scope ${this.wave.scope}` + this.widthNote());
    if (this.clocks.length) this.setClock(this.clocks[0].path);
    else { this.times = []; this.status(`${this.wave.name} · scope ${this.wave.scope}: no register of this design has a clock, so there are no cycles to step.`, 'warn'); this.renderRun(); }
  }

  // A note on top-level ports the waveform records with another width.
  widthNote() {
    const ports = ((this.design.module(this.design.top) || {}).ports || []).map((p) => this.design.top + '.' + p.name);
    let recs = [];
    try { recs = this.engine.values(ports, this.wave.start); } catch (e) { return ''; }
    const bad = recs.filter((r) => widthMismatch(r)).map((r) => `${localPath(r.path, this.design.top)} (${r.recorded_width} recorded, ${r.width} declared)`);
    return bad.length ? ` · width mismatch: ${bad.join(', ')}` : '';
  }

  // Changing the clock keeps the physical time: the cursor moves to the new
  // clock's latest edge at or before the old time. A trace at another time is
  // started again from its first signal, and the status says so.
  setClock(path) {
    const before = this.time;
    this.clock = path;
    $('#clock').value = path;
    try { this.times = this.engine.edges(path, this.wave.start, this.wave.end); } catch (e) { this.times = []; this.status('Edges: ' + errorText(e), 'error'); }
    const slider = $('#cycle');
    slider.max = String(Math.max(0, this.times.length - 1));
    if (!this.times.length) {
      this.cycle = 0;
      this.clearTrace();
      this.renderRun();
      this.refresh(false);
      this.status(`${this.wave.name}: ${path} has no active edge between ${formatTime(this.wave.start, this.wave.timescale)} and ${formatTime(this.wave.end, this.wave.timescale)}; it never toggles in this waveform, so there are no cycles to step.`, 'warn');
      return;
    }
    this.cycle = before === null ? 0 : Math.max(0, lastAtOrBefore(this.times, before));
    slider.value = String(this.cycle);
    this.renderRun();
    this.refresh(false);
    if (before === null || !this.history.length) return;
    if (this.history[0].origin.time === this.time) return;
    const from = this.history[0].origin.path;
    this.retrace();
    this.status(`Clock ${path}: cycle ${this.cycle} at ${formatTime(this.time, this.wave.timescale)}, the latest edge at or before ${formatTime(before, this.wave.timescale)}. The trace started again from ${localPath(from, this.design.top)} at that time.`);
  }

  get time() { return this.times.length ? this.times[this.cycle] : null; }

  // The step the trace panel shows, or null.
  current() { return this.at >= 0 ? this.history[this.at] : null; }
  // The trace so far: the history up to the selected step.
  get trail() { return this.history.slice(0, this.at + 1); }

  // The one time the diagram shows.
  get shownTime() {
    const cur = this.current();
    return cur && this.follow === 'trace' ? cur.step.time : this.time;
  }

  setCycle(i, flow) {
    if (!this.times.length) return;
    const next = Math.max(0, Math.min(this.times.length - 1, i));
    if (next === this.cycle && flow) return;
    this.cycle = next;
    $('#cycle').value = String(next);
    this.renderRun();
    if (this.history.length) this.retrace();
    else this.refresh(flow);
  }

  setFollow(mode) {
    this.follow = mode;
    this.renderRun();
    this.refresh(false);
  }

  togglePlay() {
    if (this.playing) { this.stopPlay(); return; }
    if (!this.times.length) return;
    if (this.cycle >= this.times.length - 1) this.setCycle(0, false);
    $('#play').setAttribute('aria-pressed', 'true');
    $('#play').textContent = 'Pause';
    this.playing = setInterval(() => {
      if (this.cycle >= this.times.length - 1) { this.stopPlay(); return; }
      this.setCycle(this.cycle + 1, true);
    }, reducedMotion() ? 900 : 1100);
  }

  stopPlay() {
    if (this.playing) clearInterval(this.playing);
    this.playing = null;
    $('#play').setAttribute('aria-pressed', 'false');
    $('#play').textContent = 'Play';
  }

  renderRun() {
    const has = this.times.length > 0;
    for (const id of ['cycle', 'first', 'prev', 'next', 'last', 'play']) $('#' + id).disabled = !has;
    $('#clock').disabled = !this.clocks.length;
    const ts = this.wave && this.wave.timescale;
    $('#cycle-readout').textContent = has
      ? `cycle ${this.cycle} / ${this.times.length - 1} · ${formatTime(this.time, ts)}`
      : !this.wave ? 'no waveform' : !this.wave.scope ? 'no scope' : 'no cycles';
    document.body.classList.toggle('no-wave', !this.wave);

    // Say when the diagram is not at the run cursor, and offer the other time.
    const note = clear($('#time-note'));
    const cur = this.current();
    const differ = cur && has && cur.step.time !== this.time;
    note.hidden = !differ;
    if (!differ) return;
    const step = localPath(cur.step.path, this.design.top);
    if (this.follow === 'trace') {
      note.append(
        html('strong', { text: `Diagram at ${formatTime(cur.step.time, ts)}` }),
        html('span', { text: ` · trace step ${step}. Run cursor: cycle ${this.cycle}, ${formatTime(this.time, ts)}.` }),
        html('button', { type: 'button', class: 'link', 'data-follow': 'run', text: 'Show run cursor' }),
      );
    } else {
      note.append(
        html('strong', { text: `Diagram at the run cursor, ${formatTime(this.time, ts)}` }),
        html('span', { text: ` · the trace step ${step} is at ${formatTime(cur.step.time, ts)}; its highlight is hidden.` }),
        html('button', { type: 'button', class: 'link', 'data-follow': 'trace', text: 'Show trace step time' }),
      );
    }
  }

  /* ---------- values ---------- */

  valuesAt(paths, time) {
    const out = new Map();
    if (time === null || !paths.length || !this.wave || !this.wave.scope) return out;
    // Bound the cache before filling it, so this call's values stay in it.
    if (this.valueCache.size > 200000) this.valueCache.clear();
    const need = paths.filter((p) => !this.valueCache.has(time + '|' + p));
    if (need.length) {
      let got = [];
      try { got = this.engine.values(need, time); } catch (e) { this.status('Values: ' + errorText(e), 'error'); }
      for (const r of got) this.valueCache.set(time + '|' + r.path, r);
      for (const p of need) {
        if (!this.valueCache.has(time + '|' + p)) this.valueCache.set(time + '|' + p, { path: p, value: 'no-data', waveform: null, width: null, missing: 'the engine returned no record' });
      }
    }
    for (const p of paths) out.set(p, this.valueCache.get(time + '|' + p));
    return out;
  }

  // The waveform record of one path at one time, or null.
  record(path, time) {
    return this.valuesAt([path], time).get(path) || null;
  }

  prov(path, time, rec) {
    return { path, time, timescale: this.wave && this.wave.timescale, rec: rec === undefined ? this.record(path, time) : rec };
  }

  provText(rec, time) {
    return provenanceLines(this.prov(rec.path, time, rec)).join('\n');
  }

  // The latest clock edge strictly before t, for "changed this cycle".
  edgeBefore(t) {
    const i = lastAtOrBefore(this.times, t - 1);
    return i >= 0 ? this.times[i] : null;
  }

  // Findings of one rule on an element of the current page.
  elementFindings(page, id, rule) {
    return this.design.findingsFor(page).filter((f) => f.element === id && (!rule || f.rule === rule));
  }

  frame() {
    const view = this.view, page = this.currentPage();
    const t = this.shownTime;
    if (!page || t === null || !this.wave || !this.wave.scope) return null;
    const blockPaths = new Map(), edgePaths = new Map();
    const all = new Set();
    for (const b of page.blocks || []) {
      if (b.kind === 'module' || b.kind === 'omit') continue;
      const ps = this.design.blockPaths(page, view.inst, b.id);
      blockPaths.set(b.id, ps);
      ps.forEach((p) => all.add(p));
    }
    for (const e of page.edges || []) {
      const ps = this.design.edgePaths(page, view.inst, e.id).from;
      edgePaths.set(e.id, ps);
      ps.forEach((p) => all.add(p));
    }
    const now = this.valuesAt([...all], t);
    const prevT = this.edgeBefore(t);
    const before = prevT === null ? null : this.valuesAt([...all], prevT);
    const changed = (p) => before !== null && before.get(p) && now.get(p) && before.get(p).value !== now.get(p).value;
    const text = (r) => formatValue(r.value, r.recorded_width || r.width) + (widthMismatch(r) ? ' ⚠' : '');
    const f = { blocks: {}, edges: {}, time: t };
    for (const [id, ps] of blockPaths) {
      f.blocks[id] = ps.map((p) => {
        const r = now.get(p);
        return { path: p, short: p.split('.').pop(), text: text(r), cls: valueClass(r.value), changed: changed(p), title: this.provText(r, t), members: ps.length };
      });
    }
    for (const [id, ps] of edgePaths) {
      if (!ps.length) continue;
      const r = now.get(ps[0]);
      // A drawn connection the RTL does not make is not shown as a transfer:
      // it is never lit, and only pairs the RTL connects count.
      const broken = this.elementFindings(page, id, 'unconnected').length > 0;
      const connected = this.design.connectedFrom(page, view.inst, id);
      const moving = ps.filter((p) => (connected ? connected.has(p) : true) && changed(p));
      const lines = ps.map((p) => this.provText(now.get(p), t));
      if (broken) lines.unshift('The RTL does not make this connection (finding: unconnected). These are the source side\'s values.');
      f.edges[id] = { path: ps[0], text: text(r) + (ps.length > 1 ? ` +${ps.length - 1}` : ''), cls: valueClass(r.value), lit: !broken && moving.length > 0, title: lines.join('\n'), members: ps.length, broken };
    }
    return f;
  }

  refresh(flow) {
    if (!this.diagram) return;
    // Keep keyboard focus on the same value across the redraw.
    const a = document.activeElement;
    const keep = a && a.closest && a.closest('svg.diagram') && a.dataset && a.dataset.path
      ? { path: a.dataset.path, cls: a.classList.contains('badge') ? 'badge' : 'wire-value', text: (a.textContent || '').split(' ')[0] } : null;
    this.diagram.setFrame(this.frame(), flow ? { span: PULSE_MS } : null);
    // Diagram values show their provenance on focus as well as on hover.
    for (const el of this.diagram.svg.querySelectorAll('g.badge, g.wire-value')) {
      const t = el.querySelector('title');
      if (t) el.dataset.prov = t.textContent;
    }
    if (keep) {
      const cands = [...this.diagram.svg.querySelectorAll(`g.${keep.cls}[data-path="${CSS.escape(keep.path)}"]`)];
      const el = cands.find((c) => (c.textContent || '').startsWith(keep.text)) || cands[0];
      if (el) el.focus({ preventScroll: true });
    }
    this.applyTrace();
  }

  /* ---------- pages ---------- */

  currentPage() { return this.view ? this.design.byKey.get(this.view.key) : null; }

  show(key, inst, keepScroll) {
    const page = this.design.byKey.get(key);
    if (!page) return;
    const same = this.view && this.view.key === key && this.view.inst === inst;
    this.view = { key, inst };
    if (!same) {
      this.diagram = new DiagramView({
        design: this.design, page, inst,
        onPick: (type, id, where) => this.pick(type, id, where),
        onOpen: (id) => this.openBlock(id),
      });
      this.stage.show(this.diagram.svg, this.diagram.width, this.diagram.height);
      this.diagram.fit();
      this.diagram.markFindings(this.design.findingsFor(page));
      this.wireFindingMarks(page);
      this.selected = null;
      if (this.card && this.card.view && (this.card.view.key !== key || this.card.view.inst !== inst)) this.setCard(null);
      if (this.selectedFinding && pageKey(page) !== this.selectedFinding.key) this.markFinding(null);
    }
    this.renderPageHead(page, inst);
    this.markCurrentPage();
    this.refresh(false);
    if (!keepScroll) this.stage.scroller.focus({ preventScroll: true });
  }

  renderPageHead(page, inst) {
    const crumbs = [];
    const parts = inst.split('.');
    for (let n = 1; n <= parts.length; n++) {
      const path = parts.slice(0, n).join('.');
      const mod = this.design.declared(this.design.moduleOfInstance.get(path));
      const views = this.design.pagesOf(mod);
      const last = n === parts.length;
      crumbs.push(last || !views.length
        ? html('span', { class: last ? 'crumb cur' : 'crumb', text: parts[n - 1] })
        : html('button', { type: 'button', class: 'crumb link', text: parts[n - 1], title: `Open ${views[0].page} (${mod})`, onclick: () => this.show(pageKey(views[0]), path) }));
      if (!last) crumbs.push(html('span', { class: 'sep', text: '›' }));
    }
    const head = clear($('#page-head'));
    head.appendChild(html('div', { class: 'crumbs' }, crumbs));
    head.appendChild(html('div', { class: 'page-title' }, [
      html('strong', { text: page.page }),
      html('span', { class: 'level lv-' + page.level, text: page.level }),
      html('span', { class: 'muted', text: `${page.module} · ${page.file}` }),
    ]));
  }

  renderPages() {
    const list = clear($('#pages'));
    for (const inst of this.design.instances) {
      const pages = this.design.pagesOf(inst.module);
      if (!pages.length) continue;
      const group = html('li', { class: 'inst', style: `--depth:${inst.depth}` }, [
        html('div', { class: 'inst-name', title: `${inst.path} (${inst.module})` }, [html('span', { class: 'mono', text: inst.path.split('.').pop() }), html('span', { class: 'muted', text: ' ' + inst.module })]),
      ]);
      const ul = html('ul', {});
      for (const page of pages) {
        const key = pageKey(page);
        const n = this.design.findingsFor(page).length;
        ul.appendChild(html('li', {}, html('button', {
          type: 'button', class: 'page-link', 'data-key': key, 'data-inst': inst.path,
          onclick: () => this.show(key, inst.path),
        }, [
          html('span', { class: 'level lv-' + page.level, text: page.level === 'system' ? 'sys' : 'reg' }),
          html('span', { class: 'name', text: page.page }),
          n ? html('span', { class: 'count', title: `${n} finding${n > 1 ? 's' : ''}`, text: String(n) }) : null,
        ])));
      }
      group.appendChild(ul);
      list.appendChild(group);
    }
    if (!list.children.length) list.appendChild(html('li', { class: 'empty', text: 'No pages.' }));
  }

  markCurrentPage() {
    document.querySelectorAll('.page-link').forEach((b) => {
      const cur = this.view && b.dataset.key === this.view.key && b.dataset.inst === this.view.inst;
      b.classList.toggle('cur', cur);
      if (cur) b.setAttribute('aria-current', 'page'); else b.removeAttribute('aria-current');
    });
  }

  openBlock(id) {
    const page = this.currentPage();
    const child = this.design.blockInstance(page, this.view.inst, id);
    if (!child) return;
    const pages = this.design.pagesOf(child.module);
    if (!pages.length) { this.status(`No diagram describes module ${child.module}; a trace into it continues in its RTL source.`, 'warn'); return; }
    this.show(pageKey(pages[0]), child.path);
  }

  /* ---------- picking ---------- */

  // type 'value': a drawn value was clicked (id is its path). `where`, when
  // the diagram passes it, names the element ({ type, id }); else the element
  // clicked is read from the stage hook.
  pick(type, id, where) {
    const page = this.currentPage();
    if (type === 'value') {
      const el = this.lastValueEl;
      this.lastValueEl = null;
      const group = this.memberGroup(id, where, el);
      if (group) this.showMembers(group);
      else this.startTrace(id);
      return;
    }
    if (type === 'finding') { this.gotoFindingOf(page, id); return; }
    this.diagram.select(type, id);
    this.selected = { type, id };
    if (type === 'block') {
      const child = this.design.blockInstance(page, this.view.inst, id);
      if (child) { this.showInstance(child); return; }
      const ps = this.design.blockPaths(page, this.view.inst, id);
      if (ps.length > 1) this.showMembers(this.group('block', id));
      else if (ps.length) this.startTrace(ps[0]);
      else this.tracePanel.renderNote('This block binds no signal, so it has no value to trace.');
    } else if (type === 'edge') {
      const ps = this.design.edgePaths(page, this.view.inst, id).from;
      if (ps.length > 1) this.showMembers(this.group('edge', id));
      else if (ps.length) this.startTrace(ps[0]);
      else this.tracePanel.renderNote('This edge binds no signal, so it has no value to trace.');
    }
  }

  // The bundle behind a clicked value: an edge tag that stands for several
  // signals, or a block's "+N" badge. Null for a single signal.
  memberGroup(path, where, el) {
    const page = this.currentPage();
    if (where && where.type && where.id) {
      const g = this.group(where.type, where.id);
      return g && g.members.length > 1 ? g : null;
    }
    if (!el) return null;
    if (el.classList.contains('wire-value')) {
      const ids = sortBy((page.edges || []).map((e) => e.id).filter((id) => {
        const ps = this.design.edgePaths(page, this.view.inst, id).from;
        return ps.length > 1 && ps[0] === path;
      }), (id) => id);
      return ids.length ? this.group('edge', ids[0]) : null;
    }
    if (el.classList.contains('badge') && / \+\d+$/.test(el.textContent || '')) {
      const ids = sortBy((page.blocks || []).map((b) => b.id).filter((id) => this.design.blockPaths(page, this.view.inst, id).includes(path)), (id) => id);
      return ids.length ? this.group('block', ids[0]) : null;
    }
    return null;
  }

  // Every bound member of a block or edge on the current page, with values
  // at the diagram's time, provenance, and for an edge which pairs the RTL connects.
  group(type, id) {
    const page = this.currentPage(), inst = this.view.inst, t = this.shownTime;
    if (type === 'block') {
      const ps = this.design.blockPaths(page, inst, id);
      return { type, id, title: `Block ${id}`, time: t, view: { ...this.view }, members: ps.map((p) => ({ path: p, side: 'member' })), broken: false };
    }
    const ep = this.design.edgePaths(page, inst, id);
    const pairs = this.design.edgePairs(page, inst, id);
    const broken = this.elementFindings(page, id, 'unconnected');
    const members = [
      ...ep.from.map((p) => {
        const pr = pairs && pairs.find((q) => q[0] === p);
        return { path: p, side: 'from', partner: pr ? pr[1] : null, connected: pairs ? !!pr : null };
      }),
      ...ep.to.map((p) => {
        const pr = pairs && pairs.find((q) => q[1] === p);
        return { path: p, side: 'to', partner: pr ? pr[0] : null, connected: pairs ? !!pr : null };
      }),
    ];
    return { type, id, title: `Edge ${id}`, time: t, view: { ...this.view }, members, broken: broken.map((f) => f.message) };
  }

  showMembers(group) {
    const t = group.time;
    const recs = this.valuesAt(group.members.map((m) => m.path), t);
    group.members.forEach((m) => { m.rec = recs.get(m.path) || null; m.prov = this.prov(m.path, t, m.rec); });
    this.setCard({ kind: 'members', view: group.view, group, timescale: this.wave && this.wave.timescale, top: this.design.top });
  }

  showInstance(child) {
    const views = this.design.pagesOf(child.module).map((p) => ({ key: pageKey(p), inst: child.path, page: p }));
    this.setCard({ kind: 'instance', view: { ...this.view }, child, views });
  }

  // The selection card sits above the trace and leaves it, its source and
  // its highlight as they are.
  setCard(card) {
    this.card = card;
    this.tracePanel.setCard(card);
  }

  /* ---------- tracing ---------- */

  runTrace(path, time) {
    if (time === null || time === undefined || !this.wave || !this.wave.scope) {
      this.tracePanel.renderNote('Open a waveform and step to a cycle to trace a value.');
      return null;
    }
    let step;
    try { step = this.engine.trace(path, time); } catch (e) { this.status(`Trace of ${path}: ${errorText(e)}`, 'error'); return null; }
    const rec = this.record(path, time);
    return { step, wave: rec, origin: { path, time } };
  }

  // Start a new trace at the run cursor.
  startTrace(path) {
    const t = this.runTrace(path, this.time);
    if (!t) return;
    t.kind = 'start';
    this.history = [t];
    this.at = 0;
    this.follow = 'trace';
    this.afterTrace(false);
  }

  // Follow an input: a new step after the selected one; later steps are dropped.
  push(entry) {
    this.history = this.history.slice(0, this.at + 1);
    this.history.push(entry);
    this.at = this.history.length - 1;
    this.follow = 'trace';
    this.afterTrace(true);
  }

  stepBack(inp) {
    const t = this.runTrace(inp.path, Number(inp.time));
    if (!t) return;
    t.kind = 'follow';
    this.push(t);
  }

  // Inspect the selected step's own signal at another time: a history entry
  // of its own, not a causal step. how: 'prev-change' | 'next-change' |
  // 'prev-edge' | 'next-edge' | 'time' (value: a time in waveform ticks).
  inspect(how, value) {
    const cur = this.current();
    if (!cur) return;
    const target = this.inspectTime(cur.step.path, cur.step.time, how, value);
    if (target === null) return;
    const t = this.runTrace(cur.step.path, target);
    if (!t) return;
    t.kind = 'time';
    this.push(t);
  }

  // The time an inspection moves to, or null (with a status) when there is none.
  inspectTime(path, time, how, value) {
    const ts = this.wave && this.wave.timescale;
    const name = localPath(path, this.design.top);
    if (how === 'time') {
      if (!Number.isFinite(value) || value < this.wave.start || value > this.wave.end) {
        this.status(`Time ${value}: outside the waveform, ${formatTime(this.wave.start, ts)} to ${formatTime(this.wave.end, ts)}.`, 'warn');
        return null;
      }
      return value;
    }
    if (how === 'prev-edge' || how === 'next-edge') {
      // The samples just before each clock edge, as a register sees its inputs.
      const samples = this.times.filter((e) => e > 0).map((e) => e - 1);
      const t = how === 'prev-edge' ? [...samples].reverse().find((s) => s < time) : samples.find((s) => s > time);
      if (t === undefined) { this.status(`No ${how === 'prev-edge' ? 'earlier' : 'later'} edge of ${this.clock} to inspect ${name} at.`, 'warn'); return null; }
      return t;
    }
    const c = this.engine.changes(path, time);
    if (!c) { this.status('This engine cannot list the changes of a signal.', 'warn'); return null; }
    if (c.missing) { this.status(`${name}: ${c.missing.replace(/^no data: /, '')}`, 'warn'); return null; }
    if (how === 'prev-change') {
      if (c.last === null || c.last === 0) { this.status(`${name} has no change before ${formatTime(time, ts)}.`, 'warn'); return null; }
      return c.last - 1;
    }
    if (c.next === null) { this.status(`${name} does not change after ${formatTime(time, ts)}.`, 'warn'); return null; }
    return c.next;
  }

  // Select another history entry; the history stays whole.
  moveTo(i) {
    if (i < 0 || i >= this.history.length || i === this.at) return;
    this.at = i;
    this.follow = 'trace';
    this.afterTrace(true);
  }

  // Re-run the trace's first step at the new run cursor; later steps depended on the old one.
  retrace() {
    const first = this.history[0];
    const t = this.runTrace(first.origin.path, this.time);
    if (t) {
      t.kind = 'start';
      this.history = [t];
      this.at = 0;
      this.follow = 'trace';
      this.afterTrace(false, true);
    } else {
      this.clearTrace();
    }
  }

  clearTrace() {
    this.history = [];
    this.at = -1;
    this.follow = 'trace';
    this.tracePanel.renderEmpty();
    this.sourcePanel.render(null);
    this.renderRun();
    this.refresh(false);
  }

  afterTrace(follow, quiet) {
    const cur = this.current();
    if (follow) {
      // Switch page when the trace crosses into a child or parent module.
      const where = this.design.bestView(cur.step.path, this.view);
      if (where && (where.key !== this.view.key || where.inst !== this.view.inst)) this.show(where.key, where.inst, true);
    }
    this.tracePanel.focusFirst = follow;
    const ts = this.wave && this.wave.timescale;
    this.tracePanel.render(this.history, this.at, {
      timescale: ts, top: this.design.top, clock: this.clock, canChange: !!this.engine.session.changes,
      prov: (path, time) => this.prov(path, time),
    });
    this.sourcePanel.render(cur.step, (paths, time) => [...this.valuesAt(paths, time).values()], ts);
    this.renderRun();
    this.refresh(false);
    if (!quiet) this.revealCurrent();
  }

  // Highlight the trace drawn on the current page and instance: the steps up
  // to the selected one. Hidden while the diagram shows another time.
  applyTrace() {
    if (!this.diagram) return;
    const cur = this.current();
    if (!cur || this.shownTime !== cur.step.time) { this.diagram.setTrace(null); return; }
    const blocks = new Map(), edges = new Map();
    const trail = this.trail;
    trail.forEach((t, i) => {
      const last = i === trail.length - 1;
      const state = last ? (t.step.load && t.step.load.reset ? 'reset' : 'now') : 'past';
      for (const h of this.design.locate(t.step.path)) {
        if (h.key !== this.view.key || h.inst !== this.view.inst) continue;
        const map = h.type === 'block' ? blocks : edges;
        if (map.get(h.id) !== 'now' && map.get(h.id) !== 'reset') map.set(h.id, state);
      }
    });
    this.diagram.setTrace({ blocks, edges });
  }

  revealCurrent() {
    const cur = this.current();
    const hit = this.design.locate(cur.step.path).find((h) => h.key === this.view.key && h.inst === this.view.inst);
    if (!hit) return;
    const c = this.diagram.center(hit.type, hit.id);
    if (c) this.stage.reveal(c.x, c.y);
  }

  /* ---------- findings ---------- */

  renderFindings() {
    const host = clear($('#findings'));
    const findings = this.design.check.findings || [];
    const notChecked = this.design.check.not_checked || [];
    $('#findings-count').textContent = String(findings.length);
    $('#findings-count').title = `${findings.length} finding${findings.length === 1 ? '' : 's'}`;
    const nc = $('#not-checked-count');
    nc.textContent = notChecked.length ? `${notChecked.length} not checked` : '';
    nc.hidden = !notChecked.length;
    if (!findings.length) host.appendChild(html('p', { class: 'muted small', text: notChecked.length ? 'No findings. Some checks did not run; see Not checked below.' : 'No findings.' }));
    findings.forEach((f, i) => {
      const page = this.design.pages.find((p) => p.file === f.file && p.page === f.page);
      const parts = messageParts(f.message);
      const evidence = [
        evidenceOf(parts),
        f.rtl && f.rtl.length ? html('p', { class: 'small' }, ['RTL: ', html('code', { text: f.rtl.join(', ') })]) : null,
        f.source ? html('p', { class: 'small' }, ['Source: ', html('code', { text: `${f.source.file}:${f.source.line}` })]) : null,
      ].filter(Boolean);
      host.appendChild(html('div', { class: 'finding', 'data-index': String(i), 'data-element': f.element || '' }, [
        html('button', { type: 'button', class: 'finding-go', onclick: () => this.gotoFinding(f, page, i) }, [
          html('span', { class: 'rule', text: f.rule }),
          html('span', { class: 'where mono', text: `${f.page} · ${f.element || '(page)'}` }),
          html('span', { class: 'msg', text: parts.summary }),
        ]),
        evidence.length ? html('details', { class: 'evidence' }, [html('summary', { text: 'Evidence' }), ...evidence]) : null,
      ]));
    });
    if (notChecked.length) {
      // Grouped by rule, collapsed: they are not results, but they are not hidden either.
      const byRule = new Map();
      for (const n of sortBy(notChecked, (n) => [n.rule, n.file, n.page, n.element || ''].join('\u0000'))) {
        if (!byRule.has(n.rule)) byRule.set(n.rule, []);
        byRule.get(n.rule).push(n);
      }
      const box = html('details', { class: 'not-checked' }, [html('summary', {}, [html('strong', { text: 'Not checked' }), ` · ${notChecked.length} check${notChecked.length === 1 ? '' : 's'} could not run`])]);
      for (const [rule, list] of byRule) {
        const grp = html('details', { class: 'nc-rule' }, [html('summary', {}, [html('span', { class: 'rule', text: rule }), ` ${list.length}`])]);
        const ul = html('ul', { class: 'nc-list' });
        for (const n of list) {
          const page = this.design.pages.find((p) => p.file === n.file && p.page === n.page);
          const where = `${n.page || n.file}${n.element ? ' · ' + n.element : ''}`;
          ul.appendChild(html('li', {}, [
            n.element && page
              ? html('button', { type: 'button', class: 'link mono', text: where, title: `Show ${n.element} on ${n.page}`, onclick: () => this.gotoElement(page, n.element) })
              : html('span', { class: 'mono', text: where }),
            html('span', { class: 'msg', text: n.reason }),
          ]));
        }
        grp.appendChild(ul);
        box.appendChild(grp);
      }
      host.appendChild(box);
    }
  }

  // Finding marks on the canvas select their finding. The diagram draws one
  // mark per finding whose element it holds, in findings order.
  wireFindingMarks(page) {
    const all = this.design.check.findings || [];
    const mine = this.design.findingsFor(page).filter((f) => this.diagram.blocks.has(f.element) || this.diagram.edges.has(f.element));
    const marks = [...this.diagram.svg.querySelectorAll('.finding-mark')];
    if (marks.length !== mine.length) return;
    marks.forEach((m, k) => {
      const f = mine[k];
      const i = all.indexOf(f);
      if (!m.dataset.element) m.dataset.element = f.element;
      m.setAttribute('tabindex', '0');
      m.setAttribute('role', 'button');
      m.setAttribute('aria-label', `${f.rule} finding on ${f.element}: show it in the findings list`);
      const go = (e) => { e.stopPropagation(); e.preventDefault(); this.gotoFinding(f, page, i); };
      m.addEventListener('click', go);
      m.addEventListener('keydown', (e) => { if (e.key === 'Enter' || e.key === ' ') go(e); });
    });
  }

  gotoFindingOf(page, element) {
    const all = this.design.check.findings || [];
    const i = all.findIndex((f) => f.file === page.file && f.page === page.page && f.element === element);
    if (i >= 0) this.gotoFinding(all[i], page, i);
  }

  markFinding(i, page) {
    document.querySelectorAll('#findings .finding.cur').forEach((n) => { n.classList.remove('cur'); n.querySelector('.finding-go').removeAttribute('aria-current'); });
    this.selectedFinding = null;
    if (i === null || i === undefined) return;
    const item = document.querySelector(`#findings .finding[data-index="${i}"]`);
    if (!item) return;
    item.classList.add('cur');
    item.querySelector('.finding-go').setAttribute('aria-current', 'true');
    const det = item.querySelector('details');
    if (det) det.open = true;
    item.scrollIntoView({ block: 'nearest' });
    this.selectedFinding = { index: i, key: page ? pageKey(page) : null };
  }

  gotoFinding(f, page, i) {
    if (!page) { this.markFinding(i); this.status(`Finding on ${f.file}#${f.page}: that page is not in this view.`, 'warn'); return; }
    if (!this.gotoElement(page, f.element)) { this.markFinding(i, page); return; }
    this.markFinding(i, page);
  }

  // Show a page and select, flash and reveal one of its elements.
  gotoElement(page, element) {
    const key = pageKey(page);
    const inst = this.view && this.view.key === key ? this.view.inst : this.design.instancesOf(page.module)[0];
    if (!inst) { this.status(`No instance of ${page.module} in this design.`, 'warn'); return false; }
    this.show(key, inst, true);
    const type = this.diagram.blocks.has(element) ? 'block' : this.diagram.edges.has(element) ? 'edge' : null;
    if (!type) return true;
    this.diagram.select(type, element);
    this.diagram.flash(type, element);
    const c = this.diagram.center(type, element);
    if (c) this.stage.reveal(c.x, c.y);
    return true;
  }
}

// A finding's message as a short summary and its evidence. "X does not
// connect to Y: a; b; c" becomes "X does not connect to Y: 3 problems" with
// a, b and c as rows; another long message is cut at its first clause.
function messageParts(msg) {
  msg = msg || '';
  const i = msg.indexOf(': ');
  const items = i >= 20 && !msg.slice(0, i).includes('"') ? msg.slice(i + 2).split('; ') : [];
  if (items.length >= 2) return { summary: `${msg.slice(0, i)}: ${items.length} problems`, head: msg.slice(0, i) + ':', items };
  const j = msg.indexOf('; ');
  if (j > 0 && j < 200) return { summary: msg.slice(0, j) + '…', head: msg, items: [] };
  if (msg.length > 160) return { summary: msg.slice(0, msg.lastIndexOf(' ', 140)) + '…', head: msg, items: [] };
  return { summary: msg, head: null, items: [] };
}

function evidenceOf(m) {
  if (!m.head) return null;
  if (!m.items.length) return html('p', { class: 'msg', text: m.head });
  return html('div', {}, [html('p', { class: 'msg', text: m.head }), html('ul', { class: 'ev-list' }, m.items.map((p) => html('li', { class: 'mono', text: p })))]);
}

function hasFiles(e) { return e.dataTransfer && [...(e.dataTransfer.types || [])].includes('Files'); }
