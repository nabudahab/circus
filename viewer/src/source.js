// The source panel: the RTL file of a trace step, its line highlighted, every
// signal on that line annotated with its value and the time it was sampled,
// and the guards of the taken branch marked.

import { html, clear, valueClass, formatValue, formatTime, provenanceLines, recall, remember } from './util.js';

const KEYWORDS = new Set(('module endmodule input output inout logic wire reg always always_ff always_comb always_latch assign ' +
  'if else case casez casex endcase default begin end posedge negedge or and not parameter localparam typedef struct ' +
  'enum packed function endfunction return for generate endgenerate genvar interface endinterface modport unique priority').split(' '));

function norm(s) { return String(s).replace(/\s+/g, ''); }

// Split a line into identifier, number, comment and other tokens, with their columns.
function tokens(line) {
  const out = [];
  const re = /(\/\/.*$)|([A-Za-z_][A-Za-z0-9_$]*)|(\d*'[sS]?[bodhBODH][0-9a-fA-FxXzZ_?]+|\d+)|(\s+)|(.)/g;
  let m;
  while ((m = re.exec(line))) {
    const at = m.index;
    if (m[1]) out.push({ t: 'comment', s: m[1], at });
    else if (m[2]) out.push({ t: KEYWORDS.has(m[2]) ? 'kw' : 'id', s: m[2], at });
    else if (m[3]) out.push({ t: 'num', s: m[3], at });
    else out.push({ t: 'other', s: m[0], at });
  }
  return out;
}

// Scroll the code box so a line sits in its middle. offsetTop would count
// from the nearest positioned ancestor, not the code box.
function centerLine(box, row) {
  const r = row.getBoundingClientRect(), b = box.getBoundingClientRect();
  box.scrollTop = Math.max(0, box.scrollTop + r.top - b.top - (box.clientHeight - r.height) / 2);
}

// The exact span of a source reference, when the engine sends one:
// { line, col, end_line, end_col } with 1-based columns, end exclusive.
function spanOf(src) {
  const col = src.col ?? src.column;
  const endCol = src.end_col ?? src.end_column;
  if (!col) return null;
  return { line: src.line, col, endLine: src.end_line || src.line, endCol: endCol || null };
}

// The columns of a guard's range on line n, or null without columns.
function guardCols(b, n) {
  const s = b.source && spanOf(b.source);
  if (!s) return null;
  return { from: n === s.line ? s.col - 1 : 0, to: n === s.endLine && s.endCol ? s.endCol - 1 : Infinity, taken: b.taken };
}

export class SourcePanel {
  constructor(host, design) {
    this.host = host;
    this.design = design;
    this.wrap = recall('circus-src-wrap') === '1';
    this.render(null);
  }

  // step: a TraceStep, or null. values(paths, time) returns value records.
  render(step, values, timescale) {
    clear(this.host);
    this.timescale = timescale;
    const src = step && step.source;
    const text = src && this.design.graph.files ? this.design.graph.files[src.file] : null;
    if (!step || !src) {
      this.host.appendChild(html('p', { class: 'empty', text: step ? 'This trace step has no source line.' : 'Trace a value to see the RTL line that produced it.' }));
      return;
    }
    const sample = this.annotationTime(step);
    const wrapBtn = html('button', {
      type: 'button', class: 'link small src-wrap', 'aria-pressed': String(this.wrap), text: 'Wrap lines',
      onclick: () => { this.wrap = !this.wrap; remember('circus-src-wrap', this.wrap ? '1' : ''); wrapBtn.setAttribute('aria-pressed', String(this.wrap)); pre.classList.toggle('wrap', this.wrap); if (target) centerLine(pre, target); },
    });
    const head = html('div', { class: 'src-head' }, [
      html('span', { class: 'src-file', text: `${src.file}:${src.line}` }),
      step.instance ? html('span', { class: 'muted', text: ` ${step.instance} (${step.module})` }) : null,
      html('span', { class: 'muted', text: sample === step.time
        ? ` at ${formatTime(step.time, timescale)}`
        : ` · sources at ${formatTime(sample, timescale)}, ${step.path.split('.').pop()} at ${formatTime(step.time, timescale)}` }),
      wrapBtn,
    ]);
    this.host.appendChild(head);
    if (text === undefined || text === null) {
      this.host.appendChild(html('p', { class: 'empty', text: `The bundle holds no text for ${src.file}.` }));
      return;
    }
    const lines = text.split('\n');
    const first = src.line, last = src.end_line || src.line;
    const span = spanOf(src);
    const marks = this.branchMarks(step, lines, first);
    const ann = this.annotations(step, lines.slice(first - 1, last).join('\n'), values);

    const pre = html('div', { class: 'src-code' + (this.wrap ? ' wrap' : ''), role: 'region', tabindex: '0', 'aria-label': `Source of ${src.file}` });
    let target = null;
    lines.forEach((line, i) => {
      const n = i + 1;
      const hit = n >= first && n <= last;
      const mark = marks.get(n);
      const cls = ['src-line'];
      if (hit) cls.push('hit');
      if (hit && step.load && step.load.reset) cls.push('reset');
      if (mark) cls.push(mark.taken ? 'taken' : 'not-taken');
      const cols = span && hit ? { from: n === span.line ? span.col - 1 : 0, to: n === span.endLine && span.endCol ? span.endCol - 1 : Infinity } : null;
      const guards = mark ? mark.items.map((b) => guardCols(b, n)).filter(Boolean) : [];
      const row = html('div', { class: cls.join(' ') }, [
        html('span', { class: 'ln', text: String(n) }),
        html('span', { class: 'code' }, this.codeSpans(line, hit ? ann : null, cols, guards)),
      ]);
      if (hit && step.load && step.load.reset) row.appendChild(html('span', { class: 'chip reset', text: 'reset branch' }));
      if (mark) {
        for (const b of mark.items) {
          // A guard over several lines has its chip on the last one.
          if (b.source && n !== (b.source.end_line || b.source.line)) continue;
          const text = `${b.taken ? 'taken' : 'not taken'}: ${b.expr} = ${formatValue(b.value)}`, prov = this.guardProvenance(step, b, values);
          row.appendChild(html('span', { class: 'chip guard ' + (b.taken ? 'taken' : 'not-taken'), tabindex: '0', 'data-prov': prov, 'aria-label': `${text}. ${prov}`, text }));
        }
      }
      pre.appendChild(row);
      if (n === first) target = row;
    });
    this.host.appendChild(pre);
    // Only a guard without a range from the engine can be missing in the text.
    const placed = new Set([...marks.values()].flatMap((m) => m.items));
    const unplaced = (step.branch || []).filter((b) => !placed.has(b));
    if (unplaced.length) {
      this.host.appendChild(html('p', { class: 'small muted src-guards-head', text: 'Guards not located in the text:' }));
      this.host.appendChild(html('ul', { class: 'src-guards' }, unplaced.map((b) => html('li', {}, [
        html('span', { class: 'chip ' + (b.taken ? 'taken' : 'not-taken'), text: b.taken ? 'taken' : 'not taken' }), ' ', html('code', { text: `${b.expr} = ${formatValue(b.value)}` }),
      ]))));
    }
    if (target) requestAnimationFrame(() => centerLine(pre, target));
  }

  // What a guard's value is (computed by the tracer, and when), then the
  // waveform record of each signal it reads.
  guardProvenance(step, b, values) {
    const time = this.annotationTime(step), timescale = this.timescale;
    const lines = provenanceLines({ evaluated: `Guard ${b.expr}: computed from the RTL and the recorded values.`, time, timescale });
    const names = new Set(tokens(b.expr).filter((t) => t.t === 'id' && this.design.widthOf(step.module, t.s) !== null).map((t) => t.s));
    if (!names.size || !values || !step.instance) return lines.join('\n');
    for (const rec of values([...names].map((n) => step.instance + '.' + n), time) || []) {
      const [path, ...rest] = provenanceLines({ path: rec.path, time, timescale, rec });
      lines.push(`${path} = ${formatValue(rec.value, rec.recorded_width || rec.width)}`, ...rest);
    }
    return lines.join('\n');
  }

  // A register's sources are valued just before its load edge.
  annotationTime(step) {
    if (step.inputs && step.inputs.length) return step.inputs[0].time;
    if (step.load) return step.load.edge_time - 1;
    return step.time;
  }

  // name -> { value, width, path, time, rec } for every signal named on the line.
  annotations(step, code, values) {
    const out = new Map();
    const module = step.module;
    const m = module && this.design.module(module);
    if (!m || !step.instance) return out;
    const names = new Set(tokens(code).filter((t) => t.t === 'id').map((t) => t.s));
    const known = [...names].filter((n) => this.design.widthOf(module, n) !== null);
    for (const inp of step.inputs || []) {
      const { inst, name } = this.design.splitPath(inp.path);
      if (inst === step.instance && names.has(name)) out.set(name, { value: inp.value, path: inp.path, time: inp.time });
    }
    const { name: target } = this.design.splitPath(step.path);
    if (names.has(target) && !out.has(target)) out.set(target, { value: step.value, path: step.path, time: step.time });
    const rest = known.filter((n) => !out.has(n));
    if (rest.length && values) {
      const t = this.annotationTime(step);
      const got = values(rest.map((n) => step.instance + '.' + n), t) || [];
      for (const r of got) out.set(this.design.splitPath(r.path).name, { value: r.value, path: r.path, time: t, rec: r });
    }
    // Every annotation names its own waveform record and sample time.
    if (values) {
      for (const a of out.values()) {
        if (!a.rec) a.rec = (values([a.path], a.time) || [])[0] || null;
      }
    }
    for (const [name, a] of out) a.width = (a.rec && (a.rec.recorded_width || a.rec.width)) || this.design.widthOf(module, name);
    return out;
  }

  // cols: { from, to } marks the exact span the engine reported; guards:
  // [{ from, to, taken }] the conditions of the taken branch.
  codeSpans(line, ann, cols, guards = []) {
    return tokens(line).flatMap((tk) => {
      const within = (c) => c && tk.at + tk.s.length > c.from && tk.at < c.to && tk.t !== 'comment';
      const guard = guards.find(within);
      const span = html('span', { class: 'tk-' + tk.t + (within(cols) ? ' in-span' : '') + (guard ? ' in-guard ' + (guard.taken ? 'taken' : 'not-taken') : '') }, tk.s);
      if (!ann || tk.t !== 'id' || !ann.has(tk.s)) return [span];
      const a = ann.get(tk.s);
      const cls = valueClass(a.value);
      const prov = provenanceLines({ path: a.path, time: a.time, timescale: this.timescale, rec: a.rec, value: a.value }).join('\n');
      return [span, html('span', { class: 'ann v-' + cls, tabindex: '0', 'data-prov': prov, 'aria-label': `${tk.s} = ${formatValue(a.value, a.width)}. ${prov}`, text: formatValue(a.value, a.width) })];
    });
  }

  // Lines that hold each branch guard: line -> marks. A guard with a source
  // range from the engine goes exactly there; only one without a range (an
  // older graph) is searched for, upward from the step's line.
  branchMarks(step, lines, line) {
    const marks = new Map();
    const put = (n, b) => {
      if (!marks.has(n)) marks.set(n, { taken: b.taken, items: [] });
      const m = marks.get(n);
      m.items.push(b);
      m.taken = m.taken && b.taken;
    };
    const modSrc = step.module && this.design.module(step.module) && this.design.module(step.module).source;
    const floor = modSrc && modSrc.file === step.source.file ? modSrc.line : 1;
    let from = line;
    // Outermost guard first in `branch`; search upward from the innermost.
    for (const b of [...(step.branch || [])].reverse()) {
      if (b.source && b.source.file === step.source.file) {
        for (let n = b.source.line; n <= (b.source.end_line || b.source.line); n++) put(n, b);
        continue;
      }
      const want = norm(b.expr);
      for (let n = from; n >= floor; n--) {
        const code = norm(lines[n - 1].replace(/\/\/.*$/, ''));
        if (want && code.includes(want) && /\b(if|case|casez|casex)\b|\?/.test(lines[n - 1])) {
          put(n, b);
          from = n - 1;
          break;
        }
      }
    }
    return marks;
  }
}
