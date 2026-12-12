// The trace panel: a selection card (an instance or a bundle's members), a
// header with the step count and history controls, the history of steps, the
// selected step with its inputs, and controls to inspect its signal at
// another time.

import { html, clear, bitsText, formatTime, localPath, sampleTime, valueChip } from './util.js';


const ELEMENT_TEXT = {
  comb: 'Combinational logic',
  register: 'Register',
  input: 'Top-level input',
  port: 'Port connection',
  constant: 'Constant',
  unknown: 'Unknown driver',
};

const KIND_MARK = { start: '●', follow: '←', time: '⟲' };
const KIND_TEXT = { start: 'start', follow: 'followed an input', time: 'same signal, another time' };

// The factor of a timescale ("10ps" -> 10) and its unit.
function unitOf(timescale) {
  const m = /^\s*(\d+)\s*([a-z]+)\s*$/i.exec(timescale || '');
  return m ? { factor: Number(m[1]), unit: m[2] } : { factor: 1, unit: 'ticks' };
}

export class TracePanel {
  // opts: { design, onStepBack(input), onJump(i), onBack(), onForward(), onOpenPage(view),
  //         onClear(), onInspect(how, ticks), onTrace(path, time), onCloseCard() }
  constructor(host, opts) {
    this.host = host;
    this.opts = opts;
    this.cardHost = html('div', { class: 'tr-card-host' });
    this.body = html('div', { class: 'tr-body' });
    host.append(this.cardHost, this.body);
    this.renderEmpty();
  }

  renderEmpty(note) {
    clear(this.body);
    this.body.appendChild(html('p', { class: 'empty', text: note || 'Click a value on the diagram to trace where it came from.' }));
  }

  // A note that leaves an active trace in place.
  renderNote(note) {
    if (this.body.querySelector('.tr-head')) {
      const old = this.body.querySelector('.tr-note');
      if (old) old.remove();
      this.body.prepend(html('p', { class: 'tr-note muted small', text: note }));
    } else this.renderEmpty(note);
  }

  /* ---------- the selection card ---------- */

  setCard(card) {
    clear(this.cardHost);
    if (!card) return;
    const close = html('button', { type: 'button', class: 'icon card-close', 'aria-label': 'Close', title: 'Close', text: '✕', onclick: () => this.opts.onCloseCard() });
    const box = html('section', { class: 'tr-card', 'aria-label': card.kind === 'instance' ? 'Selected instance' : 'Members' });
    if (card.kind === 'instance') {
      const { child, views } = card;
      box.append(html('div', { class: 'card-head' }, [html('span', { class: 'kind', text: 'Instance' }), close]),
        html('h3', { class: 'mono', text: child.path }),
        html('p', { class: 'muted', text: `Module ${child.module}` }));
      if (!views.length) box.appendChild(html('p', { class: 'muted', text: `No diagram describes module ${child.module}. A trace into it continues in its RTL source.` }));
      else box.appendChild(html('div', { class: 'tr-actions' }, views.map((v) => html('button', {
        type: 'button', class: 'primary', onclick: () => this.opts.onOpenPage(v), text: `Open ${v.page.page} (${v.page.level})`,
      }))));
    } else {
      const g = card.group;
      box.append(html('div', { class: 'card-head' }, [html('span', { class: 'kind', text: `${g.title} · ${g.members.length} signals` }), close]),
        html('p', { class: 'muted small', text: `Values at ${formatTime(g.time, card.timescale)}.` }));
      for (const msg of g.broken || []) box.appendChild(html('p', { class: 'broken small', text: `Not connected in the RTL: ${msg}` }));
      const section = (side, title) => {
        const ms = g.members.filter((m) => m.side === side);
        if (!ms.length) return;
        if (title) box.appendChild(html('h4', { text: title }));
        box.appendChild(html('ul', { class: 'members' }, ms.map((m) => html('li', { class: m.connected === false ? 'unpaired' : '' }, [
          html('div', { class: 'mem-row' }, [
            html('span', { class: 'mono mem-name', text: localPath(m.path, card.top) }),
            html('button', { type: 'button', class: 'mem-trace', text: 'Trace', title: `Trace ${m.path} at ${g.time}`, onclick: () => this.opts.onTrace(m.path, g.time) }),
          ]),
          html('div', { class: 'mem-val' }, [
            valueChip(m.rec ? m.rec.value : 'no-data', m.rec && (m.rec.recorded_width || m.rec.width), m.prov),
            m.connected === true ? html('span', { class: 'muted small', text: `${side === 'from' ? '→' : '←'} ${localPath(m.partner, card.top)}` }) : null,
            m.connected === false ? html('span', { class: 'broken small', text: side === 'from' ? 'drives no member of the other end in the RTL' : 'driven by no member of the other end in the RTL' }) : null,
          ]),
        ]))));
      };
      section('member', null);
      section('from', 'Source side');
      section('to', 'Destination side');
    }
    this.cardHost.appendChild(box);
  }

  /* ---------- the trace ---------- */

  // history: [{ kind, step, wave }]; at: the selected entry. ctx: { timescale,
  // top, clock, canChange, prov(path, time) }.
  render(history, at, ctx) {
    clear(this.body);
    if (!history.length || at < 0) { this.renderEmpty(); return; }
    this.ctx = ctx;
    const cur = history[at];
    const s = cur.step;
    const ts = ctx.timescale;
    const reset = s.load && s.load.reset;
    const width = cur.wave ? (cur.wave.recorded_width || cur.wave.width) : null;

    // A header that stays put: where in the history this is, and the controls.
    this.body.appendChild(html('div', { class: 'tr-bar' }, [
      html('span', { class: 'tr-count', text: `Step ${at + 1} of ${history.length}` }),
      html('button', { type: 'button', class: 'icon', id: 'trace-back', 'aria-label': 'Back in the trace history', title: 'Back in the trace history', text: '◀', disabled: at === 0, onclick: () => this.opts.onBack() }),
      html('button', { type: 'button', class: 'icon', id: 'trace-forward', 'aria-label': 'Forward in the trace history', title: 'Forward in the trace history', text: '▶', disabled: at === history.length - 1, onclick: () => this.opts.onForward() }),
      html('button', { type: 'button', class: 'link small tr-clear', onclick: () => this.opts.onClear(), text: 'Clear trace' }),
    ]));

    if (history.length > 1) {
      const list = html('ol', { class: 'history', 'aria-label': 'Trace history' }, history.map((t, i) => html('li', { class: (i === at ? 'cur ' : '') + (i > at ? 'later ' : '') + 'k-' + (t.kind || 'follow') }, [
        html('button', {
          type: 'button', class: 'hist-go', onclick: () => this.opts.onJump(i), 'aria-current': i === at ? 'step' : null,
          title: `${KIND_TEXT[t.kind] || ''}: ${t.step.path} at ${formatTime(t.step.time, ts)}`,
        }, [
          html('span', { class: 'hist-mark', 'aria-hidden': 'true', text: KIND_MARK[t.kind] || '←' }),
          html('span', { class: 'mono hist-path', text: localPath(t.step.path, ctx.top) }),
          html('span', { class: 'hist-time', text: formatTime(t.step.time, ts) }),
        ]),
        valueChip(t.step.value, t.wave && (t.wave.recorded_width || t.wave.width), ctx.prov(t.step.path, t.step.time)),
      ])));
      this.body.appendChild(list);
      requestAnimationFrame(() => {
        const li = list.querySelector('li.cur');
        if (li) list.scrollTop = Math.max(0, li.offsetTop - list.offsetTop - list.clientHeight / 2 + li.offsetHeight / 2);
      });
    }

    const recorded = cur.wave && cur.wave.waveform && cur.wave.value !== 'no-data' && !cur.wave.missing;
    const head = html('div', { class: 'tr-head' + (reset ? ' is-reset' : '') }, [
      html('div', { class: 'kind-row' }, [
        html('span', { class: 'kind el-' + s.element, text: ELEMENT_TEXT[s.element] || s.element }),
        reset ? html('span', { class: 'chip reset', text: 'reset branch' }) : null,
      ]),
      html('h3', { class: 'mono path', text: s.path }),
      html('div', { class: 'val-line' }, [valueChip(s.value, width, ctx.prov(s.path, s.time), 'big'), html('span', { class: 'muted small', text: ` at ${formatTime(s.time, ts)}` })]),
      html('p', { class: 'prov' }, recorded
        ? ['From ', html('code', { text: cur.wave.waveform + (cur.wave.range || '') }), ` at ${formatTime(s.time, ts)}`]
        : [`At ${formatTime(s.time, ts)}. `, html('strong', { text: 'Not recorded' }), cur.wave && cur.wave.waveform ? [': tried ', html('code', { text: cur.wave.waveform })] : '', '.']),
      s.source ? html('p', { class: 'muted small' }, ['Source ', html('code', { text: `${s.source.file}:${s.source.line}` }), s.assignment ? ` · assignment ${s.assignment}` : '']) : null,
      this.inspectRow(s, ctx),
    ]);
    this.body.appendChild(head);

    if (s.branch && s.branch.length) {
      this.body.appendChild(html('h4', { text: 'Branch taken' }));
      this.body.appendChild(html('ul', { class: 'guards' }, s.branch.map((b) => html('li', { class: b.taken ? 'taken' : 'not-taken' }, [
        html('span', { class: 'mark', text: b.taken ? '✓' : '✗' }), ' ',
        html('code', { text: b.expr }), ' = ', valueChip(b.value, null, this.evaluated(`Guard ${b.expr}`, sampleTime(s))), b.taken ? '' : html('span', { class: 'muted', text: ' (else side)' }),
      ]))));
    }
    if (Array.isArray(s.candidates) && s.candidates.length) {
      this.body.appendChild(html('h4', { text: s.unresolved === 'parts' ? 'Written in parts' : 'Candidates (no single driver is certain)' }));
      this.body.appendChild(html('ul', { class: 'candidates' }, s.candidates.map((c) => html('li', {}, [
        html('code', { text: (c.assignment || c.driver || '') + (c.bits ? ' ' + bitsText(c.bits) : '') }),
        c.source ? html('span', { class: 'muted small', text: ` ${c.source.file}:${c.source.line}` }) : null,
      ]))));
    }

    if (s.load) {
      this.body.appendChild(html('h4', { text: 'Load' }));
      this.body.appendChild(html('dl', { class: 'facts' }, [
        html('dt', { text: 'Clock edge' }), html('dd', { text: formatTime(s.load.edge_time, ts) }),
        s.load.enable !== undefined && s.load.enable !== null ? [html('dt', { text: 'Enable' }), html('dd', {}, valueChip(s.load.enable, 1, this.evaluated('The enable conditions of the taken assignment', sampleTime(s))))] : null,
        html('dt', { text: 'Branch' }), html('dd', { class: reset ? 'reset-text' : '', text: reset ? 'reset applied' : 'load branch applied' }),
      ]));
    }
    if (!s.load && s.load_candidates && s.load_candidates.length) {
      this.body.appendChild(html('h4', { text: s.load_candidates.length > 1 ? 'Candidate edges' : 'Candidate edge' }));
      this.body.appendChild(html('p', { class: 'small muted', text: 'No edge certainly loaded the whole value.' }));
      this.body.appendChild(html('ul', { class: 'candidates load-candidates' }, s.load_candidates.map((c) => html('li', {}, [
        html('span', { class: 'chip', text: 'candidate edge' }), ' ', html('code', { text: c.event }),
        c.edge_time === undefined ? ': time not known' : ` at ${formatTime(c.edge_time, ts)}`,
        c.signal ? html('div', { class: 'muted small' }, ['Signal ', html('code', { text: c.signal })]) : null,
        c.bits && c.bits.length ? html('div', { class: 'small' }, ['Certainly loaded bits ', html('code', { text: c.bits.map(bitsText).join(', ') })]) : null,
      ]))));
    }
    if (s.held) {
      const h = s.held;
      const at = h.inputs && h.inputs.length ? h.inputs[0].time : h.edge_time - 1;
      this.body.appendChild(html('div', { class: 'held-box' }, [
        html('h4', { text: 'Held' }),
        html('p', { class: 'small' }, [`At the clock edge ${formatTime(h.edge_time, ts)} no assignment applied, so the register kept its value. Its conditions there:`]),
        html('ul', { class: 'guards' }, h.branch.map((b) => {
          // A guard that is x or has no data is neither true nor false.
          const state = b.taken ? 'taken' : /^0x[0-9a-f]+$/i.test(b.value) ? 'not-taken' : 'unknown';
          return html('li', { class: state }, [
            html('span', { class: 'mark', text: { taken: '✓', 'not-taken': '✗', unknown: '?' }[state], title: state === 'unknown' ? 'unknown' : null }), ' ', html('code', { text: b.expr }), ' = ', valueChip(b.value, null, this.evaluated(`Condition ${b.expr}`, at)),
          ]);
        })),
        h.inputs.length ? this.stepBackList(h.inputs, s.time, ctx) : null,
      ]));
    }
    if (s.reset) {
      const r = s.reset;
      const rt = r.time !== undefined ? r.time : sampleTime(s);
      this.body.appendChild(html('div', { class: 'reset-box' + (reset ? ' on' : '') }, [
        html('h4', { text: 'Reset' }),
        html('dl', { class: 'facts' }, [
          html('dt', { text: 'Signal' }), html('dd', {}, [html('code', { text: r.signal }), ' = ', valueChip(r.value, 1, ctx.prov(r.signal, rt))]),
          html('dt', { text: 'Active' }), html('dd', { text: `${r.active}, ${r.kind}` }),
          html('dt', { text: 'Reset value' }), html('dd', {}, html('code', { text: r.reset_value })),
        ]),
      ]));
    }

    const inputs = s.inputs || [];
    this.body.appendChild(html('h4', { text: s.element === 'port' ? 'Other side' : 'Inputs' }));
    if (!inputs.length) {
      const why = s.element === 'input' ? 'Driven by the testbench. The trace ends here.'
        : s.element === 'constant' ? 'A constant. The trace ends here.'
        : 'No inputs to step back through.';
      this.body.appendChild(html('p', { class: 'muted', text: why }));
    } else {
      this.body.appendChild(this.stepBackList(inputs, s.time, ctx));
    }
    if (s.notes && s.notes.length) {
      this.body.appendChild(html('ul', { class: 'notes' }, s.notes.map((n) => html('li', { text: n }))));
    }
    const back = this.body.querySelector('.step-back');
    if (back && this.focusFirst) back.focus({ preventScroll: true });
  }

  evaluated(what, time) {
    return { evaluated: `${what}: computed from the RTL and the recorded values.`, time, timescale: this.ctx && this.ctx.timescale };
  }

  // Controls to inspect the selected step's own signal at another time.
  inspectRow(s, ctx) {
    const u = unitOf(ctx.timescale);
    const input = html('input', { type: 'number', class: 'time-in', min: '0', step: String(u.factor), value: String(s.time * u.factor), 'aria-label': `Time in ${u.unit}` });
    const go = () => {
      const ticks = Number(input.value) / u.factor;
      this.opts.onInspect('time', Number.isInteger(ticks) ? ticks : NaN);
    };
    input.addEventListener('keydown', (e) => { if (e.key === 'Enter') { e.preventDefault(); go(); } });
    const b = (how, text, title, enabled) => html('button', { type: 'button', class: 'insp', 'data-how': how, text, title, disabled: !enabled, onclick: () => this.opts.onInspect(how) });
    return html('div', { class: 'inspect-row', role: 'group', 'aria-label': 'Inspect this signal at another time' }, [
      html('span', { class: 'small muted', text: 'Inspect at:' }),
      b('prev-change', '◀ change', 'Just before this signal last changed', ctx.canChange),
      b('prev-edge', '◀ edge', `Just before the previous edge of ${ctx.clock || 'the clock'}`, !!ctx.clock),
      b('next-edge', 'edge ▶', `Just before the next edge of ${ctx.clock || 'the clock'}`, !!ctx.clock),
      b('next-change', 'change ▶', 'When this signal next changes', ctx.canChange),
      html('label', { class: 'time-label' }, [input, html('span', { class: 'small muted', text: u.unit })]),
      html('button', { type: 'button', class: 'insp', 'data-how': 'time', text: 'Go', title: 'Inspect this signal at the time entered', onclick: go }),
    ]);
  }

  // One row per input: a "step back" button, then its value and time on their own line.
  stepBackList(inputs, time, ctx) {
    return html('ul', { class: 'inputs' }, inputs.map((inp) => {
      const prov = ctx.prov(inp.path, inp.time);
      return html('li', {}, [
        html('button', {
          type: 'button', class: 'step-back', title: `Step back to ${inp.path} at ${inp.time}`,
          onclick: () => this.opts.onStepBack(inp),
        }, [
          html('span', { class: 'arrow', 'aria-hidden': 'true', text: '←' }),
          html('span', { class: 'mono in-name', text: localPath(inp.path, ctx.top) }),
        ]),
        html('div', { class: 'in-val' }, [
          valueChip(inp.value, prov.rec && (prov.rec.recorded_width || prov.rec.width), prov),
          html('span', { class: 'muted small', text: `@ ${formatTime(inp.time, ctx.timescale)}` }),
        ]),
      ]);
    }));
  }
}
