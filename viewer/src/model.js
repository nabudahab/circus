// The view bundle, indexed: pages, the instance tree, and which signal paths
// each drawn element shows. Everything here is derived from the bundle; the
// viewer never edits it.

import { sortBy } from './util.js';

const LEVEL_ORDER = { system: 0, register: 1 };

export function pageKey(page) { return page.file + '#' + page.page; }

export class Design {
  constructor(bundle) {
    this.bundle = bundle;
    this.graph = bundle.graph || { modules: {}, files: {} };
    this.top = (bundle.manifest && bundle.manifest.top) || this.graph.top;
    this.check = bundle.check || { bindings: {}, findings: [], not_checked: [] };
    const pages = (bundle.diagrams && bundle.diagrams.pages) || [];
    this.pages = sortBy(pages, (p) => [LEVEL_ORDER[p.level] ?? 9, p.module, p.file, p.page].join('\u0000'));
    this.byKey = new Map(this.pages.map((p) => [pageKey(p), p]));

    // Instance tree from the top, depth first in declaration order. `module`
    // is the declared name diagrams use; `moduleOfInstance` maps to the graph
    // key, which differs for a parameterization of its own.
    this.instances = [];
    this.moduleOfInstance = new Map();
    const walk = (path, key, depth, parent) => {
      this.instances.push({ path, module: this.declared(key), depth, parent });
      this.moduleOfInstance.set(path, key);
      const m = this.graph.modules[key];
      for (const inst of (m && m.instances) || []) walk(path + '.' + inst.name, inst.module, depth + 1, path);
    };
    if (this.top) walk(this.top, this.top, 0, null);

    this.index = new Map();
    for (const view of this.views()) this.indexView(view);
  }

  // Every (page, instance) pair the viewer can show, in page-list order.
  views() {
    const out = [];
    for (const inst of this.instances) {
      for (const page of this.pagesOf(inst.module)) out.push({ key: pageKey(page), page, inst: inst.path, depth: inst.depth });
    }
    return out;
  }

  pagesOf(module) { return this.pages.filter((p) => p.module === module); }
  instancesOf(module) { return this.instances.filter((i) => i.module === module).map((i) => i.path); }
  module(name) { return this.graph.modules[name] || null; }
  // The declared name of the graph module keyed `key`.
  declared(key) { const m = this.graph.modules[key]; return (m && m.definition) || key; }

  binding(page) {
    const b = this.check.bindings && this.check.bindings[pageKey(page)];
    return { blocks: (b && b.blocks) || {}, edges: (b && b.edges) || {} };
  }

  // Split a full path into its instance path and the module-local name.
  splitPath(path) {
    const parts = path.split('.');
    for (let n = parts.length - 1; n > 0; n--) {
      const inst = parts.slice(0, n).join('.');
      if (this.moduleOfInstance.has(inst)) return { inst, name: parts.slice(n).join('.'), module: this.moduleOfInstance.get(inst) };
    }
    return { inst: null, name: path, module: null };
  }

  // Width of a module-local name, from its port or signal declaration.
  widthOf(module, name) {
    const m = this.module(module);
    if (!m) return null;
    const hit = (m.ports || []).find((p) => p.name === name) || (m.signals || []).find((s) => s.name === name);
    return hit ? hit.width : null;
  }

  isKnown(path) {
    const { module, name } = this.splitPath(path);
    return module !== null && this.widthOf(module, name) !== null;
  }

  // The full paths a binding name stands for under an instance. A name that is
  // a port bundle rather than one signal expands to the bundle's ports
  // (`dmem` -> `dmem_addr`, `dmem_wdata`, ...), derived from the RTL.
  resolve(inst, name) {
    const path = inst + '.' + name;
    if (this.isKnown(path)) return [path];
    const { inst: owner, name: local, module } = this.splitPath(path);
    const m = module && this.module(module);
    if (m) {
      const members = (m.ports || []).filter((p) => p.name.startsWith(local + '_') || p.name.startsWith(local + '.'));
      if (members.length) return members.map((p) => owner + '.' + p.name);
    }
    return [path];
  }

  // Signal paths a block shows, in binding order.
  blockPaths(page, inst, blockId) {
    const b = this.binding(page).blocks[blockId];
    if (!b) return [];
    const names = b.signals || b.ports || [];
    return names.flatMap((n) => this.resolve(inst, n));
  }

  // The instance a system-level block stands for, or null.
  blockInstance(page, inst, blockId) {
    const b = this.binding(page).blocks[blockId];
    if (!b || !b.instance) return null;
    const path = inst + '.' + b.instance;
    return { path, module: b.module || this.declared(this.moduleOfInstance.get(path)) || null };
  }

  // { from: [paths], to: [paths] } for an edge; the edge shows its `from` values.
  edgePaths(page, inst, edgeId) {
    const e = this.binding(page).edges[edgeId];
    if (!e) return { from: [], to: [] };
    return { from: e.from ? this.resolve(inst, e.from) : [], to: e.to ? this.resolve(inst, e.to) : [] };
  }

  // The port pairs the RTL connects for a system-level edge, as full paths
  // ([[from, to]], source side first). A bound system edge without `pairs`
  // connects none (the bundle leaves empty fields out). Null at register level.
  edgePairs(page, inst, edgeId) {
    const e = this.binding(page).edges[edgeId];
    if (!e || page.level !== 'system' || !e.from || !e.to) return null;
    return (e.pairs || []).map(([a, b]) => [inst + '.' + a, inst + '.' + b]);
  }

  // The `from` paths of an edge that the RTL connects, or null when unknown.
  connectedFrom(page, inst, edgeId) {
    const pairs = this.edgePairs(page, inst, edgeId);
    return pairs ? new Set(pairs.map((p) => p[0])) : null;
  }

  indexView(view) {
    const add = (path, entry) => {
      if (!this.index.has(path)) this.index.set(path, []);
      this.index.get(path).push(entry);
    };
    for (const block of view.page.blocks || []) {
      for (const p of this.blockPaths(view.page, view.inst, block.id)) add(p, { key: view.key, inst: view.inst, type: 'block', id: block.id });
    }
    for (const edge of view.page.edges || []) {
      const ep = this.edgePaths(view.page, view.inst, edge.id);
      for (const p of ep.from) add(p, { key: view.key, inst: view.inst, type: 'edge', id: edge.id, role: 'from' });
      for (const p of ep.to) add(p, { key: view.key, inst: view.inst, type: 'edge', id: edge.id, role: 'to' });
    }
  }

  // Elements showing a path, on every page and instance.
  locate(path) { return this.index.get(path) || []; }

  // The view to show a path in: the current one when it draws the path, else a
  // page of the path's own instance (register level first), else a page of an
  // ancestor that draws it. Null when no diagram shows it.
  bestView(path, current) {
    const hits = this.locate(path);
    if (!hits.length) return null;
    if (current && hits.some((h) => h.key === current.key && h.inst === current.inst)) return current;
    const own = this.splitPath(path).inst;
    const rank = (h) => {
      const page = this.byKey.get(h.key);
      return [h.inst === own ? 0 : 1, page.level === 'register' ? 0 : 1, h.role === 'to' ? 1 : 0, h.key].join('\u0000');
    };
    const best = sortBy(hits, rank)[0];
    return { key: best.key, inst: best.inst };
  }

  findingsFor(page) {
    return (this.check.findings || []).filter((f) => f.file === page.file && f.page === page.page);
  }
}
