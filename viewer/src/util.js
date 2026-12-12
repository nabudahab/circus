// Small DOM and value helpers shared by every viewer module.

const SVG_NS = 'http://www.w3.org/2000/svg';

// An SVG element with attributes; `text` sets its text content.
export function svg(tag, attrs, parent) {
  const el = document.createElementNS(SVG_NS, tag);
  for (const [k, v] of Object.entries(attrs || {})) {
    if (v === null || v === undefined) continue;
    if (k === 'text') el.textContent = v;
    else el.setAttribute(k, v);
  }
  if (parent) parent.appendChild(el);
  return el;
}

// An HTML element. `props` holds attributes, plus `text`, `class` and `on*` handlers.
export function html(tag, props, children) {
  const el = document.createElement(tag);
  for (const [k, v] of Object.entries(props || {})) {
    if (v === null || v === undefined || v === false) continue;
    if (k === 'text') el.textContent = v;
    else if (k.startsWith('on') && typeof v === 'function') el.addEventListener(k.slice(2), v);
    else el.setAttribute(k, v === true ? '' : v);
  }
  append(el, children);
  return el;
}

function append(el, kid) {
  if (kid === null || kid === undefined || kid === false) return;
  if (Array.isArray(kid)) { kid.forEach((k) => append(el, k)); return; }
  el.appendChild(typeof kid === 'string' || typeof kid === 'number' ? document.createTextNode(String(kid)) : kid);
}

export function clear(el) { el.replaceChildren(); return el; }

export function reducedMotion() {
  return !!(window.matchMedia && window.matchMedia('(prefers-reduced-motion: reduce)').matches);
}

export function recall(key) {
  try { return window.localStorage.getItem(key); } catch (e) { return null; }
}
export function remember(key, value) {
  try { window.localStorage.setItem(key, value); } catch (e) { /* storage is optional */ }
}

// Value classes: what kind of value an engine value string is. The engine
// writes known values as hex (`0x1f`), all-x and all-z as `x` and `z`, and a
// mix as binary with x or z digits (`0b01xz`). x wins over z.
export function valueClass(value) {
  if (value === undefined || value === null || value === 'no-data') return 'nd';
  const v = String(value).toLowerCase();
  if (v === 'x') return 'x';
  if (v === 'z') return 'z';
  if (v.startsWith('0x')) return 'ok';
  const bits = v.startsWith('0b') ? v.slice(2) : /^[01xz]+$/.test(v) ? v : '';
  if (bits.includes('x')) return 'x';
  if (bits.includes('z')) return 'z';
  return 'ok';
}

// Text shown for a value: one-bit values as 0/1, the rest as given.
export function formatValue(value, width) {
  if (value === undefined || value === null || value === 'no-data') return 'no data';
  const v = String(value);
  if (width === 1 && /^0x[01]$/i.test(v)) return v.slice(2);
  return v;
}

// A time with the waveform's timescale unit ("1ns" -> "ns", "10ps" -> x10 ps).
export function formatTime(t, timescale) {
  if (t === null || t === undefined) return '—';
  const m = /^\s*(\d+)\s*([a-z]+)\s*$/i.exec(timescale || '');
  if (!m) return String(t);
  const n = Number(t) * Number(m[1]);
  return n.toLocaleString('en-US') + ' ' + m[2];
}

// A bit range as the engine's notes write it: [3, 0] -> "[3:0]", [2, 2] -> "[2]".
export function bitsText([msb, lsb]) { return msb === lsb ? `[${msb}]` : `[${msb}:${lsb}]`; }

// When a step's sources and guards were sampled: its inputs' time, else just
// before the edge that loaded the register, or that is the only candidate for
// it; for other steps the step's own time.
export function sampleTime(step) {
  if (step.inputs && step.inputs.length) return step.inputs[0].time;
  const edges = step.load ? [step.load] : step.load_candidates || [];
  const at = edges.length === 1 ? edges[0].edge_time : undefined;
  return at === undefined ? step.time : Math.max(0, at - 1);
}

// Stable sort by a key function; ties keep input order.
export function sortBy(list, key) {
  return list.map((v, i) => [key(v), i, v]).sort((a, b) => (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : a[1] - b[1])).map((e) => e[2]);
}

// A design path without its top instance (`soc.u_core.pc_q` -> `u_core.pc_q`).
export function localPath(path, top) {
  return top && path.startsWith(top + '.') ? path.slice(top.length + 1) : path;
}

// Provenance of one shown value, as lines of text. `p` is
//   { path, time, timescale, value, rec }      a sample: rec is the engine's value record
//   { evaluated: 'what', time, timescale }     a value the tracer computed
// A record names the waveform variable, its declared bit range and why a value
// is missing. A width that differs from the design is said, never hidden.
export function provenanceLines(p) {
  const at = formatTime(p.time, p.timescale);
  if (p.evaluated) return [p.evaluated, `Evaluated by the tracer at ${at}; not a recorded signal.`];
  const r = p.rec;
  const lines = [p.path];
  if (!r) { lines.push(`Not recorded: no waveform record for this path at ${at}.`); return lines; }
  const wf = r.waveform ? r.waveform + (r.range || '') : null;
  if (r.value === 'no-data' || r.missing) {
    lines.push(`Not recorded at ${at}` + (wf ? `: tried ${wf}` : '') + '.');
    if (r.missing) lines.push(r.missing.replace(/^no data: /, ''));
    return lines;
  }
  lines.push(`${wf || 'waveform variable not named'} at ${at}`);
  if (!r.range && r.recorded_width) lines.push(`${r.recorded_width} bit${r.recorded_width > 1 ? 's' : ''}; the waveform states no bit range.`);
  const m = widthMismatch(r);
  if (m) lines.push(m);
  if (p.value !== undefined && p.value !== null && r.value !== p.value) lines.push(`The waveform records ${r.value}; this value is ${p.value}.`);
  return lines;
}

// Text when the waveform's width of a signal differs from the design's, or ''.
export function widthMismatch(r) {
  if (!r || !r.recorded_width || !r.width || r.recorded_width === r.width) return '';
  return `Width mismatch: the waveform records ${r.recorded_width} bits${r.range ? ' ' + r.range : ''}, the design declares ${r.width}. The recorded bits are shown as they are, not padded or cut.`;
}

// A value chip that shows its provenance on focus, click and hover. `prov` is
// the argument of provenanceLines.
export function valueChip(value, width, prov, extra) {
  const cls = valueClass(value);
  const mismatch = prov && prov.rec && widthMismatch(prov.rec);
  const lines = prov ? provenanceLines({ ...prov, value }) : [];
  return html('button', {
    type: 'button', class: `val v-${cls}${mismatch ? ' mismatch' : ''}${prov && prov.evaluated ? ' evaluated' : ''}${extra ? ' ' + extra : ''}`,
    'data-prov': lines.join('\n') || null,
    'aria-label': `${formatValue(value, width)}${lines.length ? '. ' + lines.join('. ') : ''}`,
    text: formatValue(value, width) + (mismatch ? ' ⚠ width' : ''),
  });
}

// One shared popover shows the provenance of the focused or clicked chip.
// It always shows its anchor's current text: refreshProvenance() follows the
// anchor when a new frame rewrites it, and closes it when the anchor is gone.
let pop = null, anchor = null;
export function refreshProvenance() {
  if (!anchor) return;
  if (anchor.isConnected && anchor.dataset.prov && anchor.getClientRects().length) showProvenance(anchor);
  else hideProvenance();
}
function hideProvenance() {
  if (anchor) anchor.removeAttribute('aria-describedby');
  anchor = null;
  pop.hidden = true;
}
function showProvenance(el) {
  if (!el.dataset.prov) { hideProvenance(); return; }
  if (anchor && anchor !== el) anchor.removeAttribute('aria-describedby');
  anchor = el;
  pop.textContent = el.dataset.prov;
  pop.hidden = false;
  const r = el.getBoundingClientRect();
  const w = Math.min(420, window.innerWidth - 16);
  pop.style.maxWidth = w + 'px';
  const left = Math.max(8, Math.min(r.left, window.innerWidth - w - 8));
  pop.style.left = left + 'px';
  const below = r.bottom + 6;
  pop.style.top = below + 'px';
  const h = pop.getBoundingClientRect().height;
  if (below + h > window.innerHeight - 8) pop.style.top = Math.max(8, r.top - h - 6) + 'px';
  el.setAttribute('aria-describedby', 'prov-pop');
}
export function installProvenance(root) {
  pop = html('div', { class: 'prov-pop', role: 'tooltip', id: 'prov-pop', hidden: true });
  document.body.appendChild(pop);
  const show = showProvenance, hide = hideProvenance;
  root.addEventListener('focusin', (e) => { const el = e.target.closest && e.target.closest('[data-prov]'); if (el) show(el); else hide(); });
  root.addEventListener('focusout', (e) => { if (!e.relatedTarget || !e.relatedTarget.closest || !e.relatedTarget.closest('[data-prov]')) hide(); });
  root.addEventListener('mouseover', (e) => { const el = e.target.closest && e.target.closest('[data-prov]'); if (el) show(el); });
  root.addEventListener('mouseout', (e) => { const el = e.target.closest && e.target.closest('[data-prov]'); if (el && el !== document.activeElement) hide(); });
  root.addEventListener('click', (e) => { const el = e.target.closest && e.target.closest('[data-prov]'); if (el) { show(el); if (el.tagName === 'BUTTON' && el.classList.contains('val')) e.stopPropagation(); } });
  document.addEventListener('keydown', (e) => { if (e.key === 'Escape' && !pop.hidden) { hide(); } });
}
