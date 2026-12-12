"""Geometry test of the view's diagram layout, in headless Chrome.

    python viewer/test/layout.py PAGES_DIR [--example minisoc|spectrum-soc] [--report]

PAGES_DIR holds the pages viewer/test/pages.sh writes for the example. For
every diagram page of a clean run and of a run with findings, at 1600x940 and
1280x800, at several cycles, after stepping back, with a trace active and
after a reload, the test reads the drawn SVG and checks what the viewer
places:

  overlay/overlay  value tags, badges and finding marks are pairwise disjoint
  overlay/shape    no overlay lies on a block (a finding mark may touch its own)
  overlay/wire     no overlay covers a wire that does not carry its signal
  overlay/label    no overlay covers an edge label, a note or a page text
  label/wire       no wire strikes through an edge label: a label on a wire
                   has an opaque plate of the page colour between the two
  leader           a value away from its wire or block has a leader, which
                   crosses no other leader, edge label or unrelated wire
  wire end         every wire ends on the outline drawn for its block
  extent           every text, overlay, shape and wire lies inside the viewBox
  click            the point at an overlay's centre hits that overlay, and a
                   click on it starts a trace of its own signal
  placement        overlays sit at the same place at every cycle, after
                   stepping back and after a reload

Every value must have a place: the test fails when one is left only in the
inspector. The example pages are drawn without overlaps, so it also fails when
the authored draw.io geometry has blocks that overlap (a pipeline bar is a
block), wires through blocks that are not their ends, or wire ends fixed off
the outline (exitPerimeter=0 / entryPerimeter=0). One crossing is a register
boundary and not a mistake, by the same rule as scripts/diagram-lint.py: a
wire that crosses a pipeline bar straight from one long side to the other,
with the flow. Those are counted on their own as "bar crossing". A wire that
turns inside a bar, runs along it or crosses it backwards is a wire through a
block. Edge labels on other wires or blocks are reported per page and never
fail the test.

Before any page check the test proves each check fires: it moves a drawn
overlay, wire end or label into each mistake and expects the check to report
it. With --report the test prints the counts and exits 0 whatever they are,
to measure an older build.

Needs Playwright for Python and Chrome: Google Chrome by default, Playwright's
own Chromium when CIRCUS_BROWSER_CHANNEL is set to an empty string.
"""

import os
import sys
from pathlib import Path

from playwright.sync_api import sync_playwright

VIEWPORTS = ({"width": 1600, "height": 940}, {"width": 1280, "height": 800})
RUNS = {
    "minisoc": ("clean", "swapped-bundle"),
    "spectrum-soc": ("clean", "cdc-bridge-bypassed"),
}
CYCLES = (0, 3, 8, 21)

VIEWER = ("overlay/overlay", "overlay/shape", "overlay/wire", "overlay/label", "label/wire", "leader", "wire end", "extent", "click")
AUTHORED = ("block/block", "wire through block", "bar crossing", "authored wire end", "label")
# Authored problems the example pages must not have.
AUTHORED_FAIL = ("block/block", "wire through block", "authored wire end")

# Reads the drawn page and returns every problem found, by category, plus
# the placement signature (each overlay's box) for the identity check.
GEOMETRY = r"""() => {
  const app = window.circus;
  const svg = document.querySelector('#stage svg.diagram') || document.querySelector('svg.diagram');
  const page = app.currentPage(), inst = app.view.inst, design = app.design;
  const viewer = {}, authored = {};
  const add = (to, cat, msg) => { (to[cat] = to[cat] || []).push(msg); };
  const toRoot = (el) => svg.getScreenCTM().inverse().multiply(el.getScreenCTM());
  const tx = (m, x, y) => [m.a * x + m.c * y + m.e, m.b * x + m.d * y + m.f];
  const r1 = (v) => Math.round(v * 10) / 10;
  const box = (el) => {
    const b = el.getBBox(), m = toRoot(el);
    const ps = [tx(m, b.x, b.y), tx(m, b.x + b.width, b.y), tx(m, b.x, b.y + b.height), tx(m, b.x + b.width, b.y + b.height)];
    const xs = ps.map((p) => p[0]), ys = ps.map((p) => p[1]);
    const x = Math.min(...xs), y = Math.min(...ys);
    return { x, y, w: Math.max(...xs) - x, h: Math.max(...ys) - y };
  };
  const shrink = (r, d) => ({ x: r.x + d, y: r.y + d, w: Math.max(0, r.w - 2 * d), h: Math.max(0, r.h - 2 * d) });
  const overlap = (a, b) => a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
  const name = (r) => `(${r1(r.x)},${r1(r.y)},${r1(r.w)}x${r1(r.h)})`;
  const shown = (el) => { for (let n = el; n && n !== svg; n = n.parentNode) { if (getComputedStyle(n).display === 'none') return false; } return true; };

  // Polygons in root coordinates.
  const corners = (r) => [[r.x, r.y], [r.x + r.w, r.y], [r.x + r.w, r.y + r.h], [r.x, r.y + r.h]];
  const outline = (el) => {
    const m = toRoot(el);
    if (el.tagName === 'polygon') return el.getAttribute('points').trim().split(/[\s,]+/).map(Number).reduce((a, v, i) => (i % 2 ? a[a.length - 1].push(v) : a.push([v]), a), []).map((p) => tx(m, p[0], p[1]));
    if (el.tagName === 'ellipse' || el.tagName === 'circle') {
      const cx = +el.getAttribute('cx'), cy = +el.getAttribute('cy');
      const rx = +(el.getAttribute('rx') || el.getAttribute('r')), ry = +(el.getAttribute('ry') || el.getAttribute('r'));
      return Array.from({ length: 64 }, (_, i) => tx(m, cx + rx * Math.cos(i * Math.PI / 32), cy + ry * Math.sin(i * Math.PI / 32)));
    }
    return corners(box(el));
  };
  const inside = (poly, p) => {
    let c = false;
    for (let i = 0, j = poly.length - 1; i < poly.length; j = i++) {
      const a = poly[i], b = poly[j];
      if ((a[1] > p[1]) !== (b[1] > p[1]) && p[0] < (b[0] - a[0]) * (p[1] - a[1]) / (b[1] - a[1]) + a[0]) c = !c;
    }
    return c;
  };
  const cross = (p, q, r, s) => {
    const d = (q[0] - p[0]) * (s[1] - r[1]) - (q[1] - p[1]) * (s[0] - r[0]);
    if (Math.abs(d) < 1e-9) return false;
    const t = ((r[0] - p[0]) * (s[1] - r[1]) - (r[1] - p[1]) * (s[0] - r[0])) / d;
    const u = ((r[0] - p[0]) * (q[1] - p[1]) - (r[1] - p[1]) * (q[0] - p[0])) / d;
    return t > 0 && t < 1 && u > 0 && u < 1;
  };
  // Whether a segment meets a polygon, also when it passes exactly through
  // corners (a wire at mid height enters a hexagon by its tip).
  const segMeets = (p, q, poly) => inside(poly, p) || inside(poly, q) || edgesOf(poly).some(([r, s]) => cross(p, q, r, s) || (segDist(r, p, q) < 1e-6 && !same(r, p) && !same(r, q)));
  const same = (a, b) => Math.hypot(a[0] - b[0], a[1] - b[1]) < 1e-6;
  const edgesOf = (poly) => poly.map((p, i) => [p, poly[(i + 1) % poly.length]]);
  const polysMeet = (a, b) => a.some((p) => inside(b, p)) || b.some((p) => inside(a, p)) || edgesOf(a).some(([p, q]) => edgesOf(b).some(([r, s]) => cross(p, q, r, s)));
  const segDist = (p, a, b) => {
    const dx = b[0] - a[0], dy = b[1] - a[1], L = dx * dx + dy * dy;
    const t = L ? Math.max(0, Math.min(1, ((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / L)) : 0;
    return Math.hypot(p[0] - a[0] - t * dx, p[1] - a[1] - t * dy);
  };
  const toBoundary = (poly, p) => Math.min(...edgesOf(poly).map(([a, b]) => segDist(p, a, b)));
  // Distance from a segment to a box; 0 when they meet.
  const segBox = (a, b, r) => {
    const poly = corners(r);
    if (inside(poly, a) || inside(poly, b) || edgesOf(poly).some(([p, q]) => cross(a, b, p, q))) return 0;
    return Math.min(...poly.map((c) => segDist(c, a, b)), ...edgesOf(poly).flatMap(([p, q]) => [segDist(a, p, q), segDist(b, p, q)]));
  };
  const pathPoints = (d) => (d.match(/-?[\d.]+(e-?\d+)?/g) || []).map(Number).reduce((a, v, i) => (i % 2 ? a[a.length - 1].push(v) : a.push([v]), a), []);

  // The drawing.
  const vb = svg.viewBox.baseVal;
  const extent = { x: vb.x, y: vb.y, w: vb.width, h: vb.height };
  const blocks = new Map();
  for (const g of svg.querySelectorAll('g.node')) {
    const s = g.querySelector('.shape');
    if (s) blocks.set(g.dataset.id, { g, poly: outline(s), r: box(s), omit: g.classList.contains('k-omit') });
  }
  const model = new Map((page.blocks || []).map((b) => [b.id, b]));
  const wires = new Map();
  for (const g of svg.querySelectorAll('.wires g.wire[data-id]')) {
    const hit = g.querySelector('path.hit');
    if (!hit) continue;
    const m = toRoot(hit);
    wires.set(g.dataset.id, { pts: pathPoints(hit.getAttribute('d')).map((p) => tx(m, p[0], p[1])), half: g.classList.contains('bus') ? 1.2 : 0.7 });
  }
  const fromOf = new Map((page.edges || []).map((e) => [e.id, design.edgePaths(page, inst, e.id).from]));
  const carries = (edgeId, path) => path !== null && (fromOf.get(edgeId) || []).includes(path);
  const dots = [...svg.querySelectorAll('circle.dot')].map((c) => { const b = box(c); return [b.x + b.w / 2, b.y + b.h / 2]; });
  const labels = [];
  for (const t of svg.querySelectorAll('text.wire-label')) if (shown(t) && t.textContent.trim()) labels.push({ r: box(t), text: t.textContent, edge: t.dataset.edge || null });
  const pageText = [];
  for (const t of svg.querySelectorAll('.decorations text')) if (shown(t) && t.textContent.trim()) pageText.push({ r: box(t), text: t.textContent });
  for (const n of svg.querySelectorAll('.decorations rect.note')) pageText.push({ r: box(n), text: 'note' });

  // Overlays: everything the viewer places.
  const overlays = [];
  for (const g of svg.querySelectorAll('g.wire-value, g.badge, g.finding-mark')) {
    if (!shown(g)) continue;
    const el = g.querySelector('rect, circle');
    if (!el) continue;
    const kind = g.classList.contains('badge') ? 'badge' : g.classList.contains('finding-mark') ? 'mark' : 'tag';
    const path = g.dataset.path || null;
    const own = g.dataset.element || g.dataset.edge || g.dataset.block || '';
    const label = (g.querySelector('text') || {}).textContent || '';
    overlays.push({ g, kind, path, own, r: box(el), key: `${kind} ${own} ${path || label}` });
  }
  overlays.sort((a, b) => (a.key < b.key ? -1 : a.key > b.key ? 1 : 0));

  for (let i = 0; i < overlays.length; i++) {
    const o = overlays[i], r = shrink(o.r, 0.5);
    for (let j = i + 1; j < overlays.length; j++) {
      if (overlap(r, shrink(overlays[j].r, 0.5))) add(viewer, 'overlay/overlay', `${o.key} ${name(o.r)} overlaps ${overlays[j].key} ${name(overlays[j].r)}`);
    }
    for (const [id, b] of blocks) {
      if (o.kind === 'mark' && o.own === id) continue;
      if (overlap(r, b.r) && polysMeet(corners(r), b.poly)) add(viewer, 'overlay/shape', `${o.key} ${name(o.r)} lies on block ${id}`);
    }
    for (const [id, w] of wires) {
      if (carries(id, o.path) || (o.kind === 'mark' && o.own === id)) continue;
      let hitAt = -1;
      for (let k = 1; k < w.pts.length && hitAt < 0; k++) if (segBox(w.pts[k - 1], w.pts[k], r) < w.half + 0.3) hitAt = k;
      const end = w.pts[w.pts.length - 1];
      if (hitAt < 0 && segBox(end, end, r) < 4) hitAt = w.pts.length - 1;
      if (hitAt >= 0) add(viewer, 'overlay/wire', `${o.key} ${name(o.r)} covers wire ${id}`);
    }
    for (const d of dots) {
      if (overlap(r, { x: d[0] - 3, y: d[1] - 3, w: 6, h: 6 }) && ![...wires].some(([id, w]) => carries(id, o.path) && w.pts.some((p, k) => k && segDist(d, w.pts[k - 1], p) < 1))) add(viewer, 'overlay/wire', `${o.key} ${name(o.r)} covers a junction dot at ${r1(d[0])},${r1(d[1])}`);
    }
    for (const l of labels.concat(pageText)) {
      if (overlap(r, shrink(l.r, 1))) add(viewer, 'overlay/label', `${o.key} ${name(o.r)} covers "${l.text}"`);
    }
  }

  // Labels against the wires under them.
  const opaque = (el) => { const c = getComputedStyle(el); return Number(c.opacity) === 1 && /^rgb\(|^color\([^/]*\)$/.test(c.fill) && !/, 0\)$/.test(c.fill); };
  const plates = [...svg.querySelectorAll('rect.label-plate')].filter((p) => shown(p) && opaque(p)).map(box);
  for (const l of labels) {
    const ink = shrink(l.r, 1);
    if (plates.some((p) => p.x <= ink.x && p.y <= ink.y && p.x + p.w >= ink.x + ink.w && p.y + p.h >= ink.y + ink.h)) continue;
    for (const [id, w] of wires) if (w.pts.some((p, k) => k && segBox(w.pts[k - 1], p, ink) < w.half)) add(viewer, 'label/wire', `"${l.text}" ${name(l.r)} is struck through by wire ${id}`);
  }

  // Leaders, and values that need one.
  const leads = [];
  for (const o of overlays) {
    const n = o.g.querySelector('line.leader');
    if (n) leads.push({ o, a: [+n.getAttribute('x1'), +n.getAttribute('y1')], b: [+n.getAttribute('x2'), +n.getAttribute('y2')] });
    else if (o.kind === 'tag') {
      const near = [...wires].filter(([id]) => carries(id, o.path)).map(([, w]) => Math.min(...w.pts.map((p, k) => (k ? segBox(w.pts[k - 1], p, o.r) : Infinity))));
      if (!near.length || Math.min(...near) > 13) add(viewer, 'leader', `${o.key} ${name(o.r)} is ${r1(Math.min(...near))} from its wire and has no leader`);
    }
  }
  for (const [i, l] of leads.entries()) {
    for (const m of leads.slice(i + 1)) if (cross(l.a, l.b, m.a, m.b)) add(viewer, 'leader', `the leaders of ${l.o.key} and ${m.o.key} cross`);
    for (const t of labels) if (segBox(l.a, l.b, shrink(t.r, 1)) === 0) add(viewer, 'leader', `the leader of ${l.o.key} crosses "${t.text}"`);
    for (const [id, w] of wires) if (!carries(id, l.o.path) && w.pts.some((p, k) => k && cross(l.a, l.b, w.pts[k - 1], p))) add(viewer, 'leader', `the leader of ${l.o.key} crosses wire ${id}`);
  }

  // Wire ends against the drawn outline.
  for (const e of page.edges || []) {
    const w = wires.get(e.id);
    if (!w || w.pts.length < 2) continue;
    const st = e.style || {};
    for (const [end, blockId, prefix] of [[w.pts[0], e.source, 'exit'], [w.pts[w.pts.length - 1], e.target, 'entry']]) {
      const b = blocks.get(blockId);
      if (!b) continue;
      const gap = toBoundary(b.poly, end);
      if (gap <= 1.0) continue;
      const pinned = st[prefix + 'X'] !== undefined && st[prefix + 'Y'] !== undefined && st[prefix + 'Perimeter'] === '0';
      add(pinned ? authored : viewer, pinned ? 'authored wire end' : 'wire end', `${e.id} ${prefix === 'exit' ? 'leaves' : 'enters'} ${blockId} ${r1(gap)} from its outline at ${r1(end[0])},${r1(end[1])}`);
    }
  }

  // Everything drawn inside the extent.
  const within = (r) => r.x >= extent.x - 0.5 && r.y >= extent.y - 0.5 && r.x + r.w <= extent.x + extent.w + 0.5 && r.y + r.h <= extent.y + extent.h + 0.5;
  for (const t of svg.querySelectorAll('text')) {
    if (!shown(t) || !t.textContent.trim()) continue;
    const r = box(t);
    if (!within(r)) add(viewer, 'extent', `text "${t.textContent}" ${name(r)} outside the extent ${name(extent)}`);
  }
  for (const o of overlays) if (!within(o.r)) add(viewer, 'extent', `${o.key} ${name(o.r)} outside the extent`);
  for (const [id, b] of blocks) if (!within(b.r)) add(viewer, 'extent', `block ${id} ${name(b.r)} outside the extent`);
  for (const [id, w] of wires) for (const p of w.pts) if (!within({ x: p[0], y: p[1], w: 0, h: 0 })) { add(viewer, 'extent', `wire ${id} point ${r1(p[0])},${r1(p[1])} outside the extent`); break; }

  // Clicks: the point at an overlay's centre hits the overlay.
  const stage = svg.closest('.stage') || svg.parentNode;
  const view = stage.getBoundingClientRect();
  const screen = svg.getScreenCTM();
  let unseen = 0;
  for (const o of overlays) {
    const [cx, cy] = tx(screen, o.r.x + o.r.w / 2, o.r.y + o.r.h / 2);
    if (cx < view.left + 1 || cy < view.top + 1 || cx > view.right - 1 || cy > view.bottom - 1) { unseen++; continue; }
    const at = document.elementFromPoint(cx, cy);
    const got = at && at.closest('g.wire-value, g.badge, g.finding-mark');
    if (got !== o.g) add(viewer, 'click', `${o.key}: its centre hits ${got ? got.getAttribute('class') + ' ' + (got.dataset.path || '') : at ? at.tagName + '.' + at.getAttribute('class') : 'nothing'}`);
  }

  // Authored geometry.
  const ids = [...blocks.keys()].sort();
  for (let i = 0; i < ids.length; i++) {
    for (let j = i + 1; j < ids.length; j++) {
      const a = blocks.get(ids[i]), b = blocks.get(ids[j]);
      const ma = model.get(ids[i]) || {}, mb = model.get(ids[j]) || {};
      if (ma.parent === ids[j] || mb.parent === ids[i]) continue;
      if (overlap(shrink(a.r, 0.5), shrink(b.r, 0.5)) && polysMeet(a.poly, b.poly)) add(authored, 'block/block', `${ids[i]} overlaps ${ids[j]}`);
    }
  }
  // A segment that crosses a bar from one long side to the other, with the
  // flow (left to right, or top to bottom for a horizontal bar).
  const crossesForward = (p, q, r) => r.h >= r.w
    ? Math.abs(p[1] - q[1]) < 0.01 && p[1] > r.y && p[1] < r.y + r.h && p[0] <= r.x && q[0] >= r.x + r.w
    : Math.abs(p[0] - q[0]) < 0.01 && p[0] > r.x && p[0] < r.x + r.w && p[1] <= r.y && q[1] >= r.y + r.h;
  for (const e of page.edges || []) {
    const w = wires.get(e.id);
    if (!w) continue;
    for (const [id, b] of blocks) {
      if (id === e.source || id === e.target || b.omit) continue;
      const inner = shrink(b.r, 1.5);
      const inside = w.pts.map((p, k) => k && segBox(w.pts[k - 1], p, inner) === 0 ? k : 0).filter(Boolean);
      if (!inside.length || !w.pts.some((p, k) => k && segMeets(w.pts[k - 1], p, b.poly))) continue;
      const bar = (model.get(id) || {}).kind === 'bar';
      if (bar && inside.every((k) => crossesForward(w.pts[k - 1], w.pts[k], b.r))) add(authored, 'bar crossing', `${e.id} crosses ${id}`);
      else add(authored, 'wire through block', `${e.id} runs through ${id}`);
    }
  }
  for (let i = 0; i < labels.length; i++) {
    const l = labels[i];
    for (let j = i + 1; j < labels.length; j++) if (overlap(shrink(l.r, 1), shrink(labels[j].r, 1))) add(authored, 'label', `"${l.text}" overlaps "${labels[j].text}"`);
    for (const [id, b] of blocks) if (overlap(shrink(l.r, 1), b.r) && polysMeet(corners(shrink(l.r, 1)), b.poly)) add(authored, 'label', `"${l.text}" lies on block ${id}`);
    for (const [id, w] of wires) {
      if (l.edge === id || (l.edge && JSON.stringify(fromOf.get(l.edge)) === JSON.stringify(fromOf.get(id)))) continue;
      if (!l.edge) continue;
      if (w.pts.some((p, k) => k && segBox(w.pts[k - 1], p, shrink(l.r, 1)) < w.half)) add(authored, 'label', `"${l.text}" lies on wire ${id}`);
    }
  }

  const signature = overlays.map((o) => `${o.key} ${name(o.r)}`).concat([`extent ${name(extent)}`]);
  const hidden = svg.querySelectorAll('g.wire-value.unplaced, g.badge.unplaced').length;
  return { viewer, authored, signature, unseen, overlays: overlays.length, hidden, leaders: leads.length };
}"""

# Mistakes to reintroduce in the drawn page, each with the check it must trip.
MUTATIONS = {
    "overlay/overlay": """() => {
      const os = [...document.querySelectorAll('svg.diagram g.wire-value, svg.diagram g.badge')].filter((g) => getComputedStyle(g).display !== 'none');
      const [a, b] = os, ra = a.querySelector('rect').getBBox(), rb = b.querySelector('rect').getBBox();
      a.setAttribute('transform', `translate(${rb.x - ra.x + 3} ${rb.y - ra.y + 2})`);
    }""",
    "overlay/wire": """() => {
      const svg = document.querySelector('svg.diagram');
      const app = window.circus, page = app.currentPage();
      const g = [...svg.querySelectorAll('g.wire-value')].find((t) => getComputedStyle(t).display !== 'none');
      const own = app.design.edgePaths(page, app.view.inst, g.dataset.edge || '').from;
      const e = (page.edges || []).find((e) => !app.design.edgePaths(page, app.view.inst, e.id).from.includes(g.dataset.path) && e.points.length > 1);
      const [a, b] = e.points, r = g.querySelector('rect').getBBox();
      g.setAttribute('transform', `translate(${(a[0] + b[0]) / 2 - r.x - r.width / 2} ${(a[1] + b[1]) / 2 - r.y - r.height / 2})`);
    }""",
    "overlay/shape": """() => {
      const svg = document.querySelector('svg.diagram');
      const g = [...svg.querySelectorAll('g.badge')].find((t) => getComputedStyle(t).display !== 'none');
      const s = svg.querySelector('g.node:not(.k-omit) .shape').getBBox(), r = g.querySelector('rect').getBBox();
      g.setAttribute('transform', `translate(${s.x + s.width / 2 - r.x - r.width / 2} ${s.y + s.height / 2 - r.y - r.height / 2})`);
    }""",
    "overlay/label": """() => {
      const svg = document.querySelector('svg.diagram');
      const g = [...svg.querySelectorAll('g.wire-value')].find((t) => getComputedStyle(t).display !== 'none');
      const l = svg.querySelector('text.wire-label') || svg.querySelector('.decorations text');
      const s = l.getBBox(), r = g.querySelector('rect').getBBox();
      g.setAttribute('transform', `translate(${s.x + s.width / 2 - r.x - r.width / 2} ${s.y + s.height / 2 - r.y - r.height / 2})`);
    }""",
    "label/wire": """() => {
      const svg = document.querySelector('svg.diagram');
      svg.querySelectorAll('.label-plate').forEach((n) => n.remove());
      const w = [...svg.querySelectorAll('.wires g.wire path.hit')][0], l = svg.querySelector('text.wire-label');
      const p = w.getPointAtLength(w.getTotalLength() / 2), r = l.getBBox();
      l.setAttribute('transform', `translate(${p.x - r.x - r.width / 2} ${p.y - r.y - r.height / 2})`);
    }""",
    "leader": """() => {
      const svg = document.querySelector('svg.diagram');
      const g = [...svg.querySelectorAll('g.wire-value')].find((t) => getComputedStyle(t).display !== 'none' && !t.querySelector('.leader'));
      const r = g.querySelector('rect').getBBox(), l = svg.querySelector('text.wire-label').getBBox();
      const n = document.createElementNS('http://www.w3.org/2000/svg', 'line');
      n.setAttribute('class', 'leader');
      for (const [k, v] of Object.entries({ x1: r.x, y1: r.y, x2: l.x + l.width / 2, y2: l.y + l.height / 2 })) n.setAttribute(k, v);
      g.append(n);
    }""",
    "leader: a value away from its wire": """() => {
      const svg = document.querySelector('svg.diagram');
      const g = [...svg.querySelectorAll('g.wire-value')].find((t) => getComputedStyle(t).display !== 'none' && !t.querySelector('.leader'));
      const r = g.querySelector('rect').getBBox(), v = svg.viewBox.baseVal;
      g.setAttribute('transform', `translate(${v.x - 40 - r.x - r.width} ${v.y - 40 - r.y})`);
    }""",
    "wire end": r"""() => {
      // Move the source end of the first wire 8 units off its outline. When
      // the author pinned that end (exitPerimeter=0), drop the pin from the
      // page model in memory first, so the gap counts as the viewer's.
      const svg = document.querySelector('svg.diagram');
      const page = window.circus.currentPage();
      const e = (page.edges || []).find((e) => svg.querySelector(`.wires g.wire[data-id="${e.id}"] path.hit`));
      if (e.style) delete e.style.exitPerimeter;
      const hit = svg.querySelector(`.wires g.wire[data-id="${e.id}"] path.hit`);
      const pts = hit.getAttribute('d').match(/-?[\d.]+/g).map(Number);
      pts[0] -= 8; pts[1] -= 8;
      hit.setAttribute('d', pts.reduce((d, v, i) => d + (i % 2 ? ' ' + v : (i ? ' L' : 'M') + v), ''));
    }""",
    "authored wire end": r"""() => {
      // The same gap at an end the author pinned (exitPerimeter=0).
      const svg = document.querySelector('svg.diagram');
      const page = window.circus.currentPage();
      const e = (page.edges || []).find((e) => svg.querySelector(`.wires g.wire[data-id="${e.id}"] path.hit`));
      e.style = { ...e.style, exitX: '0', exitY: '0', exitPerimeter: '0' };
      const hit = svg.querySelector(`.wires g.wire[data-id="${e.id}"] path.hit`);
      const pts = hit.getAttribute('d').match(/-?[\d.]+/g).map(Number);
      pts[0] -= 8; pts[1] -= 8;
      hit.setAttribute('d', pts.reduce((d, v, i) => d + (i % 2 ? ' ' + v : (i ? ' L' : 'M') + v), ''));
    }""",
    "block/block": """() => {
      const svg = document.querySelector('svg.diagram');
      const [a, b] = [...svg.querySelectorAll('g.node:not(.k-omit)')].map((g) => g.querySelector('.shape'));
      const ra = a.getBBox(), rb = b.getBBox();
      a.setAttribute('transform', `translate(${rb.x - ra.x + 5} ${rb.y - ra.y + 5})`);
    }""",
    "wire through block": """() => {
      const svg = document.querySelector('svg.diagram');
      const page = window.circus.currentPage();
      const b = page.blocks.find((b) => b.kind !== 'bar' && b.kind !== 'omit');
      const e = (page.edges || []).find((e) => e.source !== b.id && e.target !== b.id && svg.querySelector(`.wires g.wire[data-id="${e.id}"] path.hit`) && (e.points.every((p) => p[0] < b.x) || e.points.every((p) => p[0] > b.x + b.w)));
      const s = [...svg.querySelectorAll('g.node')].find((g) => g.dataset.id === b.id).querySelector('.shape').getBBox();
      svg.querySelector(`.wires g.wire[data-id="${e.id}"] path.hit`).setAttribute('d', `M${s.x - 20} ${s.y + s.height / 2} L${s.x + s.width + 20} ${s.y + s.height / 2}`);
    }""",
    "wire through block: turns inside a bar": """() => {
      const svg = document.querySelector('svg.diagram');
      const page = window.circus.currentPage();
      const b = page.blocks.find((b) => b.kind === 'bar' && b.h > b.w);
      const e = (page.edges || []).find((e) => e.source !== b.id && e.target !== b.id && svg.querySelector(`.wires g.wire[data-id="${e.id}"] path.hit`) && (e.points.every((p) => p[0] < b.x) || e.points.every((p) => p[0] > b.x + b.w)));
      const s = [...svg.querySelectorAll('g.node')].find((g) => g.dataset.id === b.id).querySelector('.shape').getBBox();
      svg.querySelector(`.wires g.wire[data-id="${e.id}"] path.hit`).setAttribute('d', `M${s.x - 20} ${s.y + 40} L${s.x + s.width / 2} ${s.y + 40} L${s.x + s.width / 2} ${s.y + 80} L${s.x + s.width + 20} ${s.y + 80}`);
    }""",
    "wire through block: crosses a bar backwards": """() => {
      const svg = document.querySelector('svg.diagram');
      const page = window.circus.currentPage();
      const b = page.blocks.find((b) => b.kind === 'bar' && b.h > b.w);
      const e = (page.edges || []).find((e) => e.source !== b.id && e.target !== b.id && svg.querySelector(`.wires g.wire[data-id="${e.id}"] path.hit`) && (e.points.every((p) => p[0] < b.x) || e.points.every((p) => p[0] > b.x + b.w)));
      const s = [...svg.querySelectorAll('g.node')].find((g) => g.dataset.id === b.id).querySelector('.shape').getBBox();
      svg.querySelector(`.wires g.wire[data-id="${e.id}"] path.hit`).setAttribute('d', `M${s.x + s.width + 20} ${s.y + 40} L${s.x - 20} ${s.y + 40}`);
    }""",
    "bar crossing": """() => {
      const svg = document.querySelector('svg.diagram');
      const page = window.circus.currentPage();
      const b = page.blocks.find((b) => b.kind === 'bar' && b.h > b.w);
      const e = (page.edges || []).find((e) => e.source !== b.id && e.target !== b.id && svg.querySelector(`.wires g.wire[data-id="${e.id}"] path.hit`) && (e.points.every((p) => p[0] < b.x) || e.points.every((p) => p[0] > b.x + b.w)));
      const s = [...svg.querySelectorAll('g.node')].find((g) => g.dataset.id === b.id).querySelector('.shape').getBBox();
      svg.querySelector(`.wires g.wire[data-id="${e.id}"] path.hit`).setAttribute('d', `M${s.x - 20} ${s.y + 40} L${s.x + s.width + 20} ${s.y + 40}`);
    }""",
    "extent": """() => {
      const svg = document.querySelector('svg.diagram');
      const t = svg.querySelector('text.wire-label') || svg.querySelector('g.node text');
      t.setAttribute('transform', `translate(${svg.viewBox.baseVal.x - 100 - t.getBBox().x - t.getBBox().width} 0)`);
    }""",
    "click": """() => {
      const svg = document.querySelector('svg.diagram');
      const os = [...svg.querySelectorAll('g.wire-value, g.badge')].filter((g) => getComputedStyle(g).display !== 'none');
      const victim = os[0].querySelector('rect').getBBox();
      const thief = os[1];
      const r = thief.querySelector('rect').getBBox();
      thief.setAttribute('transform', `translate(${victim.x - r.x} ${victim.y - r.y})`);
    }""",
}


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


class Run:
    def __init__(self, pw, pages_dir, viewport):
        channel = os.environ.get("CIRCUS_BROWSER_CHANNEL", "chrome") or None
        self.browser = pw.chromium.launch(channel=channel)
        self.ctx = self.browser.new_context(viewport=viewport)
        self.dir = Path(pages_dir)
        self.errors = []

    def open(self, name):
        page = self.ctx.new_page()
        page.on("pageerror", lambda e: self.errors.append(f"{name}: page error: {e}"))
        page.on("console", lambda m: self.errors.append(f"{name}: console {m.type}: {m.text}") if m.type == "error" else None)
        page.goto((self.dir / f"{name}.html").resolve().as_uri())
        page.wait_for_selector("svg.diagram")
        page.wait_for_function("window.circus && window.circus.times.length > 0", timeout=30000)
        return page

    def close(self):
        self.browser.close()


def keys(page):
    return page.eval_on_selector_all(".page-link[data-key]", "ls => [...new Set(ls.map(l => l.dataset.key))]")


def show(page, key):
    page.click(f'.page-link[data-key="{key}"]')
    page.wait_for_function("(k) => window.circus.view.key === k", arg=key)


def goto(page, n):
    page.click("#first")
    page.focus("#stage .stage")
    for _ in range(n):
        page.keyboard.press("ArrowRight")


def cycle(page):
    return page.evaluate("window.circus.cycle")


def geometry(page):
    page.mouse.move(0, 0)
    return page.evaluate(GEOMETRY)


class Tally:
    """Worst count per category for each page, and every failure."""

    def __init__(self):
        self.pages = {}
        self.failures = []
        self.samples = {}

    def add(self, where, key, g):
        p = self.pages.setdefault(key, {"viewer": {}, "authored": {}, "hidden": 0, "leaders": 0})
        for side in ("viewer", "authored"):
            for cat, msgs in g[side].items():
                p[side][cat] = max(p[side].get(cat, 0), len(msgs))
                if side == "viewer":
                    self.samples.setdefault((key, cat), f"{where}: {msgs[0]}")
        p["hidden"] = max(p["hidden"], g["hidden"])
        p["leaders"] = max(p["leaders"], g["leaders"])
        for cat, msgs in g["viewer"].items():
            self.failures.append(f"{where}: {cat}: {len(msgs)}: " + "; ".join(msgs[:4]))
        for cat in AUTHORED_FAIL:
            msgs = g["authored"].get(cat, [])
            if msgs:
                self.failures.append(f"{where}: authored {cat}: {len(msgs)}: " + "; ".join(msgs[:4]))
        if g["hidden"]:
            self.failures.append(f"{where}: {g['hidden']} value(s) have no place on the diagram")

    def fail(self, msg):
        self.failures.append(msg)
        print(f"FAIL {msg}")


def problems(g, cat):
    """Problems of a category; a mutation may name a variant after a colon."""
    cat = cat.split(":")[0]
    return g["viewer"].get(cat, []) + g["authored"].get(cat, [])


def prove_checks(run, tally, name, order):
    """Each check reports its mistake when the mistake is drawn: on the first
    page of `order` that has something to draw it with."""
    page = run.open(name)
    for cat, script in MUTATIONS.items():
        errors = []
        for key in order:
            page.reload()
            page.wait_for_function("window.circus && window.circus.times.length > 0", timeout=30000)
            show(page, key)
            goto(page, 8)
            before = problems(geometry(page), cat)
            try:
                page.evaluate(script)
            except Exception as e:  # nothing on this page to draw the mistake with
                errors.append(f"{key}: {str(e).splitlines()[0]}")
                continue
            after = problems(geometry(page), cat)
            new = len(set(after) - set(before))
            if not new:
                tally.fail(f"self-test {cat}: the check did not report the mistake on {name} {key}")
            else:
                print(f"ok   self-test {cat}: reported when drawn on {key} ({new} new)")
            break
        else:
            tally.fail(f"self-test {cat}: could not draw the mistake on any page of {name}: " + "; ".join(errors))
    page.close()


def clicks(page, where, tally):
    """A click on each overlay starts a trace of its own signal; a value that
    stands for a bundle (a "+N" tag or badge row) opens the bundle's member
    list instead, which holds that signal, and its Trace button traces it."""
    n = page.evaluate("document.querySelectorAll('svg.diagram g.wire-value, svg.diagram g.badge').length")
    tried = 0
    for i in range(n):
        target = page.locator("svg.diagram g.wire-value, svg.diagram g.badge").nth(i)
        if not target.is_visible():
            continue
        path = target.get_attribute("data-path")
        target.locator("rect").first.click()
        got = page.evaluate("window.circus.trail.length ? window.circus.trail[0].step.path : null")
        members = page.evaluate("window.circus.card && window.circus.card.kind === 'members' ? window.circus.card.group.members.map((m) => m.path) : null")
        if got is None and members is not None:
            if path not in members:
                tally.fail(f"{where}: the value of {path} opened a member list without it: {members}")
            else:
                page.locator(f'#trace-body .tr-card button.mem-trace[title^="Trace {path} at "]').first.click()
                got = page.evaluate("window.circus.trail.length ? window.circus.trail[0].step.path : null")
        tried += 1
        if got != path:
            tally.fail(f"{where}: clicking the value of {path} traced {got}")
        page.keyboard.press("Escape")
        if page.evaluate("window.circus.trail.length"):
            page.evaluate("window.circus.clearTrace()")
        page.evaluate("window.circus.card && window.circus.setCard(null)")
    return tried


def survey(run, tally, name, viewport, do_clicks):
    page = run.open(name)
    tag = f"{viewport['width']}x{viewport['height']}"
    for key in keys(page):
        show(page, key)
        n_times = page.evaluate("window.circus.times.length")
        sigs = {}
        for c in [c for c in CYCLES if c < n_times] + [n_times // 2]:
            goto(page, c)
            where = f"{name} {key} {tag} cycle {c}"
            g = geometry(page)
            tally.add(where, key, g)
            if sigs and g["signature"] != next(iter(sigs.values())):
                tally.fail(f"{where}: placement differs from cycle {next(iter(sigs))}: " + diff(next(iter(sigs.values())), g["signature"]))
            sigs[c] = g["signature"]
        # Back one cycle.
        last = cycle(page)
        page.focus("#stage .stage")
        page.keyboard.press("ArrowLeft")
        g = geometry(page)
        tally.add(f"{name} {key} {tag} back to {last - 1}", key, g)
        if g["signature"] != sigs[0 if 0 in sigs else next(iter(sigs))]:
            tally.fail(f"{name} {key} {tag}: placement differs after stepping back")
        # A trace from the first value.
        value = page.locator("svg.diagram g.badge, svg.diagram g.wire-value").first
        if value.count():
            value.click()
            page.wait_for_selector("#trace-body .tr-head")
            if page.evaluate("window.circus.view.key") == key:
                g = geometry(page)
                tally.add(f"{name} {key} {tag} trace active", key, g)
            page.evaluate("window.circus.clearTrace()")
            if page.evaluate("window.circus.view.key") != key:
                show(page, key)
        if do_clicks:
            goto(page, 8 if n_times > 8 else 0)
            tried = clicks(page, f"{name} {key} {tag}", tally)
            print(f"ok   clicked {tried} values on {name} {key} {tag}")
        # Reload.
        goto(page, 3 if n_times > 3 else 0)
        before = geometry(page)["signature"]
        page.reload()
        page.wait_for_function("window.circus && window.circus.times.length > 0", timeout=30000)
        show(page, key)
        goto(page, 3 if n_times > 3 else 0)
        after = geometry(page)["signature"]
        if before != after:
            tally.fail(f"{name} {key} {tag}: placement differs after a reload: " + diff(before, after))
    page.close()


def diff(a, b):
    sa, sb = set(a), set(b)
    return f"gone {sorted(sa - sb)[:3]}, new {sorted(sb - sa)[:3]}"


def main():
    args = sys.argv[1:]
    report = "--report" in args
    if report:
        args.remove("--report")
    example = "minisoc"
    if "--example" in args:
        i = args.index("--example")
        example = args[i + 1]
        del args[i:i + 2]
    if len(args) != 1 or example not in RUNS:
        sys.exit("usage: layout.py PAGES_DIR [--example minisoc|spectrum-soc] [--report]")
    tally = Tally()
    with sync_playwright() as pw:
        for k, viewport in enumerate(VIEWPORTS):
            run = Run(pw, args[0], viewport)
            if k == 0 and not report:
                first = run.open(RUNS[example][0])
                order = sorted(keys(first), key=lambda k: "core" not in k)
                first.close()
                prove_checks(run, tally, RUNS[example][0], order)
            for name in RUNS[example]:
                try:
                    survey(run, tally, name, viewport, do_clicks=(k == 0 and name == RUNS[example][0] and not report))
                except Exception as e:  # a Playwright timeout or a page that did not load
                    tally.fail(f"{name} {viewport}: {type(e).__name__}: {e}")
            run.close()
            for e in run.errors:
                tally.fail(e)
    for key, p in sorted(tally.pages.items()):
        v = ", ".join(f"{c} {p['viewer'].get(c, 0)}" for c in VIEWER)
        a = ", ".join(f"{c} {p['authored'].get(c, 0)}" for c in AUTHORED)
        print(f"{example} {key}\n  viewer-created: {v}; values only in the inspector: {p['hidden']}; values on a leader: {p['leaders']}\n  authored: {a}")
    for (key, cat), sample in sorted(tally.samples.items()):
        print(f"  e.g. {key} {cat}: {sample}")
    if tally.failures and not report:
        for f in tally.failures[:40]:
            print(f"FAIL {f}")
        print(f"{len(tally.failures)} failure(s)")
        sys.exit(1)
    print("all layout checks passed" if not report else "report only")


if __name__ == "__main__":
    main()
