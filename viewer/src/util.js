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

// Value classes: what kind of value a waveform string is.
export function valueClass(value) {
  if (value === undefined || value === null || value === 'no-data') return 'nd';
  const v = String(value).toLowerCase();
  if (v === 'x' || (/^[01xz]+$/.test(v) && v.includes('x') && !v.startsWith('0x'))) return 'x';
  if (v === 'z' || (/^[01z]+$/.test(v) && v.includes('z'))) return 'z';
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

// Stable sort by a key function; ties keep input order.
export function sortBy(list, key) {
  return list.map((v, i) => [key(v), i, v]).sort((a, b) => (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : a[1] - b[1])).map((e) => e[2]);
}
