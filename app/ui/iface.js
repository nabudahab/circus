// The interface editor: the same interface type drawn as two sides with an
// arrow per signal, and as its SystemVerilog. Editing either updates the
// other; the engine converts between them (render_interface, parse_interface),
// so what is saved is exactly what the drawing shows.

import { call } from './bridge.js';
import { hue, IDENT } from './model.js';

const esc = (s) => String(s).replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' })[c]);

export function roleOf(name) {
  return name === 'valid' || name === 'ready' ? name : 'data';
}

export function activeOf(reset) {
  return /(_n|rstn|resetn)$/.test(reset) ? 'low' : 'high';
}

export function blankModel(name, first) {
  return {
    iface: {
      name,
      clock: 'clk',
      reset: 'rst_n',
      reset_active: 'low',
      signal: first ? [first] : [{ name: 'valid', role: 'valid', dir: 'out', width: 1 }, { name: 'ready', role: 'ready', dir: 'in', width: 1 }, { name: 'data', role: 'data', dir: 'out', width: 8 }],
    },
    modports: ['initiator', 'target'],
  };
}

/** Problems with a model, by field; empty when it can be saved. */
function problems(m, taken) {
  const out = [];
  const i = m.iface;
  if (!IDENT.test(i.name)) out.push(`interface name "${i.name}" is not a SystemVerilog identifier`);
  else if (taken.has(i.name)) out.push(`an interface named ${i.name} already exists`);
  const seen = new Set();
  for (const n of [i.clock, i.reset, ...i.signal.map((s) => s.name)]) {
    if (!IDENT.test(n)) out.push(`"${n}" is not a SystemVerilog identifier`);
    else if (seen.has(n)) out.push(`${n} is used twice`);
    seen.add(n);
  }
  for (const s of i.signal) if (!(s.width >= 1)) out.push(`${s.name}: width must be at least 1`);
  if (!i.signal.length) out.push('add at least one signal');
  for (const mp of m.modports) if (!IDENT.test(mp)) out.push(`modport "${mp}" is not a SystemVerilog identifier`);
  if (m.modports[0] === m.modports[1]) out.push('the two modports need different names');
  return out;
}

/**
 * Opens the editor. `entry` is an interface from the project list (file,
 * span, text, model or error), or null for a new one with `seed`.
 * Resolves with the saved model, or null when closed without saving.
 */
export function editInterface({ entry, seed, taken, uses }) {
  const sheet = document.getElementById('sheet');
  const original = entry && entry.model ? entry.model.iface.name : null;
  let model = structuredClone(entry && entry.model ? entry.model : seed);
  const readOnly = Boolean(entry && !entry.model);
  const others = new Set([...taken].filter((n) => n !== original));
  const file = entry ? entry.file : `rtl/${model.iface.name}.sv`;

  return new Promise((resolve) => {
    sheet.innerHTML = `
      <div class="card iface-card" role="dialog" aria-label="Interface">
        <header>
          <span class="swatch" style="width:14px;height:14px;border-radius:4px;background:${hue(model.iface.name)}"></span>
          <h3>Interface</h3>
          <span class="file">${esc(entry ? entry.file : `new file rtl/${model.iface.name}.sv`)}</span>
          <span style="flex:1"></span>
          ${uses ? `<span class="badge">${uses} wire${uses === 1 ? '' : 's'} use it</span>` : ''}
        </header>
        <div class="iface-body">
          <div class="iface-draw" id="if-draw"></div>
          <div class="iface-code">
            <div class="label">SystemVerilog</div>
            <textarea id="if-sv" spellcheck="false" ${readOnly ? 'readonly' : ''}></textarea>
            <div class="msg" id="if-msg"></div>
          </div>
        </div>
        <footer>
          <span class="grow" id="if-foot"></span>
          <button id="if-cancel">${readOnly ? 'Close' : 'Cancel'}</button>
          ${readOnly ? '' : '<button id="if-save" class="primary">Save interface</button>'}
        </footer>
      </div>`;
    sheet.hidden = false;
    const draw = sheet.querySelector('#if-draw');
    const sv = sheet.querySelector('#if-sv');
    const msg = sheet.querySelector('#if-msg');
    const foot = sheet.querySelector('#if-foot');
    const save = sheet.querySelector('#if-save');
    let svBroken = false;

    const close = (result) => {
      sheet.hidden = true;
      sheet.innerHTML = '';
      document.removeEventListener('keydown', onKey, true);
      resolve(result);
    };
    const onKey = (e) => {
      if (e.key === 'Escape') { e.stopPropagation(); close(null); }
      if ((e.ctrlKey || e.metaKey) && e.key === 's' && save && !save.disabled) { e.preventDefault(); e.stopPropagation(); save.click(); }
    };
    document.addEventListener('keydown', onKey, true);
    sheet.querySelector('#if-cancel').onclick = () => close(null);

    if (readOnly) {
      sv.value = entry.text;
      msg.className = 'msg bad';
      msg.textContent = entry.error;
      draw.innerHTML = `<p class="lead">This interface uses SystemVerilog the drawing does not show, so it is edited as text in <code>${esc(entry.file)}</code>.</p>
        <p class="lead">The editor draws interfaces that have a clock and a reset, plain <code>logic</code> signals with numeric widths, and two modports.</p>`;
      foot.textContent = '';
      return;
    }

    const status = () => {
      const p = problems(model, others);
      if (svBroken) {
        foot.textContent = 'Fix the SystemVerilog, or keep editing the drawing to replace it.';
        save.disabled = true;
      } else if (p.length) {
        foot.textContent = p[0];
        save.disabled = true;
      } else {
        foot.textContent = original && model.iface.name !== original && uses
          ? `Renaming updates the ${uses} wire${uses === 1 ? '' : 's'} on this page.`
          : `Saves to ${entry ? entry.file : `rtl/${model.iface.name}.sv`}`;
        save.disabled = false;
      }
    };

    const renderSv = async () => {
      try {
        const text = await call('render_interface', { model });
        if (document.activeElement !== sv) sv.value = text;
        svBroken = false;
        sv.classList.remove('bad');
        msg.className = 'msg';
        msg.textContent = 'Edit either side; the other follows.';
      } catch (err) {
        msg.className = 'msg bad';
        msg.textContent = String(err);
      }
      status();
    };

    // The drawing: initiator on the left, target on the right, one lane per signal.
    const renderDraw = () => {
      const i = model.iface;
      const h = hue(i.name);
      const lane = (s, k) => `
        <div class="lane ${s.dir === 'out' ? 'out' : 'in'}" style="--hue:${h}" data-k="${k}">
          <span class="arrowline"></span>
          <input data-f="name" value="${esc(s.name)}" aria-label="Signal name" spellcheck="false">
          <input data-f="width" type="number" min="1" max="4096" value="${s.width}" aria-label="Width in bits" title="Width in bits">
          <button class="dirbtn" data-f="dir" title="Which side drives it">${s.dir === 'out' ? 'drives →' : '← drives'}</button>
          <button class="x" data-f="del" title="Remove ${esc(s.name)}">✕</button>
        </div>`;
      draw.innerHTML = `
        <div class="iface-head">
          <label class="field"><span>Name</span><input id="if-name" class="mono" value="${esc(i.name)}" spellcheck="false"></label>
          <label class="field"><span>Clock</span><input id="if-clock" class="mono" value="${esc(i.clock)}" spellcheck="false"></label>
          <label class="field"><span>Reset</span><input id="if-reset" class="mono" value="${esc(i.reset)}" spellcheck="false"><small id="if-active">active ${i.reset_active}</small></label>
        </div>
        <div class="lane-head"><span>Starts the arrow</span><div class="cols"><span>Signal</span><span>Bits</span><span>Driven by</span><span></span></div><span style="text-align:right">Ends the arrow</span></div>
        <div class="lanes">
          <div class="side-box"><input id="if-mp0" value="${esc(model.modports[0])}" aria-label="Initiator modport" spellcheck="false"><span class="role">modport</span></div>
          <div class="mid">
            <div class="lane shared"><span class="arrowline"></span><span class="fixed">${esc(i.clock)}, ${esc(i.reset)}</span><span></span><span class="fixed" style="white-space:nowrap">both in</span><span></span></div>
            ${i.signal.map(lane).join('')}
            <div style="padding:8px 0"><button id="if-add" class="mini">+ Add signal</button></div>
          </div>
          <div class="side-box"><input id="if-mp1" value="${esc(model.modports[1])}" aria-label="Target modport" spellcheck="false"><span class="role">modport</span></div>
        </div>`;
      const text = (id, set) => {
        draw.querySelector(id).addEventListener('input', (e) => { set(e.target.value.trim()); changed(false); });
      };
      text('#if-name', (v) => { model.iface.name = v; });
      text('#if-clock', (v) => { model.iface.clock = v; });
      text('#if-reset', (v) => {
        model.iface.reset = v;
        model.iface.reset_active = activeOf(v);
        draw.querySelector('#if-active').textContent = `active ${model.iface.reset_active}`;
      });
      text('#if-mp0', (v) => { model.modports[0] = v; });
      text('#if-mp1', (v) => { model.modports[1] = v; });
      draw.querySelector('#if-add').onclick = () => {
        const names = new Set(model.iface.signal.map((s) => s.name));
        let n = 1;
        while (names.has(`sig${n}`)) n++;
        model.iface.signal.push({ name: `sig${n}`, role: 'data', dir: 'out', width: 1 });
        changed(true);
        const inputs = draw.querySelectorAll('.lane[data-k] input[data-f="name"]');
        inputs[inputs.length - 1].select();
      };
      draw.querySelectorAll('.lane[data-k]').forEach((row) => {
        const s = model.iface.signal[Number(row.dataset.k)];
        row.querySelector('[data-f="name"]').addEventListener('input', (e) => { s.name = e.target.value.trim(); s.role = roleOf(s.name); changed(false); });
        row.querySelector('[data-f="width"]').addEventListener('input', (e) => { s.width = Number(e.target.value); changed(false); });
        row.querySelector('[data-f="dir"]').onclick = () => { s.dir = s.dir === 'out' ? 'in' : 'out'; changed(true); };
        row.querySelector('[data-f="del"]').onclick = () => { model.iface.signal.splice(Number(row.dataset.k), 1); changed(true); };
      });
    };

    const changed = (redraw) => {
      if (model.iface.modports !== undefined) model.iface.modports = [...model.modports];
      if (redraw) renderDraw();
      if (problems(model, others).length) status();
      else renderSv();
    };

    let timer = 0;
    sv.addEventListener('input', () => {
      clearTimeout(timer);
      timer = setTimeout(async () => {
        try {
          const parsed = await call('parse_interface', { text: sv.value });
          model = parsed;
          svBroken = false;
          sv.classList.remove('bad');
          msg.className = 'msg';
          msg.textContent = 'Read the SystemVerilog into the drawing.';
          renderDraw();
        } catch (err) {
          svBroken = true;
          sv.classList.add('bad');
          msg.className = 'msg bad';
          msg.textContent = String(err);
        }
        status();
      }, 250);
    });
    sv.addEventListener('blur', () => { if (!svBroken) renderSv(); });

    save.onclick = async () => {
      save.disabled = true;
      try {
        const project = await call('save_interface', {
          file: entry ? entry.file : null,
          start: entry ? entry.start : 0,
          end: entry ? entry.end : 0,
          expect: entry ? entry.text : '',
          model,
        });
        close({ model, project, renamedFrom: original && original !== model.iface.name ? original : null });
      } catch (err) {
        foot.textContent = String(err);
        save.disabled = false;
      }
    };

    renderDraw();
    renderSv();
    draw.querySelector('#if-name').focus();
  });
}
