// The canvas stage: shows a drawing fitted to the available width and height,
// with zoom (buttons, ctrl+wheel, +/-/0 keys) and drag to pan.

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
    this.controls = html('div', { class: 'stage-controls', role: 'group', 'aria-label': 'Zoom' }, [this.outBtn, this.readout, this.inBtn, this.fitBtn]);
    host.appendChild(this.scroller);

    this.scroller.addEventListener('keydown', (e) => {
      if (e.target !== this.scroller || e.ctrlKey || e.metaKey || e.altKey) return;
      if (e.key === '+' || e.key === '=') { this.zoomBy(STEP); e.preventDefault(); }
      else if (e.key === '-') { this.zoomBy(1 / STEP); e.preventDefault(); }
      else if (e.key === '0') { this.setMode('fit'); e.preventDefault(); }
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
    this.scroller.replaceChildren(svgEl);
    this.apply();
    this.scroller.scrollLeft = 0;
    this.scroller.scrollTop = 0;
  }

  fitted() {
    const aw = this.scroller.clientWidth - 24, ah = this.scroller.clientHeight - 24;
    let s = aw / this.size.w;
    if (ah > 80) s = Math.min(s, ah / this.size.h);
    return Math.max(0.25, Math.min(1.6, s));
  }

  apply() {
    if (!this.svg || !this.scroller.clientWidth) return;
    this.scale = this.mode === 'fit' ? this.fitted() : this.mode;
    this.svg.style.width = (this.size.w * this.scale).toFixed(1) + 'px';
    this.svg.style.height = (this.size.h * this.scale).toFixed(1) + 'px';
    this.scroller.classList.toggle('is-pannable', this.size.w * this.scale > this.scroller.clientWidth + 1 || this.size.h * this.scale > this.scroller.clientHeight + 1);
    this.readout.textContent = Math.round(this.scale * 100) + '%';
    this.fitBtn.setAttribute('aria-pressed', String(this.mode === 'fit'));
    this.outBtn.disabled = this.scale <= ZOOM_MIN + 0.001;
    this.inBtn.disabled = this.scale >= ZOOM_MAX - 0.001;
  }

  setMode(next) {
    const sc = this.scroller;
    const cx = (sc.scrollLeft + sc.clientWidth / 2) / (this.size.w * this.scale);
    const cy = (sc.scrollTop + sc.clientHeight / 2) / (this.size.h * this.scale);
    this.mode = next === 'fit' ? 'fit' : Math.max(ZOOM_MIN, Math.min(ZOOM_MAX, next));
    this.apply();
    if (this.mode === 'fit') { sc.scrollLeft = 0; sc.scrollTop = 0; return; }
    sc.scrollLeft = cx * this.size.w * this.scale - sc.clientWidth / 2;
    sc.scrollTop = cy * this.size.h * this.scale - sc.clientHeight / 2;
  }

  zoomBy(f) { this.setMode(Math.round(this.scale * f * 100) / 100); }

  // Scroll a point of the drawing (page units) into view when it is off screen.
  reveal(x, y) {
    const sc = this.scroller, px = x * this.scale, py = y * this.scale;
    if (px >= sc.scrollLeft && px <= sc.scrollLeft + sc.clientWidth && py >= sc.scrollTop && py <= sc.scrollTop + sc.clientHeight) return;
    sc.scrollTo({ left: Math.max(0, px - sc.clientWidth / 2), top: Math.max(0, py - sc.clientHeight / 2), behavior: reducedMotion() ? 'auto' : 'smooth' });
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
