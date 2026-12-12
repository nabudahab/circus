// The canvas stage: shows a drawing fitted to the available width and height,
// with zoom (buttons, ctrl+wheel, +/-/0/1 keys) and drag to pan. "1:1" shows
// the drawing at its own size, where value text is 11 screen pixels.

import { html, reducedMotion } from './util.js';

const ZOOM_MIN = 0.3, ZOOM_MAX = 4, STEP = 1.2;

export class Stage {
  constructor(host) {
    this.host = host;
    this.mode = 'fit';
    this.scale = 1;
    this.svg = null;
    this.size = { w: 1, h: 1 };
    this.scroller = html('div', { class: 'stage', tabindex: '0', role: 'group', 'aria-label': 'Diagram' });
    this.readout = html('span', { class: 'stage-readout', text: '100%' });
    this.outBtn = html('button', { type: 'button', class: 'icon', title: 'Zoom out (-)', 'aria-label': 'Zoom out', text: '−', onclick: () => this.zoomBy(1 / STEP) });
    this.inBtn = html('button', { type: 'button', class: 'icon', title: 'Zoom in (+)', 'aria-label': 'Zoom in', text: '+', onclick: () => this.zoomBy(STEP) });
    this.fitBtn = html('button', { type: 'button', title: 'Fit the page to the window (0)', 'aria-pressed': 'true', text: 'Fit', onclick: () => this.setMode('fit') });
    this.readBtn = html('button', { type: 'button', title: 'Actual size: values at full size (1)', 'aria-pressed': 'false', text: '1:1', onclick: () => this.setMode(1) });
    this.controls = html('div', { class: 'stage-controls', role: 'group', 'aria-label': 'Zoom' }, [this.outBtn, this.readout, this.inBtn, this.fitBtn, this.readBtn]);
    host.appendChild(this.scroller);

    this.scroller.addEventListener('keydown', (e) => {
      if (e.target !== this.scroller || e.ctrlKey || e.metaKey || e.altKey) return;
      if (e.key === '+' || e.key === '=') { this.zoomBy(STEP); e.preventDefault(); }
      else if (e.key === '-') { this.zoomBy(1 / STEP); e.preventDefault(); }
      else if (e.key === '0') { this.setMode('fit'); e.preventDefault(); }
      else if (e.key === '1') { this.setMode(1); e.preventDefault(); }
    });
    this.scroller.addEventListener('wheel', (e) => {
      if (!e.ctrlKey && !e.metaKey) return;
      e.preventDefault();
      this.zoomBy(e.deltaY < 0 ? 1.1 : 1 / 1.1);
    }, { passive: false });
    this.installDrag();
    if (window.ResizeObserver) new ResizeObserver(() => this.apply()).observe(this.scroller);
    window.addEventListener('resize', () => this.apply());
  }

  show(svgEl, w, h) {
    this.svg = svgEl;
    this.size = { w: Math.max(1, w), h: Math.max(1, h) };
    // The drawing grows its extent once its overlays are placed.
    svgEl.addEventListener('extent', (e) => {
      if (this.svg !== svgEl) return;
      this.size = { w: Math.max(1, e.detail.w), h: Math.max(1, e.detail.h) };
      this.apply();
    });
    this.scroller.replaceChildren(svgEl);
    this.apply();
    this.scroller.scrollLeft = 0;
    this.scroller.scrollTop = 0;
  }

  fitted() {
    const aw = this.scroller.clientWidth - 24, ah = this.scroller.clientHeight - 24;
    let s = aw / this.size.w;
    if (ah > 80) s = Math.min(s, ah / this.size.h);
    // Fit always shows the whole drawing, however small a large draft gets.
    return Math.max(0.02, Math.min(1.6, s));
  }

  apply() {
    if (!this.svg || !this.scroller.clientWidth) return;
    this.scale = this.mode === 'fit' ? this.fitted() : this.mode;
    this.svg.style.width = (this.size.w * this.scale).toFixed(1) + 'px';
    this.svg.style.height = (this.size.h * this.scale).toFixed(1) + 'px';
    // One screen pixel in page units: strokes never get thinner than that.
    this.svg.style.setProperty('--px', (1 / this.scale).toFixed(3) + 'px');
    this.scroller.classList.toggle('is-pannable', this.size.w * this.scale > this.scroller.clientWidth + 1 || this.size.h * this.scale > this.scroller.clientHeight + 1);
    this.readout.textContent = Math.round(this.scale * 100) + '%';
    this.fitBtn.setAttribute('aria-pressed', String(this.mode === 'fit'));
    this.readBtn.setAttribute('aria-pressed', String(this.mode === 1));
    this.outBtn.disabled = this.scale <= ZOOM_MIN + 0.001;
    this.inBtn.disabled = this.scale >= ZOOM_MAX - 0.001;
  }

  // Page point <-> client point through the drawing's screen matrix, which
  // carries the viewBox origin and the scale.
  toClient(x, y) {
    const m = this.svg.getScreenCTM();
    return m ? [m.a * x + m.c * y + m.e, m.b * x + m.d * y + m.f] : null;
  }

  toPage(cx, cy) {
    const m = this.svg.getScreenCTM();
    if (!m) return null;
    const i = m.inverse();
    return [i.a * cx + i.c * cy + i.e, i.b * cx + i.d * cy + i.f];
  }

  // The client point at the middle of the visible stage.
  middle() {
    const sc = this.scroller, r = sc.getBoundingClientRect();
    return [r.left + sc.clientLeft + sc.clientWidth / 2, r.top + sc.clientTop + sc.clientHeight / 2];
  }

  setMode(next) {
    const sc = this.scroller;
    const mid = this.svg ? this.middle() : null;
    const keep = mid ? this.toPage(mid[0], mid[1]) : null;
    this.mode = next === 'fit' ? 'fit' : Math.max(ZOOM_MIN, Math.min(ZOOM_MAX, next));
    this.apply();
    if (this.mode === 'fit' || !keep) { sc.scrollLeft = 0; sc.scrollTop = 0; return; }
    // Keep the page point that was in the middle in the middle.
    const now = this.toClient(keep[0], keep[1]);
    if (now) { sc.scrollLeft += now[0] - mid[0]; sc.scrollTop += now[1] - mid[1]; }
  }

  zoomBy(f) { this.setMode(Math.round(this.scale * f * 100) / 100); }

  // Scroll a point of the drawing (page units) into view when it is off screen.
  reveal(x, y) {
    if (!this.svg) return;
    const sc = this.scroller, r = sc.getBoundingClientRect();
    const p = this.toClient(x, y);
    if (!p) return;
    const left = r.left + sc.clientLeft, top = r.top + sc.clientTop;
    if (p[0] >= left && p[0] <= left + sc.clientWidth && p[1] >= top && p[1] <= top + sc.clientHeight) return;
    const mid = this.middle();
    sc.scrollTo({ left: Math.max(0, sc.scrollLeft + p[0] - mid[0]), top: Math.max(0, sc.scrollTop + p[1] - mid[1]), behavior: reducedMotion() ? 'auto' : 'smooth' });
  }

  installDrag() {
    const sc = this.scroller;
    let drag = null;
    sc.addEventListener('pointerdown', (e) => {
      if (e.button !== 0 || e.pointerType !== 'mouse' || !sc.classList.contains('is-pannable')) return;
      drag = { x: e.clientX, y: e.clientY, left: sc.scrollLeft, top: sc.scrollTop, moved: false, id: e.pointerId };
    });
    sc.addEventListener('pointermove', (e) => {
      if (!drag) return;
      if (!(e.buttons & 1)) { drag = null; return; }
      const dx = e.clientX - drag.x, dy = e.clientY - drag.y;
      if (!drag.moved && Math.abs(dx) + Math.abs(dy) < 5) return;
      if (!drag.moved) { drag.moved = true; sc.classList.add('is-dragging'); try { sc.setPointerCapture(drag.id); } catch (err) { /* released */ } }
      sc.scrollLeft = drag.left - dx;
      sc.scrollTop = drag.top - dy;
    });
    const end = () => {
      if (drag && drag.moved) {
        sc.classList.remove('is-dragging');
        // A drag is not a click on the element under the pointer.
        const swallow = (ev) => { ev.stopPropagation(); ev.preventDefault(); };
        sc.addEventListener('click', swallow, { capture: true, once: true });
        setTimeout(() => sc.removeEventListener('click', swallow, { capture: true }), 0);
      }
      drag = null;
    };
    sc.addEventListener('pointerup', end);
    sc.addEventListener('pointercancel', end);
  }
}
