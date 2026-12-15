// The drawing being edited: a sketch (the engine's model of a text page,
// docs/contracts.md "Sketch") with notes folded in as blocks, plus derived
// ports and geometry. Nothing here decides what the drawing means; the engine
// does that when it validates or saves it.

export const GRID = 10;
export const HEAD = 46;     // module title and instance
export const ROW = 22;      // one port
export const DESC = 16;     // one description line

export function snap(v) { return Math.round(v / GRID) * GRID; }

let counter = 0;
export function uid(prefix, taken) {
  let id;
  do { id = `${prefix}${++counter}`; } while (taken.has(id));
  return id;
}

export function fromSketch(s) {
  const blocks = s.blocks.map((b) => structuredClone(b));
  for (const n of s.notes || []) blocks.push({ id: n.id, kind: 'note', text: n.text, geom: { ...n.geom }, description: [] });
  return { page: s.page, blocks, wires: s.wires.map((w) => structuredClone(w)) };
}

export function toSketch(doc) {
  const blocks = [];
  const notes = [];
  for (const b of doc.blocks) {
    const geom = { x: b.geom.x, y: b.geom.y, w: b.geom.w, h: b._h || b.geom.h };
    if (b.kind === 'note') notes.push({ id: b.id, text: b.text, geom });
    else {
      const { _h, ...rest } = b;
      blocks.push({ ...rest, geom });
    }
  }
  return { page: doc.page, blocks, wires: doc.wires.map((w) => ({ ...w, points: [] })), notes };
}

export function ids(doc) {
  return new Set([...doc.blocks.map((b) => b.id), ...doc.wires.map((w) => w.id)]);
}

export const isInst = (b) => b.kind === 'module' || b.kind === 'sync';
export const isPin = (b) => b.kind === 'input' || b.kind === 'output';

export function title(b) {
  switch (b.kind) {
    case 'module': case 'sync': return b.module || 'unnamed';
    case 'input': case 'output': return b.name;
    case 'omit': return `omit ${b.names.join(', ')}`;
    case 'interface': return `interface ${b.iface.name}`;
    default: return '';
  }
}

export function instanceName(b) {
  return b.instance || `u_${b.module}`;
}

/** Name of a wire at one end: 'source' or 'target'. */
export function endName(doc, w, end) {
  const c = w.carries;
  if (c.type === 'pin') {
    const pin = byId(doc, end === 'source' ? w.target : w.source);
    return c.port || (pin && isPin(pin) ? pin.name : '');
  }
  return end === 'source' ? c.from : c.to;
}

export function byId(doc, id) {
  return doc.blocks.find((b) => b.id === id);
}

/** Bits a wire carries, or null for an interface. */
export function wireWidth(doc, w) {
  const c = w.carries;
  if (c.type === 'signal') return c.width;
  if (c.type === 'pin') {
    const a = byId(doc, w.source);
    const b = byId(doc, w.target);
    const pin = a && isPin(a) ? a : b;
    return pin ? pin.width : 1;
  }
  return null;
}

/** Ports on each block, derived from the wires: inputs left, outputs right. */
export function ports(doc) {
  const out = new Map(doc.blocks.map((b) => [b.id, { left: [], right: [] }]));
  const center = (id) => {
    const b = byId(doc, id);
    return b ? b.geom.y + (b._h || b.geom.h) / 2 : 0;
  };
  for (const w of doc.wires) {
    const s = out.get(w.source);
    const t = out.get(w.target);
    if (s) s.right.push({ wire: w.id, name: endName(doc, w, 'source'), other: center(w.target) });
    if (t) t.left.push({ wire: w.id, name: endName(doc, w, 'target'), other: center(w.source) });
  }
  for (const p of out.values()) {
    for (const side of [p.left, p.right]) side.sort((a, b) => a.other - b.other || a.name.localeCompare(b.name));
  }
  return out;
}

/** Height a block needs for its ports and text. */
export function blockHeight(b, p) {
  if (isPin(b)) return 36;
  if (b.kind === 'note' || b.kind === 'omit') return Math.max(b.geom.h, 50);
  if (b.kind === 'interface') return HEAD + b.iface.signal.length * DESC + 12;
  const rows = Math.max(p.left.length, p.right.length, 1);
  const desc = (b.description || []).filter(Boolean).length;
  return Math.max(84, HEAD + desc * DESC + rows * ROW + 8);
}

export function portY(b, i) {
  const desc = (b.description || []).filter(Boolean).length;
  return b.geom.y + HEAD + desc * DESC + ROW / 2 + 4 + i * ROW;
}

/** Where a wire leaves its source and enters its target. */
export function anchors(doc, w, p) {
  const s = byId(doc, w.source);
  const t = byId(doc, w.target);
  const sp = p.get(w.source).right;
  const tp = p.get(w.target).left;
  const si = sp.findIndex((x) => x.wire === w.id);
  const ti = tp.findIndex((x) => x.wire === w.id);
  const at = (b, i, side) => {
    const x = side === 'right' ? b.geom.x + b.geom.w : b.geom.x;
    const y = isInst(b) ? portY(b, i) : b.geom.y + (b._h || b.geom.h) / 2;
    return [x, y];
  };
  return { from: at(s, si, 'right'), to: at(t, ti, 'left'), s, t };
}

/** An orthogonal route between two anchors, with a lane offset per wire. */
export function route(from, to, s, t, lane) {
  const [sx, sy] = from;
  const [tx, ty] = to;
  const off = ((lane % 5) - 2) * 6;
  if (tx - sx >= 16) {
    if (Math.abs(sy - ty) < 1) return [[sx, sy], [tx, ty]];
    const mid = Math.round(sx + Math.max(8, (tx - sx) / 2 + off));
    return [[sx, sy], [Math.min(mid, tx - 8), sy], [Math.min(mid, tx - 8), ty], [tx, ty]];
  }
  // Backwards: leave right, cross in the gap between the blocks (or below
  // both), and enter from the left.
  const sTop = s.geom.y, sBot = s.geom.y + (s._h || s.geom.h);
  const tTop = t.geom.y, tBot = t.geom.y + (t._h || t.geom.h);
  let y;
  if (tTop - sBot >= 24) y = (sBot + tTop) / 2 + off;
  else if (sTop - tBot >= 24) y = (tBot + sTop) / 2 + off;
  else y = Math.max(sBot, tBot) + 28 + Math.abs(off) * 2;
  return [[sx, sy], [sx + 18, sy], [sx + 18, y], [tx - 18, y], [tx - 18, ty], [tx, ty]];
}

/** SVG path through points with rounded corners. */
export function rounded(pts, r = 7) {
  if (pts.length < 2) return '';
  let d = `M${pts[0][0]} ${pts[0][1]}`;
  for (let i = 1; i < pts.length - 1; i++) {
    const [px, py] = pts[i - 1];
    const [x, y] = pts[i];
    const [nx, ny] = pts[i + 1];
    const r1 = Math.min(r, Math.hypot(x - px, y - py) / 2, Math.hypot(nx - x, ny - y) / 2);
    const ax = x - Math.sign(x - px) * r1;
    const ay = y - Math.sign(y - py) * r1;
    const bx = x + Math.sign(nx - x) * r1;
    const by = y + Math.sign(ny - y) * r1;
    d += ` L${ax} ${ay} Q${x} ${y} ${bx} ${by}`;
  }
  const [lx, ly] = pts[pts.length - 1];
  return `${d} L${lx} ${ly}`;
}

/** The longest segment's midpoint, for a wire's label. */
export function labelAt(pts) {
  let best = 0;
  let at = pts[0];
  let horizontal = true;
  for (let i = 1; i < pts.length; i++) {
    const len = Math.hypot(pts[i][0] - pts[i - 1][0], pts[i][1] - pts[i - 1][1]);
    const h = pts[i][1] === pts[i - 1][1];
    if (len > best + (h ? 20 : 0)) {
      best = len;
      at = [(pts[i][0] + pts[i - 1][0]) / 2, (pts[i][1] + pts[i - 1][1]) / 2];
      horizontal = h;
    }
  }
  return { at, horizontal };
}

const HUES = ['#6E46E0', '#0E7490', '#C2410C', '#15803D', '#BE185D', '#1D4ED8', '#A16207', '#7C3AED'];
export function hue(name) {
  let h = 0;
  for (const c of name) h = (h * 31 + c.charCodeAt(0)) >>> 0;
  return HUES[h % HUES.length];
}

export function decl(width, name) {
  return `logic${width > 1 ? ` [${width - 1}:0]` : ''} ${name}`;
}

export const IDENT = /^[A-Za-z_][A-Za-z0-9_$]*$/;

/** Undo and redo over whole-document snapshots. */
export class History {
  constructor() { this.past = []; this.future = []; }
  push(doc) {
    this.past.push(JSON.stringify(doc));
    if (this.past.length > 200) this.past.shift();
    this.future = [];
  }
  undo(doc) {
    if (!this.past.length) return null;
    this.future.push(JSON.stringify(doc));
    return JSON.parse(this.past.pop());
  }
  redo(doc) {
    if (!this.future.length) return null;
    this.past.push(JSON.stringify(doc));
    return JSON.parse(this.future.pop());
  }
}
