// The source panel: the RTL file of a trace step, its line highlighted, every
// signal on that line annotated with its value at the step's time, and the
// guards of the taken branch marked.

import { html, clear, valueClass, formatValue, formatTime } from './util.js';

const KEYWORDS = new Set(('module endmodule input output inout logic wire reg always always_ff always_comb always_latch assign ' +
  'if else case casez casex endcase default begin end posedge negedge or and not parameter localparam typedef struct ' +
  'enum packed function endfunction return for generate endgenerate genvar interface endinterface modport unique priority').split(' '));

function norm(s) { return String(s).replace(/\s+/g, ''); }

// Split a line into identifier, number, comment and other tokens.
function tokens(line) {
  const out = [];
  const re = /(\/\/.*$)|([A-Za-z_][A-Za-z0-9_$]*)|(\d*'[sS]?[bodhBODH][0-9a-fA-FxXzZ_?]+|\d+)|(\s+)|(.)/g;
  let m;
  while ((m = re.exec(line))) {
    if (m[1]) out.push({ t: 'comment', s: m[1] });
    else if (m[2]) out.push({ t: KEYWORDS.has(m[2]) ? 'kw' : 'id', s: m[2] });
    else if (m[3]) out.push({ t: 'num', s: m[3] });
    else out.push({ t: 'other', s: m[0] });
  }
  return out;
}

// Scroll the code box so a line sits in its middle. offsetTop would count
// from the nearest positioned ancestor, not the code box.
function centerLine(box, row) {
  const r = row.getBoundingClientRect(), b = box.getBoundingClientRect();
  box.scrollTop = Math.max(0, box.scrollTop + r.top - b.top - (box.clientHeight - r.height) / 2);
}

export class SourcePanel {
  constructor(host, design) {
    this.host = host;
    this.design = design;
    this.render(null);
  }

  // step: a TraceStep, or null. values(paths, time) returns value records.
  render(step, values, timescale) {
    clear(this.host);
    const src = step && step.source;
    const text = src && this.design.graph.files ? this.design.graph.files[src.file] : null;
    if (!step || !src) {
      this.host.appendChild(html('p', { class: 'empty', text: step ? 'This trace step has no source line.' : 'Trace a value to see the RTL line that produced it.' }));
      return;
    }
    const head = html('div', { class: 'src-head' }, [
      html('span', { class: 'src-file', text: `${src.file}:${src.line}` }),
      step.instance ? html('span', { class: 'muted', text: ` ${step.instance} (${step.module})` }) : null,
      html('span', { class: 'muted', text: ` at ${formatTime(this.annotationTime(step), timescale)}` }),
    ]);
    this.host.appendChild(head);
    if (text === undefined || text === null) {
      this.host.appendChild(html('p', { class: 'empty', text: `The bundle holds no text for ${src.file}.` }));
      return;
    }
    const lines = text.split('\n');
    const first = src.line, last = src.end_line || src.line;
    const marks = this.branchMarks(step, lines, first);
    const ann = this.annotations(step, lines.slice(first - 1, last).join('\n'), values);

    const pre = html('div', { class: 'src-code', role: 'region', 'aria-label': `Source of ${src.file}` });
    let target = null;
    lines.forEach((line, i) => {
      const n = i + 1;
      const hit = n >= first && n <= last;
      const mark = marks.get(n);
      const cls = ['src-line'];
      if (hit) cls.push('hit');
      if (hit && step.load && step.load.reset) cls.push('reset');
      if (mark) cls.push(mark.taken ? 'taken' : 'not-taken');
      const row = html('div', { class: cls.join(' ') }, [
        html('span', { class: 'ln', text: String(n) }),
        html('span', { class: 'code' }, this.codeSpans(line, hit ? ann : null)),
      ]);
      if (hit && step.load && step.load.reset) row.appendChild(html('span', { class: 'chip reset', text: 'reset branch' }));
      if (mark) {
        for (const b of mark.items) {
          row.appendChild(html('span', { class: 'chip ' + (b.taken ? 'taken' : 'not-taken'), title: `${b.expr} = ${b.value}`, text: `${b.taken ? 'taken' : 'not taken'}: ${b.expr} = ${formatValue(b.value)}` }));
        }
      }
      pre.appendChild(row);
      if (n === first) target = row;
    });
    this.host.appendChild(pre);
    const unplaced = (step.branch || []).filter((b) => ![...marks.values()].some((m) => m.items.includes(b)));
    if (unplaced.length) {
      this.host.appendChild(html('ul', { class: 'src-guards' }, unplaced.map((b) => html('li', {}, [
        html('span', { class: 'chip ' + (b.taken ? 'taken' : 'not-taken'), text: b.taken ? 'taken' : 'not taken' }), ' ', html('code', { text: `${b.expr} = ${formatValue(b.value)}` }),
      ]))));
    }
    if (target) requestAnimationFrame(() => centerLine(pre, target));
  }

  // A register's sources are valued just before its load edge.
  annotationTime(step) {
    if (step.inputs && step.inputs.length) return step.inputs[0].time;
    return step.time;
  }

  // name -> { value, width, path, time } for every signal named on the line.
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
      for (const r of got) out.set(this.design.splitPath(r.path).name, { value: r.value, path: r.path, time: t, width: r.width });
    }
    for (const [name, a] of out) a.width = a.width || this.design.widthOf(module, name);
    return out;
  }

  codeSpans(line, ann) {
    return tokens(line).flatMap((tk) => {
      const span = html('span', { class: 'tk-' + tk.t, text: tk.s });
      if (!ann || tk.t !== 'id' || !ann.has(tk.s)) return [span];
      const a = ann.get(tk.s);
      const cls = valueClass(a.value);
      return [span, html('span', { class: 'ann v-' + cls, title: `${a.path} at ${a.time}`, text: formatValue(a.value, a.width) })];
    });
  }

  // Lines above the step's line that hold each branch guard: line -> marks.
  branchMarks(step, lines, line) {
    const marks = new Map();
    const modSrc = step.module && this.design.module(step.module) && this.design.module(step.module).source;
    const floor = modSrc && modSrc.file === step.source.file ? modSrc.line : 1;
    let from = line;
    // Outermost guard first in `branch`; search upward from the innermost.
    for (const b of [...(step.branch || [])].reverse()) {
      const want = norm(b.expr);
      for (let n = from; n >= floor; n--) {
        const code = norm(lines[n - 1].replace(/\/\/.*$/, ''));
        if (want && code.includes(want) && /\b(if|case|casez|casex)\b|\?/.test(lines[n - 1])) {
          if (!marks.has(n)) marks.set(n, { taken: b.taken, items: [] });
          const m = marks.get(n);
          m.items.push(b);
          m.taken = m.taken && b.taken;
          from = n - 1;
          break;
        }
      }
    }
    return marks;
  }
}
