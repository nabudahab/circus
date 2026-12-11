// A stand-in for the WebAssembly `Session` (docs/contracts.md, "WebAssembly
// API") so the viewer can be developed and screenshotted without the engine.
// It ignores the waveform bytes it is given and plays a fixed run instead: a
// cycle simulation of the bundle's own implementation graph, so values and
// trace steps agree with the RTL text in the bundle.

const PERIOD = 10;         // ns
const RESET_RELEASE = 22;  // rst_n rises
const END = 262;
const SCOPES = ['TOP.tb.dut', 'TOP.tb.ref_model.dut'];
const UNRECORDED = new Set(['soc.u_rom.mem', 'soc.u_uart.baud_cnt']);

// The ROM image: 16 words; the rest of the memory is x.
const PROGRAM = [
  0x00100093, 0x04100023, 0x00208113, 0x04200023,
  0x01c0006f, 0x00000013, 0x00000013, 0x00000013,
  0x00000013, 0x00000013, 0x00000013, 0x00000013,
  0x04300023, 0x00000013, 0x00000013, 0x00000013,
].map(BigInt);

const mask = (w) => (1n << BigInt(w)) - 1n;

function parseConst(text) {
  const m = /^(\d+)?'([sS]?)([bodhBODH])([0-9a-fA-FxXzZ_?]+)$/.exec(text);
  if (!m) return { v: BigInt(text), w: 32 };
  const digits = m[4].replace(/_/g, '');
  const w = m[1] ? Number(m[1]) : 32;
  if (/[xXzZ?]/.test(digits)) return { v: null, w };
  const base = { b: 2, o: 8, d: 10, h: 16 }[m[3].toLowerCase()];
  let v = 0n;
  for (const ch of digits) v = v * BigInt(base) + BigInt(parseInt(ch, base));
  return { v: v & mask(w), w };
}

function fmt(v) { return v === null || v === undefined ? 'x' : '0x' + v.toString(16); }

export function exprText(e) {
  if (e.sig !== undefined) return e.bits ? `${e.sig}[${e.bits[0]}:${e.bits[1]}]` : e.sig;
  if (e.const !== undefined) return e.const;
  const a = (e.args || []).map(exprText);
  switch (e.op) {
    case 'not': return '!' + a[0];
    case 'bnot': return '~' + a[0];
    case 'neg': return '-' + a[0];
    case 'concat': return '{' + a.join(', ') + '}';
    case 'cond': return `${a[0]} ? ${a[1]} : ${a[2]}`;
    case 'index': return `${a[0]}[${a[1]}]`;
    case 'opaque': return e.text;
    default: {
      const sym = { and: '&&', or: '||', band: '&', bor: '|', bxor: '^', eq: '==', ne: '!=', lt: '<', le: '<=', gt: '>', ge: '>=', add: '+', sub: '-', mul: '*', shl: '<<', shr: '>>', ashr: '>>>' }[e.op] || e.op;
      return a.join(` ${sym} `);
    }
  }
}

export class MockSession {
  static new(viewJson) { return new MockSession(viewJson); }

  constructor(viewJson) {
    const bundle = JSON.parse(viewJson);
    if (bundle.schema !== 'circus-view/1') throw new Error(`unsupported bundle schema ${bundle.schema}`);
    this.graph = bundle.graph;
    this.top = bundle.manifest.top;
    this.instances = [];
    const walk = (path, module, parent, decl) => {
      this.instances.push({ path, module, parent, decl });
      for (const i of this.graph.modules[module].instances || []) walk(path + '.' + i.name, i.module, path, i);
    };
    walk(this.top, this.top, null, null);
    this.byPath = new Map(this.instances.map((i) => [i.path, i]));
    this.run = null;
    this.scope = null;
  }

  /* ---------- the WebAssembly API ---------- */

  open_waveform(bytes, name) {
    if (!bytes || !bytes.length) throw new Error(`${name}: the file is empty`);
    this.run = this.simulate();
    this.scope = null;
    return JSON.stringify({ scopes: SCOPES, scope: null, start: 0, end: END, timescale: '1ns' });
  }

  set_scope(scope) {
    if (!this.run) return 'no waveform is open';
    if (!SCOPES.includes(scope)) return `${scope} is not a scope of this waveform; candidates: ${SCOPES.join(', ')}`;
    this.scope = scope;
    return '';
  }

  clocks() {
    this.ready();
    return JSON.stringify([{ path: this.top + '.clk', waveform: this.waveName(this.top + '.clk') }]);
  }

  edges(clockPath, start, end) {
    this.ready();
    const s = Number(start), e = Number(end);
    if (clockPath !== this.top + '.clk') throw new Error(`${clockPath} is not a clock of this design`);
    return JSON.stringify(this.run.edges.filter((t) => t >= s && t <= e));
  }

  values(pathsJson, time) {
    this.ready();
    const t = Number(time);
    return JSON.stringify(JSON.parse(pathsJson).map((path) => {
      const width = this.widthOfPath(path);
      if (width === null) return { path, waveform: this.waveName(path), value: 'no-data', width, range: null, recorded_width: null, missing: `the design has no signal \`${path}\`` };
      if (UNRECORDED.has(path)) return { path, waveform: this.waveName(path), value: 'no-data', width, range: null, recorded_width: null, missing: `no data: the waveform has no signal \`${this.waveName(path)}\`` };
      return { path, waveform: this.waveName(path), value: fmt(this.at(t).get(path)), width, range: width > 1 ? `[${width - 1}:0]` : null, recorded_width: width, missing: null };
    }));
  }

  trace(path, time) {
    this.ready();
    return JSON.stringify(this.traceStep(path, Number(time)));
  }

  /* ---------- helpers ---------- */

  ready() {
    if (!this.run) throw new Error('no waveform is open');
    if (!this.scope) throw new Error('no scope is set');
  }

  waveName(path) { return this.scope + path.slice(this.top.length); }

  split(path) {
    const parts = path.split('.');
    for (let n = parts.length - 1; n > 0; n--) {
      const inst = this.byPath.get(parts.slice(0, n).join('.'));
      if (inst) return { inst, name: parts.slice(n).join('.') };
    }
    return { inst: null, name: path };
  }

  width(module, name) {
    const m = this.graph.modules[module];
    const d = (m.ports || []).find((p) => p.name === name) || (m.signals || []).find((s) => s.name === name);
    return d ? d.width : null;
  }

  widthOfPath(path) {
    const { inst, name } = this.split(path);
    return inst ? this.width(inst.module, name) : null;
  }

  // State after every event at or before t.
  at(t) {
    const snaps = this.run.snaps;
    let lo = 0, hi = snaps.length - 1;
    while (lo < hi) { const mid = (lo + hi + 1) >> 1; if (snaps[mid].t <= t) lo = mid; else hi = mid - 1; }
    return snaps[lo].state;
  }

  eval(e, inst, state) {
    if (e.sig !== undefined) {
      const full = this.width(inst.module, e.sig) ?? 32;
      const v = state.get(inst.path + '.' + e.sig);
      if (!e.bits) return { v: v ?? null, w: full };
      const w = e.bits[0] - e.bits[1] + 1;
      return { v: v === null || v === undefined ? null : (v >> BigInt(e.bits[1])) & mask(w), w };
    }
    if (e.const !== undefined) return parseConst(e.const);
    if (e.op === 'opaque') {
      // The ROM read: mem[addr[7:2]].
      const addr = state.get(inst.path + '.addr');
      if (addr === null || addr === undefined) return { v: null, w: 32 };
      const i = Number((addr >> 2n) & 63n);
      return { v: i < PROGRAM.length ? PROGRAM[i] : null, w: 32 };
    }
    const a = (e.args || []).map((x) => this.eval(x, inst, state));
    const anyX = a.some((x) => x.v === null);
    const w = Math.max(...a.map((x) => x.w), 1);
    switch (e.op) {
      case 'not': return { v: anyX ? null : a[0].v === 0n ? 1n : 0n, w: 1 };
      case 'bnot': return { v: anyX ? null : ~a[0].v & mask(a[0].w), w: a[0].w };
      case 'and': return { v: anyX ? null : a[0].v && a[1].v ? 1n : 0n, w: 1 };
      case 'or': return { v: anyX ? null : a[0].v || a[1].v ? 1n : 0n, w: 1 };
      case 'band': return { v: anyX ? null : a[0].v & a[1].v, w };
      case 'bor': return { v: anyX ? null : a[0].v | a[1].v, w };
      case 'bxor': return { v: anyX ? null : a[0].v ^ a[1].v, w };
      case 'eq': return { v: anyX ? null : a[0].v === a[1].v ? 1n : 0n, w: 1 };
      case 'ne': return { v: anyX ? null : a[0].v !== a[1].v ? 1n : 0n, w: 1 };
      case 'add': return { v: anyX ? null : (a[0].v + a[1].v) & mask(w), w };
      case 'sub': return { v: anyX ? null : (a[0].v - a[1].v) & mask(w), w };
      case 'concat': {
        let v = 0n, tw = 0;
        for (const x of a) { tw += x.w; v = x.v === null || v === null ? null : (v << BigInt(x.w)) | x.v; }
        return { v, w: tw };
      }
      case 'cond': return a[0].v === null ? { v: null, w } : a[0].v ? a[1] : a[2];
      case 'index': return { v: anyX ? null : (a[0].v >> a[1].v) & 1n, w: 1 };
      default: return { v: null, w };
    }
  }

  // The assignment to `target` that applies in `state`: the last one in source
  // order whose guards all hold. { a, x } where x means a guard was x.
  applicable(inst, target, kind, state) {
    const list = this.graph.modules[inst.module].assignments.filter((a) => a.target === target && a.kind === kind);
    let pick = null;
    for (const a of list) {
      let ok = true, x = false;
      for (const c of a.conditions) {
        const v = this.eval(c.expr, inst, state).v;
        if (v === null) { x = true; break; }
        if ((v !== 0n) !== c.taken) { ok = false; break; }
      }
      if (x) return { a, x: true };
      if (ok) pick = { a, x: false };
    }
    return pick;
  }

  settle(state) {
    for (let iter = 0; iter < 64; iter++) {
      let changed = false;
      const set = (path, v, w) => {
        const nv = v === null ? null : v & mask(w);
        if (state.get(path) !== nv) { state.set(path, nv); changed = true; }
      };
      for (const inst of this.instances) {
        const m = this.graph.modules[inst.module];
        for (const child of m.instances || []) {
          const cm = this.graph.modules[child.module];
          for (const conn of child.connections) {
            const port = cm.ports.find((p) => p.name === conn.port);
            const cpath = inst.path + '.' + child.name + '.' + conn.port;
            if (port.dir === 'in') set(cpath, this.eval(conn.expr, inst, state).v, port.width);
            else if (conn.expr.sig) set(inst.path + '.' + conn.expr.sig, state.get(cpath) ?? null, port.width);
          }
        }
        const targets = [...new Set(m.assignments.filter((a) => a.kind === 'comb').map((a) => a.target))];
        for (const tgt of targets) {
          const hit = this.applicable(inst, tgt, 'comb', state);
          if (!hit) continue;
          set(inst.path + '.' + tgt, hit.x ? null : this.eval(hit.a.rhs, inst, state).v, this.width(inst.module, tgt));
        }
        for (const r of m.registers) {
          if (r.reset && r.reset.kind === 'async' && this.resetActive(inst, r, state)) {
            set(inst.path + '.' + r.signal, parseConst(r.reset.value).v, this.width(inst.module, r.signal));
          }
        }
      }
      if (!changed) return;
    }
  }

  resetActive(inst, r, state) {
    const v = state.get(inst.path + '.' + r.reset.signal);
    if (v === null || v === undefined) return false;
    return r.reset.active === 'low' ? v === 0n : v === 1n;
  }

  clockEdge(state) {
    const pre = new Map(state);
    for (const inst of this.instances) {
      for (const r of this.graph.modules[inst.module].registers) {
        const hit = this.applicable(inst, r.signal, 'seq', pre);
        if (!hit) continue;
        const v = hit.x ? null : this.eval(hit.a.rhs, inst, pre).v;
        state.set(inst.path + '.' + r.signal, v === null ? null : v & mask(this.width(inst.module, r.signal)));
      }
    }
  }

  simulate() {
    const state = new Map();
    const top = this.top;
    state.set(top + '.clk', 0n);
    state.set(top + '.rst_n', 0n);
    this.settle(state);
    const snaps = [{ t: 0, state: new Map(state) }];
    const edges = [];
    const events = [];
    for (let t = PERIOD / 2; t <= END; t += PERIOD / 2) events.push(t);
    events.push(RESET_RELEASE);
    events.sort((a, b) => a - b);
    for (const t of events) {
      if (t === RESET_RELEASE) state.set(top + '.rst_n', 1n);
      else {
        const rising = (t / (PERIOD / 2)) % 2 === 1;
        state.set(top + '.clk', rising ? 1n : 0n);
        this.settle(state);
        if (rising) { this.clockEdge(state); edges.push(t); }
      }
      this.settle(state);
      snaps.push({ t, state: new Map(state) });
    }
    return { snaps, edges };
  }

  /* ---------- tracing ---------- */

  traceStep(path, time) {
    const { inst, name } = this.split(path);
    const value = (p, t) => (UNRECORDED.has(p) ? 'no-data' : fmt(this.at(t).get(p)));
    const step = { path, time, value: value(path, time), element: 'unknown', module: inst ? inst.module : null, instance: inst ? inst.path : null, assignment: null, branch: [], source: null, inputs: [], notes: [] };
    if (!inst || this.width(inst.module, name) === null) { step.notes.push(`${path} is not a signal of this design`); return step; }
    const m = this.graph.modules[inst.module];
    const port = (m.ports || []).find((p) => p.name === name);

    // A top-level input: driven by the testbench.
    if (port && port.dir === 'in' && !inst.parent) {
      step.element = 'input';
      step.source = port.source;
      return step;
    }
    // A child's input port: the other side is the parent's connection.
    if (port && port.dir === 'in') {
      const parent = this.byPath.get(inst.parent);
      const conn = inst.decl.connections.find((c) => c.port === name);
      step.element = 'port';
      step.module = parent.module;
      step.instance = parent.path;
      step.source = inst.decl.source;
      step.inputs = conn.sources.map((s) => ({ path: parent.path + '.' + s, time, value: value(parent.path + '.' + s, time) }));
      return step;
    }
    // A signal driven by a child's output port.
    for (const child of m.instances || []) {
      const cm = this.graph.modules[child.module];
      const conn = child.connections.find((c) => c.expr.sig === name && (cm.ports.find((p) => p.name === c.port) || {}).dir === 'out');
      if (conn) {
        const cp = inst.path + '.' + child.name + '.' + conn.port;
        step.element = 'port';
        step.source = child.source;
        step.inputs = [{ path: cp, time, value: value(cp, time) }];
        return step;
      }
    }
    const reg = m.registers.find((r) => r.signal === name);
    if (reg) return this.traceRegister(step, inst, reg, time, value);

    const now = this.at(time);
    const hit = this.applicable(inst, name, 'comb', now);
    if (!hit) { step.notes.push(`no assignment drives ${name}`); return step; }
    step.element = 'comb';
    this.describe(step, inst, hit.a, now, time, value);
    if (hit.x) step.notes.push('a guard is x, so no branch is known to apply');
    return step;
  }

  describe(step, inst, a, state, inputTime, value) {
    step.assignment = a.id;
    step.source = a.source;
    step.branch = a.conditions.map((c) => ({ expr: exprText(c.expr), value: fmt(this.eval(c.expr, inst, state).v), taken: c.taken }));
    step.inputs = [...a.sources].sort().map((s) => ({ path: inst.path + '.' + s, time: inputTime, value: value(inst.path + '.' + s, inputTime) }));
    if (JSON.stringify(a.rhs).includes('"opaque"')) step.notes.push('rhs not evaluated: opaque expression');
  }

  traceRegister(step, inst, reg, time, value) {
    step.element = 'register';
    const now = this.at(time);
    if (reg.reset) {
      const rpath = inst.path + '.' + reg.reset.signal;
      step.reset = { signal: rpath, value: value(rpath, time), active: reg.reset.active, kind: reg.reset.kind, reset_value: reg.reset.value };
    }
    const edges = this.run.edges.filter((t) => t <= time);
    if (reg.reset && reg.reset.kind === 'async' && this.resetActive(inst, reg, now)) {
      const a = this.graph.modules[inst.module].assignments.find((x) => x.target === reg.signal && x.reset);
      const edgeTime = edges.length ? edges[edges.length - 1] : 0;
      this.describe(step, inst, a, now, time, value);
      step.inputs = [];
      step.load = { edge_time: edgeTime, enable: null, reset: true };
      return step;
    }
    for (let i = edges.length - 1; i >= 0; i--) {
      const e = edges[i];
      const pre = this.at(e - 1);
      const hit = this.applicable(inst, reg.signal, 'seq', pre);
      if (!hit) continue;
      this.describe(step, inst, hit.a, pre, e - 1, value);
      const guards = hit.a.conditions.filter((c) => c.taken && !(hit.a.reset));
      const enable = guards.length ? fmt(this.eval(guards[guards.length - 1].expr, inst, pre).v) : null;
      step.load = { edge_time: e, enable, reset: !!hit.a.reset };
      if (hit.a.reset) step.inputs = [];
      if (hit.x) step.notes.push('a guard was x at this edge');
      return step;
    }
    step.notes.push(`${reg.signal} was never loaded before this time, so its value is the initial x`);
    step.source = reg.source;
    return step;
  }
}
