// The viewer application: page list, canvas, cycle stepper, findings, trace
// and source panels. `start(SessionClass)` runs it over the embedded bundle.

import { html, clear, valueClass, formatValue, formatTime, recall, remember, reducedMotion, sortBy } from './util.js';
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

class App {
  constructor(bundle, engine) {
    this.design = new Design(bundle);
    this.engine = engine;
    this.wave = null;        // { name, scope, start, end, timescale }
    this.clocks = [];
    this.clock = null;
    this.times = [];
    this.cycle = 0;
    this.view = null;        // { key, inst }
    this.diagram = null;
    this.trail = [];         // [{ step, wave, view }]
    this.selected = null;
    this.valueCache = new Map();
    this.playing = null;

    this.stage = new Stage($('#stage'));
    $('#stage-controls').appendChild(this.stage.controls);
    this.tracePanel = new TracePanel($('#trace-body'), {
      design: this.design,
      onStepBack: (inp) => this.stepBack(inp),
      onJump: (i) => this.jumpTrail(i),
      onOpenPage: (v) => this.show(v.key, v.inst),
      onClear: () => this.clearTrace(),
    });
    this.sourcePanel = new SourcePanel($('#source-body'), this.design);
    this.installChrome();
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
    document.addEventListener('keydown', (e) => {
      const t = e.target;
      if (e.ctrlKey || e.metaKey || e.altKey) return;
      if (t && (t.tagName === 'INPUT' && t.type !== 'range' || t.tagName === 'SELECT' || t.tagName === 'TEXTAREA')) return;
      if (e.key === 'ArrowRight') { this.setCycle(this.cycle + 1, true); e.preventDefault(); }
      else if (e.key === 'ArrowLeft') { this.setCycle(this.cycle - 1, true); e.preventDefault(); }
      else if (e.key === 'Home' && t.type !== 'range') { this.setCycle(0, false); }
      else if (e.key === 'End' && t.type !== 'range') { this.setCycle(this.times.length - 1, false); }
      else if (e.key === 'Escape' && this.trail.length) { this.clearTrace(); }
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

  status(text, kind) {
    const el = $('#status');
    el.textContent = text || '';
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

  openBytes(bytes, name, scope) {
    this.stopPlay();
    let info;
    try { info = this.engine.openWaveform(bytes, name); } catch (e) { this.status(`${name}: ${errorText(e)}`, 'error'); return; }
    this.wave = { name, scope: info.scope || null, start: Number(info.start), end: Number(info.end), timescale: info.timescale, scopes: info.scopes || [] };
    this.valueCache.clear();
    this.clearTrace();
    $('#wave-name').textContent = name;
    if (scope) this.chooseScope(scope);
    else if (info.scope) this.waveReady();
    else if (!this.wave.scopes.length) {
      this.status(`${name}: no scope in this waveform matches the ports of ${this.design.top}. Open a waveform of this design.`, 'error');
      this.renderRun();
    } else this.promptScope(this.wave.scopes);
  }

  promptScope(scopes) {
    const dlg = $('#scope-dialog');
    const list = clear($('#scope-list'));
    sortBy(scopes, (s) => s).forEach((s, i) => {
      list.appendChild(html('label', { class: 'scope-opt' }, [
        html('input', { type: 'radio', name: 'scope', value: s, checked: i === 0 }), html('code', { text: s }),
      ]));
    });
    $('#scope-top').textContent = this.design.top;
    dlg.returnValue = '';
    dlg.onclose = () => {
      if (dlg.returnValue !== 'ok') { this.status('No scope chosen; values are not shown.', 'warn'); this.renderRun(); return; }
      const picked = list.querySelector('input:checked');
      if (picked) this.chooseScope(picked.value);
    };
    if (dlg.showModal) dlg.showModal(); else dlg.setAttribute('open', '');
  }

  chooseScope(scope) {
    let err;
    try { err = this.engine.setScope(scope); } catch (e) { err = errorText(e); }
    if (err) { this.status(`Scope ${scope}: ${err}`, 'error'); this.renderRun(); return; }
    this.wave.scope = scope;
    this.waveReady();
  }

  waveReady() {
    try { this.clocks = this.engine.clocks(); } catch (e) { this.status('Clocks: ' + errorText(e), 'error'); this.clocks = []; }
    const sel = clear($('#clock'));
    for (const c of this.clocks) sel.appendChild(html('option', { value: c.path, text: c.path }));
    this.status(`${this.wave.name} · scope ${this.wave.scope}`);
    if (this.clocks.length) this.setClock(this.clocks[0].path);
    else { this.times = []; this.status('No clock of this design was found in the waveform; there are no cycles to step.', 'warn'); this.renderRun(); }
  }

  setClock(path) {
    this.clock = path;
    $('#clock').value = path;
    try { this.times = this.engine.edges(path, this.wave.start, this.wave.end); } catch (e) { this.times = []; this.status('Edges: ' + errorText(e), 'error'); }
    const slider = $('#cycle');
    slider.max = String(Math.max(0, this.times.length - 1));
    this.cycle = Math.min(this.cycle, Math.max(0, this.times.length - 1));
    this.renderRun();
    this.refresh(false);
  }

  get time() { return this.times.length ? this.times[this.cycle] : null; }
  get prevTime() { return this.times.length && this.cycle > 0 ? this.times[this.cycle - 1] : null; }

  setCycle(i, flow) {
    if (!this.times.length) return;
    const next = Math.max(0, Math.min(this.times.length - 1, i));
    if (next === this.cycle && flow) return;
    this.cycle = next;
    $('#cycle').value = String(next);
    this.renderRun();
    this.refresh(flow);
    if (this.trail.length) this.retrace();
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
    for (const id of ['cycle', 'first', 'prev', 'next', 'last', 'play', 'clock']) $('#' + id).disabled = !has && id !== 'clock' || (id === 'clock' && !this.clocks.length);
    $('#cycle-readout').textContent = has
      ? `cycle ${this.cycle} / ${this.times.length - 1} · ${formatTime(this.time, this.wave.timescale)}`
      : this.wave ? 'no cycles' : 'no waveform';
    document.body.classList.toggle('no-wave', !this.wave);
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
      for (const p of need) if (!this.valueCache.has(time + '|' + p)) this.valueCache.set(time + '|' + p, { path: p, value: 'no-data', waveform: null, width: null });
    }
    for (const p of paths) out.set(p, this.valueCache.get(time + '|' + p));
    return out;
  }

  provenance(rec, time) {
    if (!rec || rec.value === 'no-data' || !rec.waveform) return `${rec ? rec.path : ''}: no data in the waveform`;
    const range = rec.width > 1 ? `[${rec.width - 1}:0]` : '';
    return `${rec.path}\n${rec.waveform}${range} at ${formatTime(time, this.wave.timescale)}`;
  }

  frame() {
    const view = this.view, page = this.currentPage();
    if (!page || this.time === null || !this.wave || !this.wave.scope) return null;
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
    const now = this.valuesAt([...all], this.time);
    const before = this.prevTime === null ? null : this.valuesAt([...all], this.prevTime);
    const changed = (p) => before !== null && before.get(p) && now.get(p) && before.get(p).value !== now.get(p).value;
    const f = { blocks: {}, edges: {} };
    for (const [id, ps] of blockPaths) {
      f.blocks[id] = ps.map((p) => {
        const r = now.get(p);
        return { path: p, short: p.split('.').pop(), text: formatValue(r.value, r.width), cls: valueClass(r.value), changed: changed(p), title: this.provenance(r, this.time) };
      });
    }
    for (const [id, ps] of edgePaths) {
      if (!ps.length) continue;
      const r = now.get(ps[0]);
      const text = formatValue(r.value, r.width) + (ps.length > 1 ? ` +${ps.length - 1}` : '');
      f.edges[id] = { path: ps[0], text, cls: valueClass(r.value), lit: ps.some(changed), title: ps.map((p) => this.provenance(now.get(p), this.time)).join('\n') };
    }
    return f;
  }

  refresh(flow) {
    if (!this.diagram) return;
    this.diagram.setFrame(this.frame(), flow ? { span: PULSE_MS } : null);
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
        onPick: (type, id) => this.pick(type, id),
        onOpen: (id) => this.openBlock(id),
      });
      this.stage.show(this.diagram.svg, this.diagram.width, this.diagram.height);
      this.diagram.fit();
      this.diagram.markFindings(this.design.findingsFor(page));
      this.selected = null;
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

  /* ---------- picking and tracing ---------- */

  pick(type, id) {
    const page = this.currentPage();
    if (type === 'value') { this.startTrace(id); return; }
    this.diagram.select(type, id);
    this.selected = { type, id };
    if (type === 'block') {
      const child = this.design.blockInstance(page, this.view.inst, id);
      if (child) {
        this.tracePanel.renderInstance(child, this.design.pagesOf(child.module).map((p) => ({ key: pageKey(p), inst: child.path, page: p })));
        return;
      }
      const ps = this.design.blockPaths(page, this.view.inst, id);
      if (ps.length) this.startTrace(ps[0]);
      else this.tracePanel.renderEmpty('This block binds no signal, so it has no value to trace.');
    } else if (type === 'edge') {
      const ps = this.design.edgePaths(page, this.view.inst, id).from;
      if (ps.length) this.startTrace(ps[0]);
      else this.tracePanel.renderEmpty('This edge binds no signal, so it has no value to trace.');
    }
  }

  runTrace(path, time) {
    if (time === null || !this.wave || !this.wave.scope) {
      this.tracePanel.renderEmpty('Open a waveform and step to a cycle to trace a value.');
      return null;
    }
    let step;
    try { step = this.engine.trace(path, time); } catch (e) { this.status(`Trace of ${path}: ${errorText(e)}`, 'error'); return null; }
    const rec = this.valuesAt([path], time).get(path);
    return { step, wave: rec && rec.waveform ? rec : null, origin: { path, time } };
  }

  startTrace(path) {
    const t = this.runTrace(path, this.time);
    if (!t) return;
    this.trail = [t];
    this.afterTrace(false);
  }

  stepBack(inp) {
    const t = this.runTrace(inp.path, Number(inp.time));
    if (!t) return;
    this.trail.push(t);
    this.afterTrace(true);
  }

  jumpTrail(i) {
    this.trail = this.trail.slice(0, i + 1);
    this.afterTrace(true);
  }

  // Re-run the trail's first step at the new cycle; deeper steps depended on the old one.
  retrace() {
    const first = this.trail[0];
    const t = this.runTrace(first.origin.path, this.time);
    this.trail = t ? [t] : [];
    if (t) this.afterTrace(false, true);
    else { this.tracePanel.renderEmpty(); this.sourcePanel.render(null); this.applyTrace(); }
  }

  clearTrace() {
    this.trail = [];
    this.tracePanel.renderEmpty();
    this.sourcePanel.render(null);
    this.applyTrace();
  }

  afterTrace(follow, quiet) {
    const cur = this.trail[this.trail.length - 1];
    if (follow) {
      // Switch page when the trace crosses into a child or parent module.
      const where = this.design.bestView(cur.step.path, this.view);
      if (where && (where.key !== this.view.key || where.inst !== this.view.inst)) this.show(where.key, where.inst, true);
    }
    this.tracePanel.focusFirst = follow;
    this.tracePanel.render(this.trail, this.wave && this.wave.timescale);
    this.sourcePanel.render(cur.step, (paths, time) => [...this.valuesAt(paths, time).values()], this.wave && this.wave.timescale);
    this.applyTrace();
    if (!quiet) this.revealCurrent();
  }

  // Highlight every trail step drawn on the current page and instance.
  applyTrace() {
    if (!this.diagram) return;
    if (!this.trail.length) { this.diagram.setTrace(null); return; }
    const blocks = new Map(), edges = new Map();
    this.trail.forEach((t, i) => {
      const last = i === this.trail.length - 1;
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
    const cur = this.trail[this.trail.length - 1];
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
    if (!findings.length) host.appendChild(html('p', { class: 'muted small', text: 'No findings.' }));
    for (const f of findings) {
      const page = this.design.pages.find((p) => p.file === f.file && p.page === f.page);
      host.appendChild(html('button', {
        type: 'button', class: 'finding', onclick: (e) => this.gotoFinding(f, page, e.currentTarget),
        title: f.source ? `${f.source.file}:${f.source.line}` : '',
      }, [
        html('span', { class: 'rule', text: f.rule }),
        html('span', { class: 'where mono', text: `${f.page} · ${f.element}` }),
        html('span', { class: 'msg', text: f.message }),
      ]));
    }
    if (notChecked.length) {
      host.appendChild(html('h4', { class: 'not-run-head', text: 'Not run' }));
      for (const n of notChecked) {
        host.appendChild(html('div', { class: 'not-run' }, [
          html('span', { class: 'rule', text: n.rule }), html('span', { class: 'where mono', text: n.page || '' }), html('span', { class: 'msg', text: n.reason }),
        ]));
      }
    }
  }

  gotoFinding(f, page, button) {
    document.querySelectorAll('.finding.cur').forEach((n) => n.classList.remove('cur'));
    if (button) button.classList.add('cur');
    if (!page) { this.status(`Finding on ${f.file}#${f.page}: that page is not in this view.`, 'warn'); return; }
    const key = pageKey(page);
    const inst = this.view && this.view.key === key ? this.view.inst : this.design.instancesOf(page.module)[0];
    if (!inst) { this.status(`No instance of ${page.module} in this design.`, 'warn'); return; }
    this.show(key, inst, true);
    const type = this.diagram.blocks.has(f.element) ? 'block' : this.diagram.edges.has(f.element) ? 'edge' : null;
    if (!type) return;
    this.diagram.select(type, f.element);
    this.diagram.flash(type, f.element);
    const c = this.diagram.center(type, f.element);
    if (c) this.stage.reveal(c.x, c.y);
  }
}

function hasFiles(e) { return e.dataTransfer && [...(e.dataTransfer.types || [])].includes('Files'); }

