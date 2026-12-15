// The drawing surface: renders the document as SVG and turns pointer input
// into edits through the app (select, move, connect, add).

import {
  GRID, HEAD, DESC, snap, ports, blockHeight, portY, anchors, route, rounded, labelAt,
  isInst, isPin, instanceName, title, wireWidth, endName, hue,
} from './model.js';

const NS = 'http://www.w3.org/2000/svg';
const esc = (s) => String(s).replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' })[c]);

export class Canvas {
  constructor(svg, app) {
    this.svg = svg;
    this.world = svg.querySelector('#world');
    this.pattern = svg.querySelector('#dots');
    this.app = app;
    this.view = { x: 40, y: 40, k: 1 };
    this.mode = null;
    this.bind();
  }

  // ---- coordinates -------------------------------------------------------
  toWorld(e) {
    const r = this.svg.getBoundingClientRect();
    return [(e.clientX - r.left - this.view.x) / this.view.k, (e.clientY - r.top - this.view.y) / this.view.k];
  }

  applyView() {
    const { x, y, k } = this.view;
    this.world.setAttribute('transform', `translate(${x} ${y}) scale(${k})`);
    this.pattern.setAttribute('patternTransform', `translate(${x} ${y}) scale(${k})`);
  }

  zoomAt(cx, cy, f) {
    const k = Math.min(3, Math.max(0.2, this.view.k * f));
    const r = k / this.view.k;
    this.view.x = cx - (cx - this.view.x) * r;
    this.view.y = cy - (cy - this.view.y) * r;
    this.view.k = k;
    this.applyView();
  }

  zoomBy(f) {
    const r = this.svg.getBoundingClientRect();
    this.zoomAt(r.width / 2, r.height / 2, f);
  }

  fit() {
    const doc = this.app.doc;
    const r = this.svg.getBoundingClientRect();
    if (!doc || !doc.blocks.length || !r.width) {
      this.view = { x: 40, y: 40, k: 1 };
      return this.applyView();
    }
    let x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity;
    for (const b of doc.blocks) {
      x0 = Math.min(x0, b.geom.x);
      y0 = Math.min(y0, b.geom.y);
      x1 = Math.max(x1, b.geom.x + b.geom.w);
      y1 = Math.max(y1, b.geom.y + (b._h || b.geom.h) + 40);
    }
    const pad = 60;
    const k = Math.min(1.4, (r.width - 2 * pad) / (x1 - x0), (r.height - 2 * pad) / (y1 - y0));
    this.view = { k, x: (r.width - (x1 - x0) * k) / 2 - x0 * k, y: (r.height - (y1 - y0) * k) / 2 - y0 * k };
    this.applyView();
  }

  center() {
    const r = this.svg.getBoundingClientRect();
    return [(r.width / 2 - this.view.x) / this.view.k, (r.height / 2 - this.view.y) / this.view.k];
  }

  // ---- rendering ---------------------------------------------------------
  render() {
    const doc = this.app.doc;
    this.applyView();
    if (!doc) { this.world.innerHTML = ''; return; }
    let p = ports(doc);
    for (const b of doc.blocks) b._h = blockHeight(b, p.get(b.id));
    p = ports(doc); // again, now that heights are known
    const sel = this.app.sel;
    const bad = this.app.badIds();
    const hues = new Set(['wire']);
    let wires = '';
    doc.wires.forEach((w, i) => {
      if (!this.app.byId(w.source) || !this.app.byId(w.target)) return;
      const { from, to, s, t } = anchors(doc, w, p);
      const pts = route(from, to, s, t, i);
      wires += this.wire(w, pts, sel && sel.id === w.id, bad.has(w.id), hues);
    });
    let blocks = '';
    for (const b of doc.blocks) blocks += this.block(b, p.get(b.id), sel && sel.id === b.id, bad.has(b.id));
    const markers = [...hues].map((h) => {
      const fill = h === 'wire' ? 'var(--wire)' : h;
      return `<marker id="m-${h.replace('#', '')}" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="8" markerHeight="8" markerUnits="userSpaceOnUse" orient="auto"><path d="M0 1 L10 5 L0 9 z" fill="${fill}"/></marker>`;
    }).join('');
    this.world.innerHTML = `<defs>${markers}</defs><g class="wires">${wires}</g><g class="blocks">${blocks}</g>${this.overlay || ''}`;
  }

  wire(w, pts, selected, bad, hues) {
    const doc = this.app.doc;
    const d = rounded(pts);
    const c = w.carries;
    const { at, horizontal } = labelAt(pts);
    let body = `<path class="glow" d="${d}"/>`;
    let cls = 'wire';
    if (c.type === 'interface') {
      const h = hue(c.interface);
      hues.add(h);
      cls += ' iface';
      // Stop the rail short of the block so the arrowhead shows.
      body += `<path class="rail" d="${d}" stroke="${h}" stroke-opacity="0.9"/><path class="core" d="${d}"/>`;
      const end = pts[pts.length - 1];
      body += `<path d="M${end[0] - 11} ${end[1] - 6} L${end[0]} ${end[1]} L${end[0] - 11} ${end[1] + 6} z" fill="${h}"/>`;
      const label = c.interface;
      const tw = label.length * 6.9 + 18;
      body += `<g transform="translate(${at[0] - tw / 2} ${at[1] - 9})"><rect class="chip" width="${tw}" height="18" rx="9" fill="${h}"/><text class="chip-text" x="${tw / 2}" y="12.5" text-anchor="middle">${esc(label)}</text></g>`;
    } else {
      const width = wireWidth(doc, w) || 1;
      if (width > 1) cls += ' bus';
      body += `<path class="line" d="${d}" marker-end="url(#m-wire)"/>`;
      if (width > 1) {
        const [x0, y0] = pts[0];
        const [x1, y1] = pts[1];
        const dx = Math.sign(x1 - x0), dy = Math.sign(y1 - y0);
        const tx = x0 + dx * 16, ty = y0 + dy * 16;
        body += `<line class="tick" x1="${tx - 4}" y1="${ty + 5}" x2="${tx + 4}" y2="${ty - 5}"/><text class="label" x="${tx + 2}" y="${ty - 8}" text-anchor="middle">${width}</text>`;
      }
      if (c.type === 'signal') {
        const name = c.from === c.to ? c.from : `${c.from} → ${c.to}`;
        body += horizontal
          ? `<text class="label" x="${at[0]}" y="${at[1] - 7}" text-anchor="middle">${esc(name)}</text>`
          : `<text class="label" x="${at[0] + 8}" y="${at[1] + 4}">${esc(name)}</text>`;
      }
    }
    body += `<path class="hit" d="${d}"/>`;
    if (selected) cls += ' sel';
    if (bad) cls += ' err';
    return `<g class="${cls}" data-wire="${esc(w.id)}">${body}</g>`;
  }

  block(b, p, selected, bad) {
    const { x, y, w } = b.geom;
    const h = b._h;
    let cls = `block ${b.kind}`;
    if (isPin(b)) cls += ' pin';
    if (b.kind === 'interface') cls += ' legacy';
    if (selected) cls += ' sel';
    if (bad) cls += ' err';
    if (this.dropTarget === b.id) cls += ' drop';
    let s = '';
    if (isInst(b)) {
      s += `<rect class="body" width="${w}" height="${h}" rx="10"/>`;
      s += `<path class="head" d="M1 10 Q1 1 10 1 H${w - 10} Q${w - 1} 1 ${w - 1} 10 V${HEAD - 6} H1 Z"/>`;
      if (b.kind === 'sync') s += `<path class="bar" d="M1 10 Q1 1 10 1 H${w - 10} Q${w - 1} 1 ${w - 1} 10 V6 H1 Z"/>`;
      s += `<text class="title" x="${w / 2}" y="22" text-anchor="middle">${esc(b.module || 'unnamed')}</text>`;
      s += `<text class="inst" x="${w / 2}" y="35" text-anchor="middle">${esc(instanceName(b))}</text>`;
      (b.description || []).filter(Boolean).forEach((line, i) => {
        s += `<text class="desc" x="12" y="${HEAD + 8 + i * DESC}">${esc(clip(line, w / 6.4))}</text>`;
      });
      p.left.forEach((port, i) => {
        const py = portY(b, i) - y;
        const wire = this.app.wire(port.wire);
        const col = wire && wire.carries.type === 'interface' ? hue(wire.carries.interface) : 'var(--block-line)';
        s += `<circle cx="0" cy="${py}" r="3.5" fill="${col}"/><text class="port-name" x="9" y="${py + 3.5}">${esc(clip(port.name, w / 13))}</text>`;
      });
      p.right.forEach((port, i) => {
        const py = portY(b, i) - y;
        const wire = this.app.wire(port.wire);
        const col = wire && wire.carries.type === 'interface' ? hue(wire.carries.interface) : 'var(--block-line)';
        s += `<circle cx="${w}" cy="${py}" r="3.5" fill="${col}"/><text class="port-name" x="${w - 9}" y="${py + 3.5}" text-anchor="end">${esc(clip(port.name, w / 13))}</text>`;
      });
      if (b.kind === 'sync') s += `<path d="M1 ${h - 18} L10 ${h - 12} L1 ${h - 6}" fill="none" stroke="var(--block-line)" stroke-width="1.25"/>`;
      s += `<circle class="handle" data-handle="${esc(b.id)}" cx="${w}" cy="${h - 14}" r="6"/>`;
    } else if (isPin(b)) {
      const d = b.kind === 'input'
        ? `M0 4 Q0 0 4 0 H${w - 14} L${w} ${h / 2} L${w - 14} ${h} H4 Q0 ${h} 0 ${h - 4} Z`
        : `M0 0 H${w - 4} Q${w} 0 ${w} 4 V${h - 4} Q${w} ${h} ${w - 4} ${h} H0 L14 ${h / 2} Z`;
      s += `<path class="body" d="${d}"/>`;
      const tx = b.kind === 'input' ? 12 : 24;
      s += `<text class="title" x="${tx}" y="${h / 2 + 4}">${esc(b.name)}</text>`;
      s += `<text class="inst" x="${b.kind === 'input' ? w - 20 : w - 10}" y="${h / 2 + 4}" text-anchor="end">${b.width > 1 ? `[${b.width - 1}:0]` : ''}</text>`;
      if (b.kind === 'input') s += `<circle class="handle" data-handle="${esc(b.id)}" cx="${w}" cy="${h / 2}" r="6"/>`;
    } else if (b.kind === 'note') {
      s += `<rect class="body" width="${w}" height="${h}" rx="6"/>`;
      wrap(b.text || '', w / 6.6).slice(0, Math.floor((h - 8) / 16)).forEach((line, i) => {
        s += `<text class="desc" x="10" y="${20 + i * 16}">${esc(line)}</text>`;
      });
    } else if (b.kind === 'omit') {
      s += `<rect class="body" width="${w}" height="${h}" rx="6"/>`;
      s += `<text class="inst" x="10" y="20">${esc(clip(title(b), w / 6.6))}</text>`;
      wrap(b.reason || '', w / 6.6).slice(0, 2).forEach((line, i) => {
        s += `<text class="desc" x="10" y="${38 + i * 16}">${esc(line)}</text>`;
      });
    } else if (b.kind === 'interface') {
      s += `<rect class="body" width="${w}" height="${h}" rx="6"/>`;
      s += `<text class="title" x="10" y="22">interface ${esc(b.iface.name)}</text>`;
      b.iface.signal.forEach((sig, i) => {
        s += `<text class="desc" x="10" y="${HEAD + 4 + i * DESC}">${sig.dir} ${esc(sig.name)}${sig.width > 1 ? ` [${sig.width - 1}:0]` : ''}</text>`;
      });
    }
    return `<g class="${cls}" data-block="${esc(b.id)}" transform="translate(${x} ${y})">${s}</g>`;
  }

  // ---- input -------------------------------------------------------------
  bind() {
    const svg = this.svg;
    svg.addEventListener('pointerdown', (e) => this.down(e));
    svg.addEventListener('pointermove', (e) => this.move(e));
    svg.addEventListener('pointerup', (e) => this.up(e));
    svg.addEventListener('pointercancel', (e) => this.up(e));
    svg.addEventListener('dblclick', (e) => {
      const blk = e.target.closest('[data-block]');
      if (blk) return this.app.focusInspector();
      if (!e.target.closest('[data-wire]') && this.app.doc) {
        const [x, y] = this.toWorld(e);
        this.app.addBlock('module', [x, y]);
      }
    });
    svg.addEventListener('wheel', (e) => {
      e.preventDefault();
      const r = svg.getBoundingClientRect();
      if (e.ctrlKey || e.metaKey) this.zoomAt(e.clientX - r.left, e.clientY - r.top, Math.exp(-e.deltaY * 0.0022));
      else {
        this.view.x -= e.shiftKey ? e.deltaY : e.deltaX;
        this.view.y -= e.shiftKey ? 0 : e.deltaY;
        this.applyView();
      }
    }, { passive: false });
    svg.addEventListener('dragover', (e) => {
      if (this.app.doc && e.dataTransfer.types.includes('text/x-circus-add')) e.preventDefault();
    });
    svg.addEventListener('drop', (e) => {
      const kind = e.dataTransfer.getData('text/x-circus-add');
      if (!kind || !this.app.doc) return;
      e.preventDefault();
      this.app.addBlock(kind, this.toWorld(e));
    });
  }

  down(e) {
    if (e.button !== 0 && e.button !== 1) return;
    this.svg.focus();
    const handle = e.target.closest('[data-handle]');
    const blk = e.target.closest('[data-block]');
    const wire = e.target.closest('[data-wire]');
    const at = this.toWorld(e);
    this.svg.setPointerCapture(e.pointerId);
    if (e.button === 1 || (!handle && !blk && !wire)) {
      this.mode = { kind: 'pan', start: [e.clientX, e.clientY], view: { ...this.view }, moved: false };
      return;
    }
    if (handle) {
      const id = handle.dataset.handle;
      this.mode = { kind: 'link', from: id, at };
      this.svg.classList.add('linking');
      return;
    }
    if (wire) {
      this.app.select({ type: 'wire', id: wire.dataset.wire });
      this.mode = null;
      return;
    }
    const id = blk.dataset.block;
    const b = this.app.byId(id);
    this.app.select({ type: 'block', id });
    this.mode = { kind: 'drag', id, start: at, geom: { ...b.geom }, moved: false };
  }

  move(e) {
    const m = this.mode;
    if (!m) return;
    if (m.kind === 'pan') {
      const dx = e.clientX - m.start[0];
      const dy = e.clientY - m.start[1];
      if (Math.abs(dx) + Math.abs(dy) > 3) {
        m.moved = true;
        this.svg.classList.add('panning');
      }
      this.view.x = m.view.x + dx;
      this.view.y = m.view.y + dy;
      this.applyView();
    } else if (m.kind === 'drag') {
      const [x, y] = this.toWorld(e);
      const nx = snap(m.geom.x + x - m.start[0]);
      const ny = snap(m.geom.y + y - m.start[1]);
      const b = this.app.byId(m.id);
      if (!b || (nx === b.geom.x && ny === b.geom.y)) return;
      if (!m.moved) {
        this.app.checkpoint();
        m.moved = true;
      }
      b.geom.x = nx;
      b.geom.y = ny;
      this.render();
    } else if (m.kind === 'link') {
      const [x, y] = this.toWorld(e);
      const src = this.app.byId(m.from);
      const sx = src.geom.x + src.geom.w;
      const sy = isPin(src) ? src.geom.y + src._h / 2 : src.geom.y + src._h - 14;
      const under = document.elementFromPoint(e.clientX, e.clientY);
      const target = under && under.closest('[data-block]');
      const tid = target && target.dataset.block !== m.from ? target.dataset.block : null;
      this.dropTarget = tid && this.app.canTarget(tid) ? tid : null;
      this.overlay = `<path class="rubber" d="${rounded([[sx, sy], [(sx + x) / 2, sy], [(sx + x) / 2, y], [x, y]])}"/>`;
      this.render();
    }
  }

  up(e) {
    const m = this.mode;
    this.mode = null;
    this.svg.classList.remove('panning', 'linking');
    if (!m) return;
    if (m.kind === 'pan' && !m.moved) this.app.select(null);
    if (m.kind === 'drag' && m.moved) this.app.changed();
    if (m.kind === 'link') {
      const target = this.dropTarget;
      this.dropTarget = null;
      this.overlay = '';
      if (target) this.app.connect(m.from, target);
      else this.render();
    }
  }
}

function clip(s, n) {
  n = Math.max(4, Math.floor(n));
  return s.length > n ? `${s.slice(0, n - 1)}…` : s;
}

function wrap(text, n) {
  n = Math.max(8, Math.floor(n));
  const out = [];
  for (const para of text.split('\n')) {
    let line = '';
    for (const word of para.split(/\s+/)) {
      if (line && (line + ' ' + word).length > n) {
        out.push(line);
        line = word;
      } else line = line ? `${line} ${word}` : word;
    }
    out.push(line);
  }
  return out;
}

export { GRID, endName };
