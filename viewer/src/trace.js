// The trace panel: the current trace step, the trail of steps that led to it,
// and one "step back" button per input.

import { html, clear, valueClass, formatValue, formatTime } from './util.js';

const ELEMENT_TEXT = {
  comb: 'Combinational logic',
  register: 'Register',
  input: 'Top-level input',
  port: 'Port connection',
  constant: 'Constant',
  unknown: 'Unknown driver',
};

export function valueChip(value, width, extra) {
  const cls = valueClass(value);
  return html('span', { class: `val v-${cls}${extra ? ' ' + extra : ''}`, text: formatValue(value, width) });
}

export class TracePanel {
  // opts: { design, onStepBack(input), onJump(index), onOpenPage(view), onClear() }
  constructor(host, opts) {
    this.host = host;
    this.opts = opts;
    this.renderEmpty();
  }

  renderEmpty(note) {
    clear(this.host);
    this.host.appendChild(html('p', { class: 'empty', text: note || 'Click a value on the diagram to trace where it came from.' }));
  }

  // A module block: where it leads, no value of its own.
  renderInstance(child, views) {
    clear(this.host);
    this.host.appendChild(html('div', { class: 'tr-head' }, [
      html('span', { class: 'kind', text: 'Instance' }),
      html('h3', { class: 'mono', text: child.path }),
      html('p', { class: 'muted', text: `Module ${child.module}` }),
    ]));
    if (!views.length) {
      this.host.appendChild(html('p', { class: 'muted', text: `No diagram describes module ${child.module}. A trace into it continues in its RTL source.` }));
      return;
    }
    this.host.appendChild(html('div', { class: 'tr-actions' }, views.map((v) => html('button', {
      type: 'button', class: 'primary', onclick: () => this.opts.onOpenPage(v),
      text: `Open ${v.page.page} (${v.page.level})`,
    }))));
  }

  // trail: [{ step, wave }]; the last entry is the current step. wave is the
  // waveform record of the step's own signal ({ waveform, width }) or null.
  render(trail, timescale) {
    clear(this.host);
    if (!trail.length) { this.renderEmpty(); return; }
    const cur = trail[trail.length - 1];
    const s = cur.step;
    const width = cur.wave ? cur.wave.width : this.opts.design.isKnown(s.path) ? this.opts.design.widthOf(this.opts.design.splitPath(s.path).module, this.opts.design.splitPath(s.path).name) : null;
    const reset = s.load && s.load.reset;

    if (trail.length > 1) {
      this.host.appendChild(html('ol', { class: 'trail', 'aria-label': 'Trace so far' }, trail.map((t, i) => html('li', { class: i === trail.length - 1 ? 'cur' : '' }, [
        html('button', { type: 'button', class: 'link', onclick: () => this.opts.onJump(i), disabled: i === trail.length - 1, title: `${t.step.path} at ${t.step.time}` }, [
          html('span', { class: 'mono', text: t.step.path.split('.').slice(-1)[0] }), ' ', valueChip(t.step.value, t.wave && t.wave.width),
        ]),
      ]))));
    }

    const head = html('div', { class: 'tr-head' + (reset ? ' is-reset' : '') }, [
      html('div', { class: 'kind-row' }, [
        html('span', { class: 'kind el-' + s.element, text: ELEMENT_TEXT[s.element] || s.element }),
        reset ? html('span', { class: 'chip reset', text: 'reset branch' }) : null,
        html('button', { type: 'button', class: 'link small', onclick: () => this.opts.onClear(), text: 'Clear trace' }),
      ]),
      html('h3', { class: 'mono path' }, [s.path, ' ', valueChip(s.value, width, 'big')]),
      html('p', { class: 'prov' }, cur.wave && cur.wave.waveform
        ? ['From ', html('code', { text: `${cur.wave.waveform}${width > 1 ? `[${width - 1}:0]` : ''}` }), ` at ${formatTime(s.time, timescale)}`]
        : [`At ${formatTime(s.time, timescale)}. `, html('strong', { text: 'Not recorded in the waveform.' })]),
      s.source ? html('p', { class: 'muted small' }, ['Source ', html('code', { text: `${s.source.file}:${s.source.line}` }), s.assignment ? ` · assignment ${s.assignment}` : '']) : null,
    ]);
    this.host.appendChild(head);

    if (s.branch && s.branch.length) {
      this.host.appendChild(html('h4', { text: 'Branch taken' }));
      this.host.appendChild(html('ul', { class: 'guards' }, s.branch.map((b) => html('li', { class: b.taken ? 'taken' : 'not-taken' }, [
        html('span', { class: 'mark', text: b.taken ? '✓' : '✗' }), ' ',
        html('code', { text: b.expr }), ' = ', valueChip(b.value), b.taken ? '' : html('span', { class: 'muted', text: ' (else side)' }),
      ]))));
    }

    if (s.load) {
      this.host.appendChild(html('h4', { text: 'Load' }));
      this.host.appendChild(html('dl', { class: 'facts' }, [
        html('dt', { text: 'Clock edge' }), html('dd', { text: formatTime(s.load.edge_time, timescale) }),
        s.load.enable !== undefined && s.load.enable !== null ? [html('dt', { text: 'Enable' }), html('dd', {}, valueChip(s.load.enable, 1))] : null,
        html('dt', { text: 'Branch' }), html('dd', { class: reset ? 'reset-text' : '', text: reset ? 'reset applied' : 'load branch applied' }),
      ]));
    }
    if (s.held) {
      const h = s.held;
      this.host.appendChild(html('div', { class: 'held-box' }, [
        html('h4', { text: 'Held' }),
        html('p', { class: 'small' }, [`At the clock edge ${formatTime(h.edge_time, timescale)} no assignment applied, so the register kept its value. Its conditions there:`]),
        html('ul', { class: 'guards' }, h.branch.map((b) => {
          // A guard that is x or has no data is neither true nor false.
          const state = b.taken ? 'taken' : /^0x[0-9a-f]+$/i.test(b.value) ? 'not-taken' : 'unknown';
          return html('li', { class: state }, [
            html('span', { class: 'mark', text: { taken: '✓', 'not-taken': '✗', unknown: '?' }[state], title: state === 'unknown' ? 'unknown' : null }), ' ', html('code', { text: b.expr }), ' = ', valueChip(b.value),
          ]);
        })),
        h.inputs.length ? this.stepBackList(h.inputs, s.time, timescale) : null,
      ]));
    }
    if (s.reset) {
      const r = s.reset;
      this.host.appendChild(html('div', { class: 'reset-box' + (reset ? ' on' : '') }, [
        html('h4', { text: 'Reset' }),
        html('dl', { class: 'facts' }, [
          html('dt', { text: 'Signal' }), html('dd', {}, [html('code', { text: r.signal }), ' = ', valueChip(r.value, 1)]),
          html('dt', { text: 'Active' }), html('dd', { text: `${r.active}, ${r.kind}` }),
          html('dt', { text: 'Reset value' }), html('dd', {}, html('code', { text: r.reset_value })),
        ]),
      ]));
    }

    const inputs = s.inputs || [];
    this.host.appendChild(html('h4', { text: s.element === 'port' ? 'Other side' : 'Inputs' }));
    if (!inputs.length) {
      const why = s.element === 'input' ? 'Driven by the testbench. The trace ends here.'
        : s.element === 'constant' ? 'A constant. The trace ends here.'
        : 'No inputs to step back through.';
      this.host.appendChild(html('p', { class: 'muted', text: why }));
    } else {
      this.host.appendChild(this.stepBackList(inputs, s.time, timescale));
    }
    if (s.notes && s.notes.length) {
      this.host.appendChild(html('ul', { class: 'notes' }, s.notes.map((n) => html('li', { text: n }))));
    }
    const back = this.host.querySelector('.step-back');
    if (back && this.focusFirst) back.focus({ preventScroll: true });
  }

  // One "step back" button per input.
  stepBackList(inputs, time, timescale) {
    return html('ul', { class: 'inputs' }, inputs.map((inp) => html('li', {}, [
      html('button', {
        type: 'button', class: 'step-back', title: `Step back to ${inp.path} at ${inp.time}`,
        onclick: () => this.opts.onStepBack(inp),
      }, [
        html('span', { class: 'arrow', 'aria-hidden': 'true', text: '←' }),
        html('span', { class: 'mono', text: inp.path }),
        valueChip(inp.value),
        inp.time !== time ? html('span', { class: 'muted small', text: `@ ${formatTime(inp.time, timescale)}` }) : null,
      ]),
    ])));
  }
}
