// The right-hand panel: what the selected block or wire is, as fields.

import { IDENT, isInst, isPin, instanceName, endName, decl, hue, ports } from './model.js';

const esc = (s) => String(s ?? '').replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' })[c]);
const WIDTHS = [1, 8, 16, 32, 64];

export function renderInspector(app) {
  const el = document.getElementById('inspector');
  const doc = app.doc;
  if (!doc) { el.innerHTML = ''; return; }
  const sel = app.sel;
  const item = sel && (sel.type === 'block' ? app.byId(sel.id) : app.wire(sel.id));
  if (!item) el.innerHTML = pagePanel(app);
  else if (sel.type === 'wire') el.innerHTML = wirePanel(app, item);
  else el.innerHTML = blockPanel(app, item);
  wire(app, el, item, sel);
}

function pagePanel(app) {
  const doc = app.doc;
  const n = (k) => doc.blocks.filter((b) => k(b)).length;
  return `
    <h3>${esc(doc.page)}</h3>
    <p class="sub">top module · ${esc(app.file)}</p>
    <p class="lead">${n(isInst)} blocks, ${n(isPin)} pins, ${doc.wires.length} wires.</p>
    <hr>
    <div class="kbd">
      <kbd>drag ●</kbd><span>wire one block to another</span>
      <kbd>dbl-click</kbd><span>add a module</span>
      <kbd>Del</kbd><span>delete the selection</span>
      <kbd>Ctrl Z</kbd><span>undo; Ctrl Shift Z redo</span>
      <kbd>Ctrl D</kbd><span>duplicate a block</span>
      <kbd>Ctrl S</kbd><span>save</span>
      <kbd>F</kbd><span>fit the drawing</span>
      <kbd>Ctrl wheel</kbd><span>zoom; wheel pans</span>
    </div>`;
}

function field(label, name, value, opts = {}) {
  const bad = opts.ident && value && !IDENT.test(value) ? ' style="border-color:var(--error)"' : '';
  return `<label class="field"><span>${label}</span><input data-k="${name}" class="mono" value="${esc(value)}" placeholder="${esc(opts.placeholder || '')}" spellcheck="false"${bad}>${opts.help ? `<small>${opts.help}</small>` : ''}</label>`;
}

function widthField(name, value) {
  return `<label class="field"><span>Width (bits)</span><input data-k="${name}" type="number" min="1" max="4096" value="${value}">
    <div class="chips">${WIDTHS.map((w) => `<button data-width="${w}" class="${w === value ? 'on' : ''}">${w}</button>`).join('')}</div></label>`;
}

function blockPanel(app, b) {
  const kind = { module: 'Module', sync: 'Registered module', input: 'Input pin', output: 'Output pin', note: 'Note', omit: 'Omission', interface: 'Interface box' }[b.kind];
  let s = `<h3>${kind}</h3>`;
  if (isInst(b)) {
    const p = ports(app.doc).get(b.id);
    s += `<p class="sub">${esc(instanceName(b))}</p>
      <div class="seg"><button data-kind="module" class="${b.kind === 'module' ? 'on' : ''}">Module</button><button data-kind="sync" class="${b.kind === 'sync' ? 'on' : ''}">Registered</button></div>
      ${field('Module', 'module', b.module, { ident: true })}
      ${field('Instance', 'instance', b.instance === `u_${b.module}` ? '' : b.instance, { placeholder: `u_${b.module}`, help: 'Left empty, the instance is u_ and the module name.' })}
      <label class="field"><span>Description</span><textarea data-k="description" placeholder="What this block does">${esc((b.description || []).join('\n'))}</textarea></label>
      <span class="field"><span>Ports, from the wires</span></span>
      <table class="members">${[...p.left.map((x) => ['in', x]), ...p.right.map((x) => ['out', x])].map(([d, x]) => {
        const w = app.wire(x.wire);
        const c = w.carries;
        const type = c.type === 'interface' ? `<span style="color:${hue(c.interface)}">${esc(c.interface)}</span>` : decl(app.width(w) || 1, '').replace('logic', 'logic').trim();
        return `<tr><td>${esc(x.name)}</td><td class="dir">${d === 'in' ? 'input' : 'output'}</td><td class="w">${type}</td></tr>`;
      }).join('') || '<tr><td colspan="3" class="dir">No wires yet.</td></tr>'}</table>`;
  } else if (isPin(b)) {
    s += `<p class="sub">${esc(decl(b.width, b.name))}</p>
      <div class="seg"><button data-kind="input" class="${b.kind === 'input' ? 'on' : ''}">Input</button><button data-kind="output" class="${b.kind === 'output' ? 'on' : ''}">Output</button></div>
      ${field('Port name', 'name', b.name, { ident: true, help: `A port of ${esc(app.doc.page)}, the top module.` })}
      ${widthField('width', b.width)}`;
  } else if (b.kind === 'note') {
    s += `<p class="lead">Notes are for readers; Circus ignores them.</p><label class="field"><span>Text</span><textarea data-k="text" style="height:120px">${esc(b.text)}</textarea></label>`;
  } else if (b.kind === 'omit') {
    s += `${field('Signals left out', 'names', b.names.join(', '), { help: 'Comma-separated RTL names the drawing leaves out on purpose.' })}
      <label class="field"><span>Reason</span><textarea data-k="reason">${esc(b.reason)}</textarea></label>`;
  } else if (b.kind === 'interface') {
    const exists = app.ifaceEntry(b.iface.name);
    s += `<p class="sub">interface ${esc(b.iface.name)}</p>
      <p class="lead">An interface written as a box of text. Interfaces now live in SystemVerilog, where the interface editor can draw them.</p>
      <div class="buttons">${exists ? `<span class="badge">${esc(exists.file)} already defines ${esc(b.iface.name)}</span>` : '<button data-act="migrate" class="primary">Move to SystemVerilog</button>'}</div>`;
  }
  s += `<hr><div class="buttons">${isInst(b) ? '<button data-act="dup">Duplicate</button>' : ''}<button data-act="delete" class="danger">Delete</button></div>`;
  return s;
}

function wirePanel(app, w) {
  const doc = app.doc;
  const s = app.byId(w.source);
  const t = app.byId(w.target);
  const endText = (b, end) => (isInst(b) ? `${instanceName(b)}.${endName(doc, w, end)}` : b.name);
  const c = w.carries;
  let html = `<h3>Wire</h3><p class="sub">${esc(endText(s, 'source'))} → ${esc(endText(t, 'target'))}</p>`;
  if (c.type === 'pin') {
    const pin = isPin(s) ? s : t;
    const inst = isPin(s) ? t : s;
    html += `<p class="lead">Connects pin <code>${esc(pin.name)}</code> (${pin.width} bit${pin.width === 1 ? '' : 's'}) of the top module.</p>`;
    if (isInst(inst)) html += field(`Port of ${esc(instanceName(inst))}`, 'port', c.port || '', { placeholder: pin.name, help: 'Left empty, the port has the pin\'s name.' });
  } else {
    html += `<div class="seg"><button data-type="signal" class="${c.type === 'signal' ? 'on' : ''}">Signal</button><button data-type="interface" class="${c.type === 'interface' ? 'on' : ''}">Interface</button></div>`;
    if (c.type === 'signal') {
      const split = c.from !== c.to;
      html += `${field('Name', 'from', c.from, { ident: true, help: split ? `The port of ${esc(instanceName(s))}.` : '' })}
        <label class="field" style="grid-template-columns:auto 1fr;align-items:center"><input type="checkbox" data-k="split" ${split ? 'checked' : ''} style="width:auto;height:auto"><span style="font-weight:400">Another name at ${esc(instanceName(t))}</span></label>
        ${split ? field(`Port of ${esc(instanceName(t))}`, 'to', c.to, { ident: true }) : ''}
        ${widthField('width', c.width)}
        <div class="decl">${esc(decl(c.width, c.from))}</div>
        <div class="buttons"><button data-act="make-iface">Group into a new interface…</button></div>`;
    } else {
      const entry = app.ifaceEntry(c.interface);
      const list = app.ifaces.filter((i) => i.model).map((i) => i.name);
      if (!list.includes(c.interface)) list.unshift(c.interface);
      html += `<label class="field"><span>Interface</span><select data-k="interface">${list.map((n) => `<option ${n === c.interface ? 'selected' : ''}>${esc(n)}</option>`).join('')}<option value="__new">New interface…</option></select></label>
        <div class="row">${field(`At ${esc(instanceName(s))}`, 'from', c.from, { ident: true })}${field(`At ${esc(instanceName(t))}`, 'to', c.to, { ident: true })}</div>`;
      const model = entry && entry.model;
      if (model) {
        const mp = model.modports;
        html += `<span class="field"><span>Signals in ${esc(c.interface)}</span></span><table class="members">
          <tr><td class="dir">${esc(model.iface.clock)}, ${esc(model.iface.reset)}</td><td class="dir">clock, reset</td><td class="w"></td></tr>
          ${model.iface.signal.map((x) => `<tr><td>${esc(x.name)}</td><td class="dir">${x.dir === 'out' ? `${esc(s.module || s.name)} → ${esc(t.module || t.name)}` : `${esc(t.module || t.name)} → ${esc(s.module || s.name)}`}</td><td class="w">${x.width}</td></tr>`).join('')}
        </table>
        <p class="lead" style="font-size:12px">${esc(instanceName(s))} uses modport <code>${esc(mp[0])}</code>, ${esc(instanceName(t))} uses <code>${esc(mp[1])}</code>.</p>
        <div class="buttons"><button data-act="edit-iface">Edit ${esc(c.interface)}…</button></div>`;
      } else if (entry) {
        html += `<p class="lead">${esc(entry.file)} defines ${esc(c.interface)} in SystemVerilog the editor does not draw: ${esc(entry.error)}</p>`;
      } else {
        html += `<p class="lead" style="color:var(--error)">No interface named ${esc(c.interface)} exists yet.</p><div class="buttons"><button data-act="create-iface" class="primary">Define ${esc(c.interface)}…</button></div>`;
      }
    }
  }
  html += `<hr><div class="buttons"><button data-act="reverse" title="Swap which end drives">Reverse</button><button data-act="delete" class="danger">Delete</button></div>`;
  return html;
}

function wire(app, el, item, sel) {
  if (!item) return;
  const isWire = sel.type === 'wire';
  // One undo step per field visit.
  el.querySelectorAll('input, textarea, select').forEach((input) => {
    input.addEventListener('focus', () => app.checkpoint());
  });
  const set = (fn, redraw = false) => {
    fn(item);
    app.changed({ inspector: redraw });
  };
  el.querySelectorAll('[data-k]').forEach((input) => {
    const k = input.dataset.k;
    const ev = input.tagName === 'SELECT' || input.type === 'checkbox' ? 'change' : 'input';
    input.addEventListener(ev, () => {
      const v = input.value;
      const ident = () => { input.style.borderColor = v && !IDENT.test(v.trim()) ? 'var(--error)' : ''; };
      if (isWire) {
        const c = item.carries;
        if (k === 'from') { ident(); set(() => { if (c.from === c.to) c.to = v.trim(); c.from = v.trim(); }); }
        else if (k === 'to') { ident(); set(() => { c.to = v.trim(); }); }
        else if (k === 'split') set(() => { if (!input.checked) c.to = c.from; else c.to = `${c.from}_in`; }, true);
        else if (k === 'width') set(() => { c.width = Math.max(1, Number(v) || 1); }, false);
        else if (k === 'port') { ident(); set(() => { c.port = v.trim() || null; }); }
        else if (k === 'interface') {
          if (v === '__new') app.newInterfaceForWire(item);
          else set(() => { c.interface = v; }, true);
        }
        const sub = el.querySelector('.sub');
        if (sub && (k === 'from' || k === 'to' || k === 'port')) {
          const s = app.byId(item.source);
          const t = app.byId(item.target);
          const end = (b, e) => (isInst(b) ? `${instanceName(b)}.${endName(app.doc, item, e)}` : b.name);
          sub.textContent = `${end(s, 'source')} → ${end(t, 'target')}`;
        }
        if (k === 'width' || k === 'from') {
          const d = el.querySelector('.decl');
          if (d) d.textContent = `logic${c.width > 1 ? ` [${c.width - 1}:0]` : ''} ${c.from}`;
          el.querySelectorAll('[data-width]').forEach((b) => b.classList.toggle('on', Number(b.dataset.width) === c.width));
        }
      } else {
        if (k === 'module') {
          ident();
          set((b) => {
            // An instance still named after the module follows a rename.
            if (b.instance === `u_${b.module}`) b.instance = `u_${v.trim()}`;
            b.module = v.trim();
          });
          const inst = el.querySelector('[data-k="instance"]');
          if (inst) inst.placeholder = `u_${item.module}`;
          el.querySelector('.sub').textContent = item.instance;
        }
        else if (k === 'instance') { ident(); set((b) => { b.instance = v.trim() || `u_${b.module}`; }); }
        else if (k === 'description') set((b) => { b.description = v.split('\n'); });
        else if (k === 'name') { ident(); set((b) => { b.name = v.trim(); }); }
        else if (k === 'width') set((b) => { b.width = Math.max(1, Number(v) || 1); });
        else if (k === 'text') set((b) => { b.text = v; });
        else if (k === 'names') set((b) => { b.names = v.split(',').map((x) => x.trim()).filter(Boolean); });
        else if (k === 'reason') set((b) => { b.reason = v; });
        if (k === 'width') el.querySelectorAll('[data-width]').forEach((b) => b.classList.toggle('on', Number(b.dataset.width) === item.width));
      }
    });
  });
  el.querySelectorAll('[data-width]').forEach((btn) => {
    btn.onclick = () => {
      app.checkpoint();
      const w = Number(btn.dataset.width);
      set((x) => { if (isWire) x.carries.width = w; else x.width = w; }, true);
    };
  });
  el.querySelectorAll('[data-kind]').forEach((btn) => {
    btn.onclick = () => { app.checkpoint(); set((b) => { b.kind = btn.dataset.kind; }, true); };
  });
  el.querySelectorAll('[data-type]').forEach((btn) => {
    btn.onclick = () => {
      if (btn.dataset.type === item.carries.type) return;
      if (btn.dataset.type === 'signal') {
        app.checkpoint();
        const c = item.carries;
        set((w) => { w.carries = { type: 'signal', width: 1, from: c.from, to: c.to }; }, true);
      } else {
        const named = app.ifaces.filter((i) => i.model);
        if (!named.length) return app.newInterfaceForWire(item);
        app.checkpoint();
        const c = item.carries;
        set((w) => { w.carries = { type: 'interface', interface: named[0].name, from: c.from, to: c.to }; }, true);
      }
    };
  });
  el.querySelectorAll('[data-act]').forEach((btn) => {
    btn.onclick = () => app.act(btn.dataset.act, item);
  });
}
