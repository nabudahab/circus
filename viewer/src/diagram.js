// Draws one diagram page from the intent model geometry (rendering option R1).
// Each block's outline is the polygon the loader computed from its draw.io
// style, the same one its wires end on; its kind decides colour and glyphs.
// Edges are the loader's routed polylines, drawn as given.
//
// Everything the viewer adds to the drawing (value tags, badge stacks,
// finding marks) is placed once per page and annotation set by one
// deterministic pass (layout()): no overlay covers a block, a label, a wire
// that does not carry its signal, or another overlay. setFrame() only changes
// text and classes, so values stay put while the run is stepped.

import { svg, reducedMotion } from './util.js';

const NEAR = 0.75;
const HEAD = { rest: [7, 3.6, 4], lit: [9, 4.8, 5.5], trace: [10, 5.4, 6] };
const TAG_H = 17;
const ROW = TAG_H + 2;
const MARK = 16;
const PAD = { tag: 12, badge: 14 };
// Clearances in page units around what an overlay must not cover.
const CLEAR = { overlay: 2, block: 3, wire: 2.5, apart: 8, text: 1, head: 6, dot: 4 };
const OFFSETS = [4, 12, 20, 28];
// A value further than this from its wire has a leader to it.
const NEAR_WIRE = 12;
const PLATE = 2;
// Gutter search: offsets on an 8-unit grid around the anchor, nearest first.
const REACH = 400;
const GRID = (() => {
  const out = [];
  for (let dx = -REACH; dx <= REACH; dx += 8) for (let dy = -REACH; dy <= REACH; dy += 8) if (Math.hypot(dx, dy) <= REACH) out.push([dx, dy]);
  return out.sort((a, b) => Math.hypot(a[0], a[1]) - Math.hypot(b[0], b[1]) || a[1] - b[1] || a[0] - b[0]);
})();
const JUMP = 4;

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
const half = (v) => Math.round(v * 2) / 2;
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
// The point at distance s along a polyline.
function pointAt(pts, cum, s) {
  for (let i = 1; i < pts.length; i++) {
    if (s <= cum[i] || i === pts.length - 1) {
      const L = cum[i] - cum[i - 1], t = L ? Math.max(0, Math.min(1, (s - cum[i - 1]) / L)) : 0;
      return [pts[i - 1][0] + (pts[i][0] - pts[i - 1][0]) * t, pts[i - 1][1] + (pts[i][1] - pts[i - 1][1]) * t];
    }
  }
  return pts[0];
}

/* ---------- plane geometry for the placement pass ---------- */

const hits = (a, b, gap) => a.x < b.x + b.w + gap && b.x < a.x + a.w + gap && a.y < b.y + b.h + gap && b.y < a.y + a.h + gap;
function segDist(p, a, b) {
  const dx = b[0] - a[0], dy = b[1] - a[1], L = dx * dx + dy * dy;
  const t = L ? Math.max(0, Math.min(1, ((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / L)) : 0;
  return Math.hypot(p[0] - a[0] - t * dx, p[1] - a[1] - t * dy);
}
function crosses(p, q, r, s) {
  const d = (q[0] - p[0]) * (s[1] - r[1]) - (q[1] - p[1]) * (s[0] - r[0]);
  if (Math.abs(d) < 1e-9) return false;
  const t = ((r[0] - p[0]) * (s[1] - r[1]) - (r[1] - p[1]) * (s[0] - r[0])) / d;
  const u = ((r[0] - p[0]) * (q[1] - p[1]) - (r[1] - p[1]) * (q[0] - p[0])) / d;
  return t >= 0 && t <= 1 && u >= 0 && u <= 1;
}
// Distance from a segment to a box; 0 when they meet.
function segBox(a, b, r) {
  const c = [[r.x, r.y], [r.x + r.w, r.y], [r.x + r.w, r.y + r.h], [r.x, r.y + r.h]];
  const inBox = (p) => p[0] >= r.x && p[0] <= r.x + r.w && p[1] >= r.y && p[1] <= r.y + r.h;
  if (inBox(a) || inBox(b)) return 0;
  for (let i = 0; i < 4; i++) if (crosses(a, b, c[i], c[(i + 1) % 4])) return 0;
  let d = Infinity;
  for (let i = 0; i < 4; i++) d = Math.min(d, segDist(c[i], a, b), segDist(a, c[i], c[(i + 1) % 4]), segDist(b, c[i], c[(i + 1) % 4]));
  return d;
}
// The x range a polygon covers on the line y (or the y range on x when vertical).
function span(poly, v, vertical) {
  let lo = Infinity, hi = -Infinity;
  const [i, j] = vertical ? [0, 1] : [1, 0];
  for (let k = 0; k < poly.length; k++) {
    const a = poly[k], b = poly[(k + 1) % poly.length];
    if ((a[i] - v) * (b[i] - v) > 0 || a[i] === b[i]) continue;
    const t = (v - a[i]) / (b[i] - a[i]), u = a[j] + (b[j] - a[j]) * t;
    lo = Math.min(lo, u); hi = Math.max(hi, u);
  }
  return lo <= hi ? [lo, hi] : null;
}
function isBox(poly, b) {
  return poly.length === 4 && poly[0][0] === b.x && poly[0][1] === b.y && poly[1][0] === b.x + b.w && poly[1][1] === b.y
    && poly[2][0] === b.x + b.w && poly[2][1] === b.y + b.h && poly[3][0] === b.x && poly[3][1] === b.y + b.h;
}

// The widest formatted value a signal of `width` bits can show: hex digits,
// "x"/"z", or "no data". Mixed x/z vectors longer than this are shortened.
function valueChars(width) {
  const w = width || 32;
  return Math.max('no data'.length, 2 + Math.ceil(w / 4));
}

export class DiagramView {
  // opts: { design, page, inst, onPick(type, id, where?), onOpen(blockId) }
  // onPick('block', id), onPick('edge', id); onPick('value', path, where)
  // where where = { type, id } names the block or edge whose bundle the value
  // stands for when it hides other members (a "+N" badge row or tag), else
  // undefined; onPick('finding', element) from a finding mark, which stands
  // for every finding on its element.
  constructor(opts) {
    this.opts = opts;
    this.page = opts.page;
    this.inst = opts.inst;
    this.blocks = new Map();
    this.edges = new Map();
    this.pulses = [];
    this.findings = [];
    this.slots = null;
    this.frame = null;
    this.build();
  }

  build() {
    const page = this.page, opts = this.opts, design = opts.design;
    const root = this.svg = svg('svg', { role: 'img', class: 'diagram level-' + page.level });
    svg('title', { text: `${page.page} (${page.module}, ${page.level} level) — ${this.inst}` }, root);
    const layer = (cls) => svg('g', { class: cls }, root);
    // Wires paint over blocks, as draw.io paints connectors listed after shapes.
    this.gDeco = layer('decorations');
    this.gBlock = layer('blocks');
    this.gWire = layer('wires');
    this.gLit = layer('lit-wires');
    this.gTrace = layer('trace-layer');
    // Highlights lie under labels, values and finding marks, so they hide none.
    this.gSel = layer('focus');
    this.gLabel = layer('labels');
    this.gTag = layer('tags');

    for (const d of page.decorations || []) this.drawDecoration(d);

    const blockById = new Map((page.blocks || []).map((b) => [b.id, b]));
    this.blockById = blockById;
    for (const e of page.edges || []) {
      let pts = (e.points || []).map((p) => [p[0], p[1]]);
      if (pts.length < 2) {
        const s = blockById.get(e.source), t = blockById.get(e.target);
        if (!s || !t) continue;
        pts = [[s.x + s.w, s.y + s.h / 2], [t.x, t.y + t.h / 2]];
      }
      const ep = design.edgePaths(page, this.inst, e.id);
      const first = ep.from.length ? design.splitPath(ep.from[0]) : null;
      const width = first ? design.widthOf(first.module, first.name) : null;
      this.edges.set(e.id, { model: e, pts, cum: cumulative(pts), paths: ep, net: ep.from.length ? JSON.stringify(ep.from) : null, bus: (width || 1) > 1 || ep.from.length > 1, jumps: [] });
    }
    for (const b of page.blocks || []) this.drawBlock(b);
    for (const o of page.omissions || []) {
      if (o.w > 0 && o.h > 0 && !blockById.has(o.id)) this.drawBlock({ id: o.id, kind: 'omit', label: o.label, reason: o.reason, x: o.x, y: o.y, w: o.w, h: o.h });
    }
    this.findJumps();
    for (const [id, w] of this.edges) this.drawEdge(id, w);
    this.drawJunctions();
    this.setExtent(this.bounds());
  }

  // The box of the static drawing: blocks, notes, decorations and wires.
  bounds() {
    const page = this.page;
    let x0 = 0, y0 = 0, x1 = page.width || 0, y1 = page.height || 0;
    const grow = (x, y) => { x0 = Math.min(x0, x); y0 = Math.min(y0, y); x1 = Math.max(x1, x); y1 = Math.max(y1, y); };
    for (const b of page.blocks || []) { grow(b.x, b.y); grow(b.x + b.w, b.y + b.h); for (const p of b.outline || []) grow(p[0], p[1]); }
    for (const o of page.omissions || []) if (o.w > 0 && o.h > 0) { grow(o.x, o.y); grow(o.x + o.w, o.y + o.h); }
    for (const d of page.decorations || []) { grow(d.x, d.y); grow(d.x + (d.w || 0), d.y + (d.h || 0)); }
    for (const w of this.edges.values()) for (const p of w.pts) grow(p[0], p[1]);
    return { x: x0, y: y0, x1, y1 };
  }

  // Sets the viewBox to a box plus a margin and tells the stage.
  setExtent(b) {
    const pad = 24;
    const box = { x: Math.floor(b.x - pad), y: Math.floor(b.y - pad), w: Math.ceil(b.x1 - b.x + 2 * pad), h: Math.ceil(b.y1 - b.y + 2 * pad) };
    this.width = box.w;
    this.height = box.h;
    this.extent = box;
    this.svg.setAttribute('viewBox', `${box.x} ${box.y} ${box.w} ${box.h}`);
    this.svg.dispatchEvent(new CustomEvent('extent', { detail: box }));
  }

  drawDecoration(d) {
    const st = d.style || {};
    if (!(d.w > 0 && d.h > 0) && !d.label) return;
    const g = svg('g', { class: 'deco', 'data-id': d.id }, this.gDeco);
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

  // The drawn outline of a block: the loader's polygon, else its box.
  outlineOf(b) {
    const o = b.outline;
    return o && o.length >= 3 ? o.map((p) => [p[0], p[1]]) : [[b.x, b.y], [b.x + b.w, b.y], [b.x + b.w, b.y + b.h], [b.x, b.y + b.h]];
  }

  // The largest upright box inside a block's outline, for its label.
  innerBox(b, poly) {
    if (isBox(poly, b)) return { x: b.x, y: b.y, w: b.w, h: b.h };
    let l = -Infinity, r = Infinity;
    for (const f of [0.3, 0.5, 0.7]) {
      const s = span(poly, b.y + b.h * f, false);
      if (s) { l = Math.max(l, s[0]); r = Math.min(r, s[1]); }
    }
    let t = -Infinity, btm = Infinity;
    for (const f of [0.1, 0.5, 0.9]) {
      const s = span(poly, l + (r - l) * f, true);
      if (s) { t = Math.max(t, s[0]); btm = Math.min(btm, s[1]); }
    }
    if (!(r > l) || !(btm > t)) return { x: b.x, y: b.y, w: b.w, h: b.h };
    return { x: l, y: t, w: r - l, h: btm - t };
  }

  drawBlock(b) {
    const design = this.opts.design;
    const isOmit = b.kind === 'omit';
    const g = svg('g', { class: `node k-${b.kind}`, 'data-id': b.id, tabindex: isOmit ? null : '0', role: isOmit ? 'note' : 'button' }, this.gBlock);
    const lines = labelLines(b.label);
    const { x, y, w, h } = b, cx = x + w / 2, cy = y + h / 2;
    const poly = this.outlineOf(b);
    const boxy = isBox(poly, b);
    const st = b.style || {};
    if (b.kind === 'omit') {
      const f = Math.min(14, w / 4, h / 4);
      svg('polygon', { class: 'shape', points: [[x, y], [x + w - f, y], [x + w, y + f], [x + w, y + h], [x, y + h]].map((p) => p.join(' ')).join(' ') }, g);
      svg('polyline', { class: 'fold', points: [[x + w - f, y], [x + w - f, y + f], [x + w, y + f]].map((p) => p.join(' ')).join(' ') }, g);
    } else if (!boxy) {
      svg('polygon', { class: 'shape', points: poly.map((p) => p.join(' ')).join(' ') }, g);
    } else {
      // draw.io rounds a rounded rectangle by arcSize percent of its shorter side.
      const rounded = st.rounded === '1';
      const rx = rounded ? Math.min(w, h) * (Number(st.arcSize) || 15) / 100 : b.kind === 'module' ? 4 : 1.5;
      svg('rect', { class: 'shape', x, y, width: w, height: h, rx: round(Math.min(rx, w / 2, h / 2)) }, g);
    }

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
    const memRows = b.kind === 'mem' && boxy;
    if (memRows) {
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
        chip.addEventListener('click', (e) => { e.stopPropagation(); this.opts.onOpen(b.id); });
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
      // Centered lines inside the outline, clear of the kind's glyphs.
      const inner = this.innerBox(b, poly);
      const inset = { l: 4 + syncGlyph, r: 4, t: 3, b: memRows ? 24 : b.kind === 'reg' || b.kind === 'bar' ? 9 : 3 };
      const size = b.kind === 'mux' || b.kind === 'reg' || b.kind === 'bar' || b.kind === 'add' ? 12 : 14;
      textBox(g, lines, { x: inner.x + inset.l, y: inner.y + inset.t, w: inner.w - inset.l - inset.r, h: inner.h - inset.t - inset.b }, { cls: 't', size, lead: 1.2 });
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
    this.blocks.set(b.id, { model: b, g, poly });
  }

  tooltip(b) {
    const design = this.opts.design;
    const child = design.blockInstance(this.page, this.inst, b.id);
    if (child) return `${labelLines(b.label).join(' ') || b.id} — instance ${child.path} (${child.module}). Double-click to open.`;
    const paths = design.blockPaths(this.page, this.inst, b.id);
    return `${labelLines(b.label).join(' ') || b.id} (${b.kind})${paths.length ? '\n' + paths.join('\n') : ''}`;
  }

  // Where wires whose style asks for line jumps (jumpStyle) cross an earlier
  // wire of another net: the later wire hops over the earlier one.
  findJumps() {
    const list = [...this.edges.values()];
    list.forEach((w, k) => {
      const style = (w.model.style || {}).jumpStyle;
      if (!style || style === 'none') return;
      for (let i = 1; i < w.pts.length; i++) {
        const a = w.pts[i - 1], b = w.pts[i];
        const horiz = a[1] === b[1], vert = a[0] === b[0];
        if (!horiz && !vert) continue;
        for (const o of list.slice(0, k)) {
          if (o.net && o.net === w.net) continue;
          for (let j = 1; j < o.pts.length; j++) {
            const c = o.pts[j - 1], d = o.pts[j];
            let p = null;
            if (horiz && c[0] === d[0]) p = [c[0], a[1]];
            else if (vert && c[1] === d[1]) p = [a[0], c[1]];
            if (!p) continue;
            const within = (v, u, z) => v > Math.min(u, z) + JUMP + 0.5 && v < Math.max(u, z) - JUMP - 0.5;
            const on = horiz ? within(p[0], a[0], b[0]) && within(p[1], c[1], d[1]) : within(p[1], a[1], b[1]) && within(p[0], c[0], d[0]);
            if (on) w.jumps.push({ seg: i, p, gap: style === 'gap' });
          }
        }
      }
      // In order along the wire.
      w.jumps.sort((u, v) => u.seg - v.seg || Math.hypot(u.p[0] - w.pts[u.seg - 1][0], u.p[1] - w.pts[u.seg - 1][1]) - Math.hypot(v.p[0] - w.pts[v.seg - 1][0], v.p[1] - w.pts[v.seg - 1][1]));
    });
  }

  // Path data for a polyline with the wire's jumps.
  jumpPath(pts, w) {
    if (!w || !w.jumps.length) return pathData(pts);
    let d = 'M' + pts[0][0] + ' ' + pts[0][1];
    for (let i = 1; i < pts.length; i++) {
      const a = pts[i - 1], b = pts[i], L = Math.hypot(b[0] - a[0], b[1] - a[1]) || 1, ux = (b[0] - a[0]) / L, uy = (b[1] - a[1]) / L;
      for (const j of w.jumps) {
        if (j.seg !== i) continue;
        // Skip a jump the shortened last segment no longer reaches.
        if ((j.p[0] - a[0]) * ux + (j.p[1] - a[1]) * uy > L - JUMP) continue;
        const s = [round(j.p[0] - ux * JUMP), round(j.p[1] - uy * JUMP)], e = [round(j.p[0] + ux * JUMP), round(j.p[1] + uy * JUMP)];
        d += ` L${s[0]} ${s[1]}` + (j.gap ? ` M${e[0]} ${e[1]}` : ` A${JUMP} ${JUMP} 0 0 ${ux + uy > 0 ? 1 : 0} ${e[0]} ${e[1]}`);
      }
      d += ` L${b[0]} ${b[1]}`;
    }
    return d;
  }

  strand(pts, head, g, cls, w) {
    const n = pts.length;
    let line = pts;
    if (head) {
      const p = pts[n - 2], q = pts[n - 1], dx = q[0] - p[0], dy = q[1] - p[1], L = Math.hypot(dx, dy) || 1, ux = dx / L, uy = dy / L;
      const size = HEAD[head], back = Math.min(size[2], Math.max(0, L - 0.5));
      line = pts.slice(0, n - 1).concat([[round(q[0] - ux * back), round(q[1] - uy * back)]]);
      const bx = q[0] - ux * size[0], by = q[1] - uy * size[0];
      svg('path', { class: 'ln' + (cls ? ' ' + cls : ''), d: this.jumpPath(line, w) }, g);
      svg('polygon', { class: 'ah', points: [q[0], q[1], round(bx - uy * size[1]), round(by + ux * size[1]), round(bx + uy * size[1]), round(by - ux * size[1])].join(' ') }, g);
    } else svg('path', { class: 'ln' + (cls ? ' ' + cls : ''), d: this.jumpPath(line, w) }, g);
    return line;
  }

  // The labels of an edge: the loader's authored positions, else draw.io's
  // default, the middle of the route.
  edgeLabels(w) {
    if (Array.isArray(w.model.labels)) return w.model.labels.filter((l) => l.text);
    const lines = labelLines(w.model.label);
    if (!lines.length) return [];
    const p = pointAt(w.pts, w.cum, w.cum[w.cum.length - 1] / 2);
    return [{ text: lines.join(' '), x: p[0], y: p[1] }];
  }

  drawEdge(id, w) {
    const g = svg('g', { class: 'wire' + (w.bus ? ' bus' : ''), 'data-id': id }, this.gWire);
    if (w.net) g.dataset.net = w.net;
    this.strand(w.pts, 'rest', g, null, w);
    svg('path', { class: 'hit', d: pathData(w.pts) }, g);
    const title = labelLines(w.model.label).join(' ');
    svg('title', { text: (title ? title + '\n' : '') + (w.paths.from.join(', ') || id) + (w.paths.to.length ? ' → ' + w.paths.to.join(', ') : '') }, g);
    g.addEventListener('click', (e) => { e.stopPropagation(); this.opts.onPick('edge', id); });
    g.addEventListener('keydown', (e) => { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); e.stopPropagation(); this.opts.onPick('edge', id); } });
    g.addEventListener('focus', () => this.hover(id));
    g.addEventListener('blur', () => this.hover(null));
    g.addEventListener('pointerenter', () => this.hover(id));
    g.addEventListener('pointerleave', () => this.hover(null));
    w.g = g;
    w.labels = [];
    for (const l of this.edgeLabels(w)) {
      w.labels.push(svg('text', { class: 'wire-label', x: round(l.x), y: round(l.y), 'data-edge': id, text: labelLines(l.text).join(' ') }, this.gLabel));
    }
    const mid = pointAt(w.pts, w.cum, w.cum[w.cum.length - 1] / 2);
    w.at = { x: mid[0], y: mid[1] };
  }

  // Junction dots where a wire leaves another wire of the same net (fan-out).
  drawJunctions() {
    const seen = new Set();
    const list = [...this.edges.values()];
    for (const a of list) {
      for (const b of list) {
        if (a === b) continue;
        const same = a.net ? a.net === b.net : a.model.source === b.model.source && !b.net;
        if (!same) continue;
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
    this.strand(w.pts, 'lit', g, null, w);
  }

  select(type, id) {
    this.svg.querySelectorAll('.sel').forEach((n) => n.classList.remove('sel'));
    this.gSel.querySelectorAll('.picked').forEach((n) => n.remove());
    if (type === 'block' && this.blocks.has(id)) this.blocks.get(id).g.classList.add('sel');
    if (type === 'edge' && this.edges.has(id)) {
      const w = this.edges.get(id);
      const g = svg('g', { class: 'wire focus picked' }, this.gSel);
      svg('path', { class: 'halo', d: pathData(w.pts) }, g);
      this.strand(w.pts, 'lit', g, null, w);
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
    const key = (list) => list.map((f) => `${f.element}\u0000${f.rule}\u0000${f.message}`).sort().join('\u0001');
    const next = (findings || []).filter((f) => this.blocks.has(f.element) || this.edges.has(f.element));
    if (this.slots && key(next) === key(this.findings)) return;
    this.findings = next;
    this.slots = null;
    this.layout();
  }

  /* ---------- placement ---------- */

  // Places every overlay of this page and annotation set, once. Needs the
  // drawing in the document to measure text; does nothing until then.
  layout() {
    if (this.slots) return true;
    if (!this.svg.isConnected) return false;
    this.gTag.replaceChildren();
    const adv = this.measure();
    this.drawPlates();
    const obstacles = this.obstacles();
    const placed = [];
    const items = this.items(adv);
    const slots = { tags: new Map(), badges: new Map(), marks: [], hidden: 0 };
    let x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity;
    const grow = (r) => { x0 = Math.min(x0, r.x); y0 = Math.min(y0, r.y); x1 = Math.max(x1, r.x + r.w); y1 = Math.max(y1, r.y + r.h); };
    // Beside its element before away from it on a leader; each first with room
    // around it, so a value is nearest to its own wire and hides none.
    const find = (item) => {
      for (const [far, strict] of [[false, true], [false, false], [true, true], [true, false]]) {
        for (const c of item.candidates()) if (!!c.leader === far && this.free(item, c, obstacles, placed, strict)) return c;
      }
      return null;
    };
    const place = (item) => {
      const at = find(item);
      if (at) {
        for (const r of this.rows(item, at)) { placed.push(r); grow(r); }
        if (at.leader) {
          placed.push({ leader: at.leader });
          grow({ x: Math.min(at.leader[0][0], at.leader[1][0]), y: Math.min(at.leader[0][1], at.leader[1][1]), w: Math.abs(at.leader[1][0] - at.leader[0][0]), h: Math.abs(at.leader[1][1] - at.leader[0][1]) });
        }
      } else slots.hidden++;
      this.drawSlot(item, at, slots);
    };
    items.forEach(place);
    this.slots = slots;
    // A wire whose value has no placed tag takes keyboard focus itself.
    for (const [id, w] of this.edges) {
      const t = slots.tags.get(id);
      const tagged = t && t.rows.some((r) => !r.g.classList.contains('unplaced'));
      if (tagged) { w.g.removeAttribute('tabindex'); w.g.removeAttribute('role'); w.g.removeAttribute('aria-label'); continue; }
      w.g.setAttribute('tabindex', '0');
      w.g.setAttribute('role', 'button');
      w.g.setAttribute('aria-label', `Wire ${id}` + (w.paths.from.length ? `: ${w.paths.from.join(', ')}` : ''));
    }
    // The extent covers everything drawn: the page, its text and the overlays.
    const b = this.bounds();
    for (const o of obstacles.text) grow(o);
    if (x0 < Infinity) { b.x = Math.min(b.x, x0); b.y = Math.min(b.y, y0); b.x1 = Math.max(b.x1, x1); b.y1 = Math.max(b.y1, y1); }
    this.setExtent(b);
    if (this.frame !== null) this.paint(this.frame);
    // Fonts that finish loading later change text widths: place again.
    if (document.fonts && document.fonts.status !== 'loaded' && !this.fontWait) {
      this.fontWait = true;
      document.fonts.ready.then(() => { if (Math.abs(this.measure().tag - adv.tag) > 0.01) { this.slots = null; this.layout(); } });
    }
    return true;
  }

  // Glyph advance of the monospace value fonts, in page units.
  measure() {
    const out = {};
    for (const [key, cls] of [['tag', 'wire-value'], ['badge', 'badge']]) {
      const g = svg('g', { class: cls }, this.gTag);
      const t = svg('text', { text: '0'.repeat(20) }, g);
      let len = 0;
      try { len = t.getComputedTextLength(); } catch (e) { len = 0; }
      out[key] = len > 0 ? len / 20 : (key === 'tag' ? 11 : 11.5) * ADVANCE.mono;
      g.remove();
    }
    return out;
  }

  // An opaque plate of the page colour under each edge label that lies on a
  // wire, so no wire strikes through the text. Labels stay where draw.io puts
  // them; a label beside its wire needs no plate.
  drawPlates() {
    this.gLabel.querySelectorAll('.label-plate').forEach((n) => n.remove());
    for (const t of [...this.gLabel.querySelectorAll('text')]) {
      let b;
      try { b = t.getBBox(); } catch (e) { continue; }
      const r = { x: b.x - PLATE, y: b.y, w: b.width + 2 * PLATE, h: b.height };
      const on = [...this.edges.values()].some((w) => w.pts.some((p, i) => i && segBox(w.pts[i - 1], p, r) < (w.bus ? 1.2 : 0.7)));
      if (!on) continue;
      this.gLabel.prepend(svg('rect', { class: 'label-plate', 'data-edge': t.dataset.edge, x: round(r.x), y: round(r.y), width: round(r.w), height: round(r.h), rx: 2 }));
    }
  }

  // What overlays must not cover: blocks, text and notes, wires, arrowheads, dots.
  obstacles() {
    const blocks = [];
    for (const [id, blk] of this.blocks) {
      const b = blk.model;
      blocks.push({ id, x: b.x, y: b.y, w: b.w, h: b.h });
    }
    const text = [];
    const boxOf = (el) => { try { const b = el.getBBox(); return b.width || b.height ? { x: b.x, y: b.y, w: b.width, h: b.height } : null; } catch (e) { return null; } };
    for (const el of this.svg.querySelectorAll('.decorations text, .decorations rect.note, .labels rect, .labels text')) {
      if (!el.textContent.trim() && el.tagName === 'text') continue;
      const r = boxOf(el);
      if (r) text.push(r);
    }
    const wires = [], heads = [], dots = [];
    for (const [id, w] of this.edges) {
      const halfW = w.bus ? 1.2 : 0.7;
      for (let i = 1; i < w.pts.length; i++) wires.push({ edge: id, paths: w.paths.from, a: w.pts[i - 1], b: w.pts[i], half: halfW });
      const n = w.pts.length, q = w.pts[n - 1], p = w.pts[n - 2], L = Math.hypot(q[0] - p[0], q[1] - p[1]) || 1;
      heads.push({ edge: id, paths: w.paths.from, p: [q[0] - (q[0] - p[0]) / L * 3.5, q[1] - (q[1] - p[1]) / L * 3.5] });
    }
    for (const c of this.svg.querySelectorAll('.wires circle.dot')) {
      const p = [Number(c.getAttribute('cx')), Number(c.getAttribute('cy'))];
      const on = [...this.edges.values()].filter((w) => arcAt(w.pts, w.cum, p) >= 0).flatMap((w) => w.paths.from);
      dots.push({ p, paths: on });
    }
    return { blocks, text, wires, heads, dots };
  }

  // The boxes an item occupies at a candidate position, one per row.
  rows(item, at) {
    return item.rows.map((r, i) => ({ x: at.x, y: at.y + i * ROW, w: item.w, h: TAG_H, path: r.path }));
  }

  // Whether an item fits at a candidate position. `strict` also keeps it off
  // the wires of its own signal, and its leader off every other wire, leader
  // and text.
  free(item, at, obs, placed, strict) {
    if (at.leader) {
      // A leader crosses no overlay, no other leader's box and no block but its own.
      const [a, b] = at.leader;
      for (const p of placed) if (!p.leader && segBox(a, b, p) < CLEAR.overlay) return false;
      for (const k of obs.blocks) if (k.id !== item.own && segBox(a, b, { x: k.x + 1, y: k.y + 1, w: k.w - 2, h: k.h - 2 }) === 0) return false;
      if (strict) {
        const own = (s) => (item.edges ? item.edges.includes(s.edge) : item.rows.some((r) => s.paths.includes(r.path)));
        for (const t of obs.text) if (segBox(a, b, t) < CLEAR.text) return false;
        for (const p of placed) if (p.leader && crosses(a, b, p.leader[0], p.leader[1])) return false;
        for (const s of obs.wires) if (!own(s) && crosses(a, b, s.a, s.b)) return false;
      }
    }
    for (const r of this.rows(item, at)) {
      for (const p of placed) {
        if (p.leader) { if (segBox(p.leader[0], p.leader[1], r) < CLEAR.overlay) return false; continue; }
        if (hits(r, p, CLEAR.overlay)) return false;
      }
      for (const b of obs.blocks) {
        if (item.kind === 'mark' && b.id === item.own) continue;
        if (hits(r, b, CLEAR.block)) return false;
      }
      for (const t of obs.text) if (hits(r, t, CLEAR.text)) return false;
      const related = (paths) => !strict && r.path !== null && paths.includes(r.path);
      for (const s of obs.wires) {
        if (related(s.paths) || (item.kind === 'mark' && s.edge === item.own)) continue;
        // A tag with room around it is nearer to its own wire than to any other.
        const reach = s.half + (strict && item.edges && !item.edges.includes(s.edge) ? CLEAR.apart : CLEAR.wire);
        if (Math.max(s.a[0], s.b[0]) < r.x - reach || Math.min(s.a[0], s.b[0]) > r.x + r.w + reach || Math.max(s.a[1], s.b[1]) < r.y - reach || Math.min(s.a[1], s.b[1]) > r.y + r.h + reach) continue;
        if (segBox(s.a, s.b, r) < reach) return false;
      }
      for (const h of obs.heads) {
        if (related(h.paths) || (item.kind === 'mark' && h.edge === item.own)) continue;
        if (segBox(h.p, h.p, r) < CLEAR.head) return false;
      }
      for (const d of obs.dots) if (!related(d.paths) && segBox(d.p, d.p, r) < CLEAR.dot) return false;
    }
    return true;
  }

  // Every overlay to place, in a stable order: finding marks, then block
  // badge stacks, then wire tags, each by element id.
  items(adv) {
    const design = this.opts.design;
    const widthOf = (p) => { const s = design.splitPath(p); return s.module !== null ? design.widthOf(s.module, s.name) : null; };
    const items = [];
    // One mark per element, however many findings it has.
    const marked = new Map();
    for (const f of this.findings) {
      if (!marked.has(f.element)) marked.set(f.element, []);
      marked.get(f.element).push(f);
    }
    for (const id of [...marked.keys()].sort()) {
      const item = { kind: 'mark', own: id, findings: marked.get(id), w: MARK, rows: [{ path: null }] };
      item.candidates = this.edges.has(id) ? () => this.wireSpots([[this.edges.get(id), 'on'], [this.edges.get(id), 'beside']], item) : () => this.blockSpots(this.blocks.get(id).model, item, true);
      items.push(item);
    }
    for (const [id, blk] of [...this.blocks].sort((a, b) => (a[0] < b[0] ? -1 : 1))) {
      const b = blk.model;
      if (b.kind === 'module' || b.kind === 'omit') continue;
      const paths = design.blockPaths(this.page, this.inst, id);
      if (!paths.length) continue;
      const shown = paths.slice(0, 3), more = paths.length - shown.length, many = paths.length > 1;
      const rows = shown.map((p, i) => ({ path: p, chars: (many ? p.split('.').pop().length + 1 : 0) + valueChars(widthOf(p)) + (i === shown.length - 1 && more > 0 ? String(more).length + 2 : 0) }));
      const w = Math.ceil(Math.max(...rows.map((r) => r.chars)) * adv.badge + PAD.badge);
      const item = { kind: 'badge', own: id, rows, w, adv: adv.badge, more };
      item.candidates = () => this.blockSpots(b, item, false);
      items.push(item);
    }
    // Tags: one per wire, or one for a fan-out: wires of the same signal that
    // leave the same block at the same point.
    const groups = new Map();
    for (const [id, w] of [...this.edges].sort((a, b) => (a[0] < b[0] ? -1 : 1))) {
      if (!w.paths.from.length) continue;
      const k = [w.model.source, w.net, round(w.pts[0][0]), round(w.pts[0][1])].join('\u0000');
      if (!groups.has(k)) groups.set(k, []);
      groups.get(k).push(id);
    }
    for (const ids of groups.values()) {
      const lead = this.edges.get(ids[0]);
      const chars = valueChars(widthOf(lead.paths.from[0])) + (lead.paths.from.length > 1 ? String(lead.paths.from.length - 1).length + 2 : 0);
      const w = Math.ceil(chars * adv.tag + PAD.tag);
      const item = { kind: 'tag', own: ids[0], edges: ids, rows: [{ path: lead.paths.from[0], chars }], w, adv: adv.tag };
      // A fan-out shows its value once: on the stretch its wires share, else
      // beside the first wire with room, else on a leader.
      const trunk = ids.length > 1 ? this.trunk(ids) : null;
      const places = [...(trunk ? [[trunk, 'trunk']] : []), ...ids.map((id) => [this.edges.get(id), 'beside'])];
      item.candidates = () => this.wireSpots(places, item);
      items.push(item);
    }
    return items;
  }

  // The stretch the routes of several wires share from their source, as a
  // wire-like { pts, cum } when it is at least 24 units long, else null.
  trunk(ids) {
    const lead = this.edges.get(ids[0]);
    let len = Infinity;
    for (const id of ids.slice(1)) {
      const w = this.edges.get(id);
      let s = 0, k = 1;
      if (Math.hypot(lead.pts[0][0] - w.pts[0][0], lead.pts[0][1] - w.pts[0][1]) > NEAR) { len = 0; break; }
      while (k < lead.pts.length && k < w.pts.length && lead.pts[k][0] === w.pts[k][0] && lead.pts[k][1] === w.pts[k][1]) { s = lead.cum[k]; k++; }
      if (k < lead.pts.length && k < w.pts.length) {
        const p = lead.pts[k - 1], a = lead.pts[k], b = w.pts[k];
        const la = Math.hypot(a[0] - p[0], a[1] - p[1]), lb = Math.hypot(b[0] - p[0], b[1] - p[1]);
        const same = la && lb && Math.abs((a[0] - p[0]) / la - (b[0] - p[0]) / lb) < 1e-6 && Math.abs((a[1] - p[1]) / la - (b[1] - p[1]) / lb) < 1e-6;
        if (same) s += Math.min(la, lb);
      }
      len = Math.min(len, s);
    }
    if (!(len >= 24) || len === Infinity) return null;
    const pts = [lead.pts[0]];
    for (let k = 1; k < lead.pts.length; k++) {
      if (lead.cum[k] < len) pts.push(lead.pts[k]);
      else { pts.push(pointAt(lead.pts, lead.cum, len)); break; }
    }
    return { pts, cum: cumulative(pts) };
  }

  // Candidate positions of a wire's tag or mark: those of each [wire, where]
  // in turn, then the free space nearest to the last wire, on a leader.
  * wireSpots(places, item) {
    for (const [w, where] of places) yield* this.alongWire(w, item, where);
    const w = places[places.length - 1][0];
    let k = 1;
    for (let i = 2; i < w.pts.length; i++) if (w.cum[i] - w.cum[i - 1] > w.cum[k] - w.cum[k - 1]) k = i;
    const mid = [(w.pts[k - 1][0] + w.pts[k][0]) / 2, (w.pts[k - 1][1] + w.pts[k][1]) / 2];
    const nearest = (q) => {
      let best = null, d = Infinity;
      for (let i = 1; i < w.pts.length; i++) {
        const a = w.pts[i - 1], b = w.pts[i], dx = b[0] - a[0], dy = b[1] - a[1], L = dx * dx + dy * dy;
        const t = L ? Math.max(0, Math.min(1, ((q[0] - a[0]) * dx + (q[1] - a[1]) * dy) / L)) : 0;
        const p = [a[0] + t * dx, a[1] + t * dy], e = Math.hypot(q[0] - p[0], q[1] - p[1]);
        if (e < d) { d = e; best = p; }
      }
      return best;
    };
    yield* this.gutter(mid, item.w, item.rows.length * ROW - 2, nearest);
  }

  // Positions along a wire: near offsets before far ones; the middle and
  // quarters of each segment (longest first) before 8-unit steps; below or
  // right of the wire before above or left. where: 'on' the wire (a mark),
  // 'beside' it clear of its ends, or 'trunk', beside a stretch of it.
  * alongWire(w, item, where) {
    const h = item.rows.length * ROW - 2, wd = item.w;
    const total = w.cum[w.cum.length - 1];
    const segs = [];
    for (let i = 1; i < w.pts.length; i++) segs.push({ i, a: w.pts[i - 1], b: w.pts[i], L: w.cum[i] - w.cum[i - 1], s0: w.cum[i - 1] });
    segs.sort((u, v) => v.L - u.L || u.i - v.i);
    const trunk = where === 'trunk', ends = trunk ? 4 : 10;
    const samples = (seg, coarse) => {
      const out = [];
      if (coarse) for (const f of [0.5, 0.25, 0.75]) out.push(f * seg.L);
      else for (let s = 8; s < seg.L - 4; s += 8) out.push(s);
      return out.filter((s) => trunk || (seg.s0 + s >= Math.min(ends, total / 2) && seg.s0 + s <= total - Math.min(ends, total / 2)));
    };
    const spot = (seg, s, off, side) => {
      const ux = (seg.b[0] - seg.a[0]) / (seg.L || 1), uy = (seg.b[1] - seg.a[1]) / (seg.L || 1);
      const p = [seg.a[0] + ux * s, seg.a[1] + uy * s];
      const horiz = Math.abs(ux) >= Math.abs(uy);
      let x, y, align;
      if (off === null) { x = p[0] - wd / 2; y = p[1] - h / 2; align = 'middle'; }
      else if (horiz) { x = p[0] - wd / 2; y = side ? p[1] - off - h : p[1] + off; align = 'middle'; }
      else { x = side ? p[0] - off - wd : p[0] + off; y = p[1] - h / 2; align = side ? 'end' : 'start'; }
      const at = { x: half(x), y: half(y), align, anchor: p };
      if (off !== null && off > NEAR_WIRE) {
        // A leader from the wire to the nearest point of the tag.
        const q = [Math.max(at.x, Math.min(p[0], at.x + wd)), Math.max(at.y, Math.min(p[1], at.y + h))];
        at.leader = [p, q];
      }
      return at;
    };
    if (where === 'on') {
      for (const coarse of [true, false]) for (const seg of segs) for (const s of samples(seg, coarse)) yield spot(seg, s, null, 0);
      return;
    }
    for (const off of OFFSETS) {
      for (const coarse of [true, false]) {
        for (const seg of segs) {
          if (seg.L < 1) continue;
          for (const s of samples(seg, coarse)) { yield spot(seg, s, off, 0); yield spot(seg, s, off, 1); }
        }
      }
    }
  }

  // Positions on a grid around `center`, nearest first, each with a leader
  // from the point `from(box centre)` to the nearest point of the box.
  * gutter(center, wd, h, from) {
    for (const [dx, dy] of GRID) {
      const x = half(center[0] + dx - wd / 2), y = half(center[1] + dy - h / 2);
      const p = from([x + wd / 2, y + h / 2]);
      const q = [Math.max(x, Math.min(p[0], x + wd)), Math.max(y, Math.min(p[1], y + h))];
      yield { x, y, align: 'middle', leader: [[round(p[0]), round(p[1])], [round(q[0]), round(q[1])]] };
    }
  }

  // Candidate positions around a block: above, below, right, left (a port
  // prefers below), near before far, then sliding along each side; a mark
  // tries the block's corners first.
  * blockSpots(b, item, mark) {
    const h = item.rows.length * ROW - 2, wd = item.w;
    const cx = b.x + b.w / 2;
    const sides = b.kind === 'port' ? ['bottom', 'top', 'right', 'left'] : ['top', 'bottom', 'right', 'left'];
    const at = (side, off, shift) => {
      if (side === 'top') return { x: half(cx - wd / 2 + shift), y: half(b.y - off - h), align: 'middle' };
      if (side === 'bottom') return { x: half(cx - wd / 2 + shift), y: half(b.y + b.h + off), align: 'middle' };
      if (side === 'right') return { x: half(b.x + b.w + off), y: half(b.y + shift), align: 'start' };
      return { x: half(b.x - off - wd), y: half(b.y + shift), align: 'end' };
    };
    if (mark) {
      const m = MARK / 2;
      for (const [x, y] of [[b.x + b.w - 2, b.y + 2], [b.x + 2, b.y + 2], [b.x + b.w - 2, b.y + b.h - 2], [b.x + 2, b.y + b.h - 2]]) yield { x: x - m, y: y - m, align: 'middle' };
    }
    for (const off of [4, 12, 20]) for (const side of sides) yield at(side, off, 0);
    for (const off of [4, 12]) {
      for (const side of sides) {
        const horiz = side === 'top' || side === 'bottom';
        const reach = horiz ? b.w / 2 + wd / 2 : b.h - h / 2;
        for (let s = 8; s <= reach; s += 8) {
          yield at(side, off, s);
          if (horiz) yield at(side, off, -s);
        }
      }
    }
    // The nearest free space, with a leader from the nearest point of the block.
    const edge = (q) => [Math.max(b.x, Math.min(q[0], b.x + b.w)), Math.max(b.y, Math.min(q[1], b.y + b.h))];
    yield* this.gutter([cx, b.y + b.h / 2], wd, h, edge);
  }

  // Draws an item's slots. A slot's box is the space reserved for the widest
  // value; it takes the clicks, and its chip is drawn to the value's width.
  drawSlot(item, at, slots) {
    if (item.kind === 'mark') {
      if (!at) return;
      const id = item.own, all = item.findings, n = all.length;
      const c = [at.x + MARK / 2, at.y + MARK / 2];
      const g = svg('g', { class: 'finding-mark', 'data-element': id, 'data-count': String(n) }, this.gTag);
      svg('rect', { class: 'slot', x: at.x, y: at.y, width: MARK, height: MARK }, g);
      svg('circle', { cx: c[0], cy: c[1], r: MARK / 2 }, g);
      svg('text', { x: c[0], y: c[1] + 0.5, text: n > 1 ? String(n) : '!' }, g);
      g.appendChild(svg('title', { text: all.map((f) => `${f.rule}: ${f.message}`).join('\n') }));
      g.setAttribute('tabindex', '0');
      g.setAttribute('role', 'button');
      g.setAttribute('aria-label', n > 1
        ? `${n} findings on ${id} (${[...new Set(all.map((f) => f.rule))].join(', ')}): show them in the findings list`
        : `${all[0].rule} finding on ${id}: show it in the findings list`);
      const go = (e) => { e.stopPropagation(); e.preventDefault(); this.opts.onPick('finding', id); };
      g.addEventListener('click', go);
      g.addEventListener('keydown', (e) => { if (e.key === 'Enter' || e.key === ' ') go(e); });
      slots.marks.push(g);
      return;
    }
    const rows = [];
    item.rows.forEach((r, i) => {
      const cls = item.kind === 'badge' ? 'badge' : 'wire-value';
      const g = svg('g', { class: `${cls} empty` + (at ? '' : ' unplaced'), tabindex: '0', role: 'button', 'data-path': r.path }, this.gTag);
      if (item.kind === 'badge') g.dataset.block = item.own; else g.dataset.edge = item.edges.join(' ');
      if (at && at.leader && i === 0) svg('line', { class: 'leader', x1: round(at.leader[0][0]), y1: round(at.leader[0][1]), x2: round(at.leader[1][0]), y2: round(at.leader[1][1]) }, g);
      const box = at ? { x: at.x, y: at.y + i * ROW, w: item.w, h: TAG_H } : { x: 0, y: 0, w: 0, h: 0 };
      svg('rect', { class: 'slot', x: box.x, y: box.y, width: box.w, height: box.h }, g);
      const chip = svg('rect', { class: 'chip', x: box.x, y: box.y, width: box.w, height: TAG_H, rx: item.kind === 'badge' ? 8.5 : 3 }, g);
      const text = svg('text', { x: box.x + box.w / 2, y: box.y + 9 }, g);
      const title = svg('title', {}, g);
      const slot = { g, chip, text, title, box, chars: r.chars, adv: item.adv, pad: item.kind === 'badge' ? PAD.badge : PAD.tag, align: at ? at.align : 'middle', path: r.path };
      // A slot that hides members of its bundle opens the member list.
      const hides = item.kind === 'badge' ? i === item.rows.length - 1 && item.more > 0 : this.edges.get(item.own).paths.from.length > 1;
      const where = hides ? { type: item.kind === 'badge' ? 'block' : 'edge', id: item.own } : undefined;
      if (at && at.leader && i === 0) svg('circle', { class: 'leader-dot', cx: round(at.leader[0][0]), cy: round(at.leader[0][1]), r: 2.2 }, g);
      const pick = (e) => { e.stopPropagation(); this.opts.onPick('value', g.dataset.path, where); };
      g.addEventListener('click', pick);
      g.addEventListener('keydown', (e) => { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); pick(e); } });
      rows.push(slot);
    });
    if (item.kind === 'badge') slots.badges.set(item.own, { item, rows });
    else for (const id of item.edges) slots.tags.set(id, { item, rows, lead: item.edges[0] });
  }

  // Fills a slot with a value: text shortened to the reserved width when a
  // mixed x/z vector is longer, the chip sized to the text.
  fill(slot, text, cls, title) {
    const shown = text.length > slot.chars ? text.slice(0, Math.max(1, slot.chars - 1)) + '…' : text;
    const w = Math.min(slot.box.w, Math.ceil(shown.length * slot.adv + slot.pad));
    const x = slot.align === 'start' ? slot.box.x : slot.align === 'end' ? slot.box.x + slot.box.w - w : slot.box.x + (slot.box.w - w) / 2;
    slot.chip.setAttribute('x', round(x));
    slot.chip.setAttribute('width', w);
    slot.text.setAttribute('x', round(x + w / 2));
    slot.text.textContent = shown;
    slot.title.textContent = title + (shown !== text ? `\nshown shortened; the value is ${text}` : '');
    slot.g.setAttribute('class', `${slot.g.classList.contains('badge') ? 'badge' : 'wire-value'} ${cls}` + (slot.g.classList.contains('unplaced') ? ' unplaced' : ''));
  }

  // frame: { blocks: { id: [{ path, text, cls, short }] }, edges: { id: { path, text, cls, lit } } }
  // flow: { span } runs a pulse along the lit wires in signal order.
  setFrame(frame, flow) {
    this.frame = frame;
    this.pulses.forEach((a) => a.cancel());
    this.pulses = [];
    this.gLit.replaceChildren();
    if (!this.layout()) return;
    this.paint(frame);
    if (!frame) return;
    const depth = this.litDepths(frame);
    const maxDepth = Math.max(0, ...depth.values());
    for (const [id, f] of Object.entries(frame.edges)) {
      const w = this.edges.get(id);
      if (!w || !f.lit) continue;
      const g = svg('g', { class: 'lit' + (w.bus ? ' bus' : '') + (f.cls !== 'ok' ? ' v-' + f.cls : '') }, this.gLit);
      const line = this.strand(w.pts, 'lit', g, null, w);
      if (flow && !reducedMotion()) this.pulse(line, g, flow.span, depth.get(id) || 0, maxDepth);
    }
  }

  // Writes a frame's values into the placed slots; hides slots without one
  // and clears them, so no value of an earlier frame or run stays behind.
  paint(frame) {
    const s = this.slots;
    const blank = (r) => { r.g.classList.add('empty'); r.text.textContent = ''; r.title.textContent = ''; };
    for (const { rows } of s.badges.values()) rows.forEach(blank);
    const done = new Set();
    for (const t of s.tags.values()) {
      if (done.has(t.item)) continue;
      done.add(t.item);
      const f = frame && frame.edges[t.lead];
      const r = t.rows[0];
      if (!f || f.text === undefined) { blank(r); continue; }
      const lit = t.item.edges.some((e) => frame.edges[e] && frame.edges[e].lit);
      this.fill(r, f.text, `v-${f.cls}` + (lit ? ' lit' : ''), f.title + (t.item.edges.length > 1 ? `\nshown once for ${t.item.edges.join(', ')}` : ''));
      r.g.dataset.path = f.path;
    }
    if (!frame) return;
    for (const [id, { rows }] of s.badges) {
      const list = frame.blocks[id];
      if (!list || !list.length) continue;
      const shown = list.slice(0, rows.length);
      const more = list.length - shown.length;
      shown.forEach((v, i) => {
        const text = (list.length > 1 ? `${v.short} ${v.text}` : v.text) + (i === shown.length - 1 && more > 0 ? ` +${more}` : '');
        this.fill(rows[i], text, `v-${v.cls}` + (v.changed ? ' changed' : ''), v.title);
        rows[i].g.dataset.path = v.path;
      });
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

  // trace: { blocks: Map(id -> 'now'|'past'), edges: Map(id -> 'now'|'past') }
  setTrace(trace) {
    this.gTrace.replaceChildren();
    for (const blk of this.blocks.values()) blk.g.classList.remove('tr', 'tr-now', 'tr-reset');
    if (!trace) return;
    for (const [id, state] of trace.edges) {
      const w = this.edges.get(id);
      if (!w) continue;
      const g = svg('g', { class: 'trace ' + state }, this.gTrace);
      this.strand(w.pts, 'trace', g, null, w);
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
