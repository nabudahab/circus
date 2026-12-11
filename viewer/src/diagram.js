// Draws one diagram page from the intent model geometry (rendering option R1).
// Each block is drawn from its `kind`, never from its draw.io style. Edges are
// the loader's routed polylines, drawn as given.

import { svg, reducedMotion } from './util.js';

const NEAR = 0.75;
const HEAD = { rest: [7, 3.6, 4], lit: [9, 4.8, 5.5], trace: [10, 5.4, 6] };

// Lines of a label. The loader gives plain text with one line per draw.io
// line; markup left in older bundles is reduced to text here too. `keepBlank`
// keeps inner empty lines and leading spaces (a monospace note's columns).
export function labelLines(label, keepBlank) {
  if (!label) return [];
  const text = String(label)
    .replace(/<br\s*\/?>/gi, '\n').replace(/<\/(div|p)>/gi, '\n')
    // Only known tags: a plain label may hold text like `<instance>`.
    .replace(/<\/?(b|i|u|s|span|font|div|p|strong|em|sub|sup|li|ul|ol)\b[^>]*>/gi, '')
    .replace(/&nbsp;/g, ' ').replace(/&lt;/g, '<').replace(/&gt;/g, '>').replace(/&quot;/g, '"').replace(/&#39;/g, "'").replace(/&amp;/g, '&');
  if (keepBlank) return text.split('\n').map((s) => s.replace(/\s+$/, ''));
  return text.split('\n').map((s) => s.trim()).filter(Boolean);
}

// Word-wrap one line to at most `max` characters; a longer word stays whole.
function wrap(text, max) {
  const out = [];
  let line = '';
  for (const word of String(text).split(/\s+/)) {
    if (!word) continue;
    if (line && (line + ' ' + word).length > max) { out.push(line); line = word; } else line = line ? line + ' ' + word : word;
  }
  if (line) out.push(line);
  return out;
}

// Average glyph advance as a fraction of the font size; good enough to wrap
// before drawing. fit() corrects with measured lengths once drawn.
const ADVANCE = { sans: 0.58, mono: 0.61 };
const MIN_FONT = 6.5;

// Lines of text inside a box (x, y, w, h). o: { cls, size, lead, anchor:
// 'start'|'middle'|'end', valign: 'top'|'middle'|'bottom', mono, wrap, pre }.
// Wraps long lines at spaces and shrinks the font when the lines are taller
// than the box. Each line records its box width for fit().
let fitGroup = 0;
function textBox(parent, lines, box, o) {
  const group = String(++fitGroup);
  const adv = ADVANCE[o.mono ? 'mono' : 'sans'];
  let size = o.size;
  let out = lines;
  if (o.wrap !== false) {
    const max = Math.max(4, Math.floor(box.w / (size * adv)));
    out = lines.flatMap((l) => (l.length > max ? wrap(l, max) : [l]));
  }
  const lead = o.lead || 1.25;
  if (out.length * size * lead > box.h && out.length) size = Math.max(MIN_FONT, box.h / (out.length * lead));
  const step = size * lead;
  const total = out.length * step;
  const anchor = o.anchor || 'middle';
  const tx = anchor === 'start' ? box.x : anchor === 'end' ? box.x + box.w : box.x + box.w / 2;
  const valign = o.valign || 'middle';
  const top = valign === 'top' ? box.y : valign === 'bottom' ? box.y + box.h - total : box.y + (box.h - total) / 2;
  return out.map((l, i) => svg('text', {
    class: o.cls, x: round(tx), y: round(top + step * (i + 0.5)), 'data-fit': round(box.w), 'data-fit-group': group,
    style: `font-size:${round(size)}px;text-anchor:${anchor};dominant-baseline:central` + (o.pre ? ';white-space:pre' : ''), text: l,
  }, parent));
}

const round = (v) => Math.round(v * 10) / 10;
function pathData(pts) { return pts.map((p, i) => (i ? 'L' : 'M') + p[0] + ' ' + p[1]).join(' '); }
function cumulative(pts) {
  const cum = [0];
  for (let i = 1; i < pts.length; i++) cum.push(cum[i - 1] + Math.hypot(pts[i][0] - pts[i - 1][0], pts[i][1] - pts[i - 1][1]));
  return cum;
}
// Distance along a polyline at which p lies on it, or -1.
function arcAt(pts, cum, p) {
  for (let i = 1; i < pts.length; i++) {
    const a = pts[i - 1], b = pts[i], dx = b[0] - a[0], dy = b[1] - a[1], L = cum[i] - cum[i - 1];
    if (!L) continue;
    const t = ((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / (L * L);
    if (t < -1e-6 || t > 1 + 1e-6) continue;
    if (Math.hypot(p[0] - a[0] - t * dx, p[1] - a[1] - t * dy) <= NEAR) return cum[i - 1] + Math.max(0, Math.min(1, t)) * L;
  }
  return -1;
}

// The side of a block a point lies on: right, left, top or bottom.
function sideOf(b, p) {
  const d = [['left', Math.abs(p[0] - b.x)], ['right', Math.abs(p[0] - b.x - b.w)], ['top', Math.abs(p[1] - b.y)], ['bottom', Math.abs(p[1] - b.y - b.h)]];
  d.sort((a, c) => a[1] - c[1]);
  return d[0][0];
}

// Corner points of the slanted shapes; null for boxes.
function outline(b, out) {
  const { x, y, w } = b, H = b.h;
  if (b.kind === 'mux') {
    if (out === 'bottom' || out === 'top') {
      const d = Math.min(H * 0.9, w * 0.22);
      return out === 'bottom' ? [[x, y], [x + w, y], [x + w - d, y + H], [x + d, y + H]] : [[x + d, y], [x + w - d, y], [x + w, y + H], [x, y + H]];
    }
    const d = Math.min(w * 0.9, H * 0.22);
    return out === 'left' ? [[x, y + d], [x + w, y], [x + w, y + H], [x, y + H - d]] : [[x, y], [x + w, y + d], [x + w, y + H - d], [x, y + H]];
  }
  if (b.kind === 'alu' || b.kind === 'add') {
    return [[x, y], [x + w, y + H * 0.28], [x + w, y + H * 0.72], [x, y + H], [x, y + H * 0.6], [x + w * 0.2, y + H / 2], [x, y + H * 0.4]];
  }
  return null;
}

export class DiagramView {
  // opts: { design, page, inst, onPick(type, id, path?), onOpen(blockId) }
  constructor(opts) {
    this.opts = opts;
    this.page = opts.page;
    this.inst = opts.inst;
    this.blocks = new Map();
    this.edges = new Map();
    this.pulses = [];
    this.build();
  }

  build() {
    const page = this.page, opts = this.opts, design = opts.design;
    const bounds = this.bounds();
    this.width = bounds.w;
    this.height = bounds.h;
    const root = this.svg = svg('svg', { viewBox: `${bounds.x} ${bounds.y} ${bounds.w} ${bounds.h}`, role: 'img', class: 'diagram level-' + page.level });
    svg('title', { text: `${page.page} (${page.module}, ${page.level} level) — ${this.inst}` }, root);
    const layer = (cls) => svg('g', { class: cls }, root);
    this.gDeco = layer('decorations');
    this.gWire = layer('wires');
    this.gLit = layer('lit-wires');
    this.gTrace = layer('trace-layer');
    this.gBlock = layer('blocks');
    this.gLabel = layer('labels');
    this.gTag = layer('tags');
    this.gSel = layer('focus');

    for (const d of page.decorations || []) this.drawDecoration(d);

    const blockById = new Map((page.blocks || []).map((b) => [b.id, b]));
    this.blockById = blockById;
    // Wire geometry first: blocks need it to orient muxes.
    for (const e of page.edges || []) {
      let pts = (e.points || []).map((p) => [p[0], p[1]]);
      if (pts.length < 2) {
        const s = blockById.get(e.source), t = blockById.get(e.target);
        if (!s || !t) continue;
        pts = [[s.x + s.w, s.y + s.h / 2], [t.x, t.y + t.h / 2]];
      }
      const ep = design.edgePaths(page, this.inst, e.id);
      const width = ep.from.length ? design.widthOf(design.splitPath(ep.from[0]).module, design.splitPath(ep.from[0]).name) : null;
      this.edges.set(e.id, { model: e, pts, cum: cumulative(pts), paths: ep, bus: (width || 1) > 1 || ep.from.length > 1 });
    }
    for (const b of page.blocks || []) this.drawBlock(b);
    for (const o of page.omissions || []) {
      if (o.w > 0 && o.h > 0 && !blockById.has(o.id)) this.drawBlock({ id: o.id, kind: 'omit', label: o.label, reason: o.reason, x: o.x, y: o.y, w: o.w, h: o.h });
    }
    for (const [id, w] of this.edges) this.drawEdge(id, w);
    this.drawJunctions();
  }

  bounds() {
    const page = this.page;
    let x0 = 0, y0 = 0, x1 = page.width || 0, y1 = page.height || 0;
    const grow = (x, y) => { x0 = Math.min(x0, x); y0 = Math.min(y0, y); x1 = Math.max(x1, x); y1 = Math.max(y1, y); };
    for (const b of page.blocks || []) { grow(b.x, b.y - 40); grow(b.x + b.w, b.y + b.h + 8); }
    for (const o of page.omissions || []) if (o.w > 0 && o.h > 0) { grow(o.x, o.y); grow(o.x + o.w, o.y + o.h); }
    for (const d of page.decorations || []) grow(d.x + (d.w || 0), d.y + (d.h || 0));
    for (const e of page.edges || []) for (const p of e.points || []) grow(p[0], p[1]);
    const pad = 24;
    return { x: x0 - pad, y: y0 - pad, w: x1 - x0 + 2 * pad, h: y1 - y0 + 2 * pad };
  }

  drawDecoration(d) {
    const g = svg('g', { class: 'deco', 'data-id': d.id }, this.gDeco);
    const st = d.style || {};
    if (d.w > 0 && d.h > 0 && st.text === undefined) {
      // A container: a dashed region with its title in the top left corner.
      svg('rect', { x: d.x, y: d.y, width: d.w, height: d.h, rx: 10, class: 'region' }, g);
      textBox(g, labelLines(d.label), { x: d.x + 12, y: d.y + 8, w: d.w - 24, h: Math.min(d.h - 8, 40) }, { cls: 'region-label', size: 12, anchor: 'start', valign: 'top' });
      return;
    }
    const lines = labelLines(d.label, true);
    if (!lines.length) return;
    const mono = /courier|mono|consol/i.test(st.fontFamily || '');
    const size = Math.min(14, Math.max(9, Number(st.fontSize) || 12));
    const boxed = d.w > 0 && d.h > 0 && st.strokeColor && st.strokeColor !== 'none';
    if (boxed) svg('rect', { x: d.x, y: d.y, width: d.w, height: d.h, rx: 6, class: 'note' }, g);
    const pad = boxed ? 8 : 2;
    const anchor = { left: 'start', right: 'end' }[st.align] || 'middle';
    const valign = { top: 'top', bottom: 'bottom' }[st.verticalAlign] || 'middle';
    const w = d.w > 0 ? d.w - 2 * pad : Math.max(...lines.map((l) => l.length)) * size * ADVANCE[mono ? 'mono' : 'sans'];
    const h = d.h > 0 ? d.h - 2 * pad : lines.length * size * 1.3;
    textBox(g, lines, { x: d.x + pad, y: d.y + pad, w, h }, { cls: 'deco-text' + (mono ? ' mono' : ''), size, lead: 1.3, anchor, valign, mono, wrap: !mono, pre: mono });
  }

  // Shrink every label wider than its box, measured now that the page is
  // drawn; the lines of one label shrink together so columns stay aligned.
  // Call once the drawing is in the document.
  fit() {
    const scale = new Map();
    const texts = [...this.svg.querySelectorAll('text[data-fit]')];
    for (const t of texts) {
      let len = 0;
      try { len = t.getComputedTextLength(); } catch (e) { continue; }
      const max = Number(t.getAttribute('data-fit'));
      const key = t.getAttribute('data-fit-group') || t;
      if (len > max) scale.set(key, Math.min(scale.get(key) || 1, (max / len) * 0.98));
    }
    for (const t of texts) {
      const f = scale.get(t.getAttribute('data-fit-group') || t);
      if (!f) continue;
      const size = parseFloat(getComputedStyle(t).fontSize) || 12;
      t.style.fontSize = Math.max(MIN_FONT, size * f).toFixed(2) + 'px';
    }
  }

  outSide(b) {
    for (const w of this.edges.values()) if (w.model.source === b.id) return sideOf(b, w.pts[0]);
    return 'right';
  }

  drawBlock(b) {
    const design = this.opts.design;
    const isOmit = b.kind === 'omit';
    const g = svg('g', { class: `node k-${b.kind}`, 'data-id': b.id, tabindex: isOmit ? null : '0', role: isOmit ? 'note' : 'button' }, this.gBlock);
    const lines = labelLines(b.label);
    const { x, y, w, h } = b, cx = x + w / 2, cy = y + h / 2;
    const poly = outline(b, this.outSide(b));
    if (poly) svg('polygon', { class: 'shape', points: poly.map((p) => p.join(' ')).join(' ') }, g);
    else if (b.kind === 'port') svg('rect', { class: 'shape', x, y, width: w, height: h, rx: Math.min(h, w) / 2 }, g);
    else if (b.kind === 'omit') {
      const f = Math.min(14, w / 4, h / 4);
      svg('polygon', { class: 'shape', points: [[x, y], [x + w - f, y], [x + w, y + f], [x + w, y + h], [x, y + h]].map((p) => p.join(' ')).join(' ') }, g);
      svg('polyline', { class: 'fold', points: [[x + w - f, y], [x + w - f, y + f], [x + w, y + f]].map((p) => p.join(' ')).join(' ') }, g);
    } else svg('rect', { class: 'shape', x, y, width: w, height: h, rx: b.kind === 'reg' || b.kind === 'bar' ? 2 : b.kind === 'module' ? 10 : 6 }, g);

    if (b.kind === 'reg' || b.kind === 'bar') {
      svg('polyline', { class: 'clk', points: [cx - 6, y + h, cx, y + h - 7, cx + 6, y + h].join(' ') }, g);
    }
    // The double bar of a synchronizer sits at its left end, the label beside it.
    const syncGlyph = b.kind === 'sync' && w >= 64 ? 30 : 0;
    if (b.kind === 'sync') {
      const bx = syncGlyph ? x + 11 : cx - 5;
      svg('line', { class: 'syncbar', x1: bx, y1: y + 7, x2: bx, y2: y + h - 7 }, g);
      svg('line', { class: 'syncbar', x1: bx + 9, y1: y + 7, x2: bx + 9, y2: y + h - 7 }, g);
    }
    if (b.kind === 'mem') {
      for (let i = 1; i <= 3; i++) svg('line', { class: 'memrow', x1: x + 6, y1: y + h - i * 7, x2: x + w - 6, y2: y + h - i * 7 }, g);
    }

    if (b.kind === 'module') {
      const child = design.blockInstance(this.page, this.inst, b.id);
      const name = child ? child.path.split('.').pop() : null;
      const openable = child && design.pagesOf(child.module).length > 0;
      // The footer names the instance and module unless the label already does.
      const footer = child && !lines.includes(name) ? `${name} : ${child.module}` : null;
      const head = lines.length ? lines : [b.id];
      const bottom = footer || openable ? 30 : 8;
      const avail = h - 12 - bottom;
      textBox(g, head.slice(0, 1), { x: x + 14, y: y + 10, w: w - 28, h: Math.min(22, avail) }, { cls: 't title', size: 15, anchor: 'start', valign: 'top', lead: 1.2 });
      if (head.length > 1) textBox(g, head.slice(1), { x: x + 14, y: y + 32, w: w - 28, h: Math.max(14, avail - 22) }, { cls: 's', size: 11.5, anchor: 'start', valign: 'top', mono: true, lead: 1.3 });
      if (footer) textBox(g, [footer], { x: x + 14, y: y + h - 24, w: w - 28 - (openable ? 50 : 0), h: 16 }, { cls: 's inst', size: 11, anchor: 'start', mono: true, wrap: false });
      if (openable) {
        const chip = svg('g', { class: 'open-chip' }, g);
        svg('rect', { x: x + w - 54, y: y + h - 26, width: 44, height: 18, rx: 9 }, chip);
        svg('text', { x: x + w - 32, y: y + h - 16.5, text: 'open ›' }, chip);
      }
    } else if (b.kind === 'omit') {
      const om = (this.page.omissions || []).find((o) => o.id === b.id);
      const reason = (om && om.reason) || b.reason || '';
      // The note shows its label; the reason is in the tooltip. A note
      // without a label shows the reason.
      const text = lines.length ? lines : [reason];
      textBox(g, text, { x: x + 10, y: y + 8, w: w - 20 - Math.min(14, w / 4), h: h - 16 }, { cls: 's omit-reason', size: 11.5, anchor: 'start', valign: 'top', lead: 1.3 });
    } else if ((b.kind === 'reg' || b.kind === 'bar') && h > w * 1.6 && w < 44) {
      const t = svg('text', { class: 't', x: cx, y: cy, transform: `rotate(-90 ${cx} ${cy})`, 'data-fit': h - 12, text: lines.join(' ') }, g);
      t.style.fontSize = '12px';
    } else {
      // Centered lines inside the shape; slanted shapes leave room at the ends.
      const inset = b.kind === 'alu' || b.kind === 'add' ? { l: w * 0.22, r: w * 0.08, t: h * 0.2, b: h * 0.2 }
        : b.kind === 'mux' ? { l: 4, r: 4, t: h * 0.2, b: h * 0.2 }
        : b.kind === 'mem' ? { l: 6, r: 6, t: 4, b: 24 }
        : b.kind === 'port' ? { l: Math.min(h, w) / 4, r: Math.min(h, w) / 4, t: 2, b: 2 }
        : { l: 6 + syncGlyph, r: 6, t: 4, b: b.kind === 'reg' || b.kind === 'bar' ? 9 : 4 };
      const size = b.kind === 'mux' || b.kind === 'reg' || b.kind === 'bar' || b.kind === 'add' ? 12 : 14;
      textBox(g, lines, { x: x + inset.l, y: y + inset.t, w: w - inset.l - inset.r, h: h - inset.t - inset.b }, { cls: 't', size, lead: 1.2 });
    }
    g.appendChild(svg('title', { text: this.tooltip(b) }));
    if (!isOmit) {
      g.addEventListener('click', () => this.opts.onPick('block', b.id));
      g.addEventListener('dblclick', () => { if (b.kind === 'module') this.opts.onOpen(b.id); });
      g.addEventListener('keydown', (e) => {
        if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); this.opts.onPick('block', b.id); }
        if (e.key === 'o' && b.kind === 'module') this.opts.onOpen(b.id);
      });
    }
    this.blocks.set(b.id, { model: b, g, badge: null });
  }

  tooltip(b) {
    const design = this.opts.design;
    const child = design.blockInstance(this.page, this.inst, b.id);
    if (child) return `${labelLines(b.label).join(' ') || b.id} — instance ${child.path} (${child.module}). Double-click to open.`;
    const paths = design.blockPaths(this.page, this.inst, b.id);
    return `${labelLines(b.label).join(' ') || b.id} (${b.kind})${paths.length ? '\n' + paths.join('\n') : ''}`;
  }

  strand(pts, head, g, cls) {
    const n = pts.length;
    let line = pts;
    if (head) {
      const p = pts[n - 2], q = pts[n - 1], dx = q[0] - p[0], dy = q[1] - p[1], L = Math.hypot(dx, dy) || 1, ux = dx / L, uy = dy / L;
      const size = HEAD[head], back = Math.min(size[2], Math.max(0, L - 0.5));
      line = pts.slice(0, n - 1).concat([[round(q[0] - ux * back), round(q[1] - uy * back)]]);
      const bx = q[0] - ux * size[0], by = q[1] - uy * size[0];
      svg('path', { class: 'ln' + (cls ? ' ' + cls : ''), d: pathData(line) }, g);
      svg('polygon', { class: 'ah', points: [q[0], q[1], round(bx - uy * size[1]), round(by + ux * size[1]), round(bx + uy * size[1]), round(by - ux * size[1])].join(' ') }, g);
    } else svg('path', { class: 'ln' + (cls ? ' ' + cls : ''), d: pathData(line) }, g);
    return line;
  }

  // Where an edge's label and value tag go: the middle of its longest segment.
  anchor(w) {
    let best = 1, len = -1;
    for (let i = 1; i < w.pts.length; i++) {
      const L = w.cum[i] - w.cum[i - 1];
      if (L > len) { len = L; best = i; }
    }
    const a = w.pts[best - 1], b = w.pts[best];
    return { x: (a[0] + b[0]) / 2, y: (a[1] + b[1]) / 2, horizontal: Math.abs(b[0] - a[0]) >= Math.abs(b[1] - a[1]) };
  }

  drawEdge(id, w) {
    const g = svg('g', { class: 'wire' + (w.bus ? ' bus' : ''), 'data-id': id }, this.gWire);
    this.strand(w.pts, 'rest', g);
    svg('path', { class: 'hit', d: pathData(w.pts) }, g);
    const title = labelLines(w.model.label).join(' ');
    svg('title', { text: (title ? title + '\n' : '') + (w.paths.from.join(', ') || id) + (w.paths.to.length ? ' → ' + w.paths.to.join(', ') : '') }, g);
    g.addEventListener('click', (e) => { e.stopPropagation(); this.opts.onPick('edge', id); });
    g.addEventListener('pointerenter', () => this.hover(id));
    g.addEventListener('pointerleave', () => this.hover(null));
    w.g = g;
    w.at = this.anchor(w);
    const lines = labelLines(w.model.label);
    if (lines.length) {
      const a = w.at;
      svg('text', { class: 'wire-label', x: a.horizontal ? a.x : a.x - 7, y: a.horizontal ? a.y - 7 : a.y, 'text-anchor': a.horizontal ? 'middle' : 'end', text: lines.join(' ') }, this.gLabel);
    }
  }

  // Junction dots where an edge leaves another edge's route (fan-out).
  drawJunctions() {
    const seen = new Set();
    const list = [...this.edges.values()];
    for (const a of list) {
      for (const b of list) {
        if (a === b) continue;
        // Last point of b's route that still lies on a's route, after a shared stretch.
        let k = -1;
        for (let i = 0; i < b.pts.length; i++) { if (arcAt(a.pts, a.cum, b.pts[i]) >= 0) k = i; else break; }
        let p = null;
        if (k >= 1 && k < b.pts.length - 1) p = b.pts[k];
        else if (k === 0) {
          // b starts on a's interior.
          const at = arcAt(a.pts, a.cum, b.pts[0]);
          if (at > NEAR && at < a.cum[a.cum.length - 1] - NEAR) p = b.pts[0];
        }
        if (!p) continue;
        const key = round(p[0]) + ',' + round(p[1]);
        if (seen.has(key)) continue;
        seen.add(key);
        svg('circle', { class: 'dot', cx: p[0], cy: p[1], r: 3 }, this.gWire);
      }
    }
  }

  hover(id) {
    this.gSel.querySelectorAll('.hover').forEach((n) => n.remove());
    if (!id) return;
    const w = this.edges.get(id);
    const g = svg('g', { class: 'wire focus hover' }, this.gSel);
    this.strand(w.pts, 'lit', g);
  }

  select(type, id) {
    this.svg.querySelectorAll('.sel').forEach((n) => n.classList.remove('sel'));
    this.gSel.querySelectorAll('.picked').forEach((n) => n.remove());
    if (type === 'block' && this.blocks.has(id)) this.blocks.get(id).g.classList.add('sel');
    if (type === 'edge' && this.edges.has(id)) {
      const g = svg('g', { class: 'wire focus picked' }, this.gSel);
      svg('path', { class: 'halo', d: pathData(this.edges.get(id).pts) }, g);
      this.strand(this.edges.get(id).pts, 'lit', g);
    }
  }

  // A brief ring around an element the reader jumped to.
  flash(type, id) {
    const c = this.center(type, id);
    if (!c) return;
    const ring = svg('circle', { class: 'flash', cx: c.x, cy: c.y, r: 16 }, this.gSel);
    if (reducedMotion() || !ring.animate) { setTimeout(() => ring.remove(), 1600); return; }
    ring.animate([{ r: 10, opacity: 1 }, { r: 60, opacity: 0 }], { duration: 900, iterations: 2 }).onfinish = () => ring.remove();
  }

  center(type, id) {
    if (type === 'block' && this.blocks.has(id)) { const b = this.blocks.get(id).model; return { x: b.x + b.w / 2, y: b.y + b.h / 2 }; }
    if (type === 'edge' && this.edges.has(id)) return this.edges.get(id).at;
    return null;
  }

  markFindings(findings) {
    this.svg.querySelectorAll('.finding-mark').forEach((n) => n.remove());
    for (const f of findings) {
      let p = null;
      if (this.blocks.has(f.element)) { const b = this.blocks.get(f.element).model; p = { x: b.x + b.w - 2, y: b.y + 2 }; }
      else if (this.edges.has(f.element)) p = this.markSpot(this.edges.get(f.element));
      if (!p) continue;
      const g = svg('g', { class: 'finding-mark' }, this.gTag);
      svg('circle', { cx: p.x, cy: p.y, r: 8 }, g);
      svg('text', { x: p.x, y: p.y + 0.5, text: '!' }, g);
      g.appendChild(svg('title', { text: `${f.rule}: ${f.message}` }));
    }
  }

  // Where a finding mark goes on an edge: the middle of its longest segment
  // after the one that holds the label and value tag, else beside the tag.
  markSpot(w) {
    let best = null;
    for (let i = 1; i < w.pts.length; i++) {
      const a = w.pts[i - 1], b = w.pts[i], L = w.cum[i] - w.cum[i - 1];
      const mid = { x: (a[0] + b[0]) / 2, y: (a[1] + b[1]) / 2 };
      if (Math.hypot(mid.x - w.at.x, mid.y - w.at.y) < 1 || L < 24) continue;
      if (!best || L > best.L) best = { L, x: mid.x, y: mid.y };
    }
    if (best) return best;
    return w.at.horizontal ? { x: w.at.x, y: w.at.y - 22 } : { x: w.at.x - 16, y: w.at.y };
  }

  // frame: { blocks: { id: [{ path, text, cls, short }] }, edges: { id: { path, text, cls, lit } } }
  // flow: { span } runs a pulse along the lit wires in signal order.
  setFrame(frame, flow) {
    this.pulses.forEach((a) => a.cancel());
    this.pulses = [];
    this.gLit.replaceChildren();
    this.gTag.querySelectorAll('.badge, .wire-value').forEach((n) => n.remove());
    if (!frame) return;
    const depth = this.litDepths(frame);
    const maxDepth = Math.max(0, ...depth.values());
    for (const [id, f] of Object.entries(frame.edges)) {
      const w = this.edges.get(id);
      if (!w) continue;
      if (f.lit) {
        const g = svg('g', { class: 'lit' + (w.bus ? ' bus' : '') + (f.cls !== 'ok' ? ' v-' + f.cls : '') }, this.gLit);
        const line = this.strand(w.pts, 'lit', g);
        if (flow && !reducedMotion()) this.pulse(line, g, flow.span, depth.get(id) || 0, maxDepth);
      }
      if (f.text !== undefined) this.tag(w, f);
    }
    for (const [id, list] of Object.entries(frame.blocks)) {
      const blk = this.blocks.get(id);
      if (blk && list.length) this.badges(blk, list);
    }
  }

  // How many lit combinational hops precede each lit edge, for pulse order.
  litDepths(frame) {
    const lit = new Set(Object.keys(frame.edges).filter((id) => frame.edges[id].lit && this.edges.has(id)));
    const into = new Map();
    for (const id of lit) {
      const t = this.edges.get(id).model.target;
      if (!into.has(t)) into.set(t, []);
      into.get(t).push(id);
    }
    const memo = new Map();
    const breaks = new Set(['reg', 'bar', 'port', 'module', 'mem', 'sync']);
    const depthOf = (id, stack) => {
      if (memo.has(id)) return memo.get(id);
      if (stack.has(id)) return 0;
      stack.add(id);
      const src = this.edges.get(id).model.source;
      const blk = this.blockById.get(src);
      let d = 0;
      if (blk && !breaks.has(blk.kind)) for (const up of into.get(src) || []) d = Math.max(d, depthOf(up, stack) + 1);
      stack.delete(id);
      memo.set(id, d);
      return d;
    };
    for (const id of lit) depthOf(id, new Set());
    return memo;
  }

  pulse(line, g, span, depth, maxDepth) {
    const path = svg('path', { class: 'pulse', d: pathData(line) }, g);
    if (!path.animate) { path.remove(); return; }
    const len = path.getTotalLength ? path.getTotalLength() : 100;
    const dash = Math.min(10, Math.max(3, len * 0.4));
    const slot = span / (maxDepth + 1);
    path.style.strokeDasharray = `${dash} ${len + dash + 8}`;
    this.pulses.push(path.animate([{ strokeDashoffset: dash + 2 }, { strokeDashoffset: -(len + 2) }],
      { delay: depth * slot, duration: Math.max(260, slot), fill: 'both', easing: 'ease-in-out' }));
  }

  tag(w, f) {
    const a = w.at;
    const text = f.text;
    const tw = text.length * 7 + 12;
    const x = a.horizontal ? a.x - tw / 2 : a.x + 8;
    const y = a.horizontal ? a.y + 4 : a.y - 8;
    const g = svg('g', { class: `wire-value v-${f.cls}` + (f.lit ? ' lit' : ''), tabindex: '0', role: 'button', 'data-path': f.path }, this.gTag);
    svg('rect', { x, y, width: tw, height: 17, rx: 3 }, g);
    svg('text', { x: x + tw / 2, y: y + 9, text }, g);
    g.appendChild(svg('title', { text: f.title }));
    const pick = (e) => { e.stopPropagation(); this.opts.onPick('value', f.path); };
    g.addEventListener('click', pick);
    g.addEventListener('keydown', (e) => { if (e.key === 'Enter') pick(e); });
  }

  badges(blk, list) {
    const b = blk.model;
    const shown = list.slice(0, 3);
    const more = list.length - shown.length;
    const texts = shown.map((v, i) => (list.length > 1 ? `${v.short} ${v.text}` : v.text) + (i === shown.length - 1 && more > 0 ? ` +${more}` : ''));
    const spot = this.badgeSpot(blk, shown, more);
    texts.forEach((text, i) => {
      const v = shown[i];
      const tw = text.length * 7 + 14;
      const x = spot.x - tw / 2, y = spot.y + i * 19;
      const g = svg('g', { class: `badge v-${v.cls}` + (v.changed ? ' changed' : ''), tabindex: '0', role: 'button', 'data-path': v.path }, this.gTag);
      svg('rect', { x, y, width: tw, height: 17, rx: 8.5 }, g);
      svg('text', { x: x + tw / 2, y: y + 9, text }, g);
      g.appendChild(svg('title', { text: v.title }));
      const pick = (e) => { e.stopPropagation(); this.opts.onPick('value', v.path); };
      g.addEventListener('click', pick);
      g.addEventListener('keydown', (e) => { if (e.key === 'Enter') pick(e); });
    });
  }

  // Where a block's badge stack goes: the first of above, below, right or
  // left that overlaps no other block or badge stack (else the least
  // overlapped). Chosen once per block from the signal names and a typical
  // value width, so badges stay put while the run is stepped.
  badgeSpot(blk, shown, more) {
    if (!this.badgeSpots) { this.badgeSpots = new Map(); this.badgeRects = []; }
    if (this.badgeSpots.has(blk.model.id)) return this.badgeSpots.get(blk.model.id);
    const b = blk.model;
    const many = shown.length > 1 || more > 0;
    const tw = Math.max(...shown.map((v) => (many ? v.short.length + 1 : 0) + 6)) * 7 + 14 + (more ? 21 : 0);
    const th = shown.length * 19 - 2;
    const cx = b.x + b.w / 2;
    const cands = [
      { x: cx, y: b.y - 4 - th },
      { x: cx, y: b.y + b.h + 4 },
      { x: b.x + b.w + 4 + tw / 2, y: b.y },
      { x: b.x - 4 - tw / 2, y: b.y },
    ];
    if (b.kind === 'port') cands.unshift(cands.splice(1, 1)[0]);
    const overlap = (r, o) => Math.max(0, Math.min(r.x + r.w, o.x + o.w) - Math.max(r.x, o.x)) * Math.max(0, Math.min(r.y + r.h, o.y + o.h) - Math.max(r.y, o.y));
    const obstacles = [...this.blocks.values()].filter((o) => o !== blk && o.model.kind !== 'omit').map((o) => o.model).concat(this.badgeRects);
    let best = null;
    for (const c of cands) {
      const r = { x: c.x - tw / 2, y: c.y, w: tw, h: th };
      const cost = obstacles.reduce((sum, o) => sum + overlap(r, o), 0);
      if (!best || cost < best.cost) best = { c, r, cost };
      if (!cost) break;
    }
    this.badgeRects.push(best.r);
    this.badgeSpots.set(b.id, best.c);
    return best.c;
  }

  // trace: { blocks: Map(id -> 'now'|'past'), edges: Map(id -> 'now'|'past') }
  setTrace(trace) {
    this.gTrace.replaceChildren();
    for (const blk of this.blocks.values()) blk.g.classList.remove('tr', 'tr-now', 'tr-reset');
    if (!trace) return;
    for (const [id, state] of trace.edges) {
      const w = this.edges.get(id);
      if (!w) continue;
      const g = svg('g', { class: 'trace ' + state }, this.gTrace);
      this.strand(w.pts, 'trace', g);
    }
    for (const [id, state] of trace.blocks) {
      const blk = this.blocks.get(id);
      if (!blk) continue;
      blk.g.classList.add('tr');
      if (state === 'now' || state === 'reset') blk.g.classList.add('tr-now');
      if (state === 'reset') blk.g.classList.add('tr-reset');
    }
  }
}
