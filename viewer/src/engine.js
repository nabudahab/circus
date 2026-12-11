// A thin wrapper over the WebAssembly `Session` (docs/contracts.md, "WebAssembly
// API"). It parses the JSON results and passes times in the form the engine
// takes: wasm-bindgen maps u64 to BigInt, a JavaScript stand-in takes numbers.

export class Engine {
  constructor(SessionClass, viewJson) {
    this.session = typeof SessionClass.new === 'function' ? SessionClass.new(viewJson) : new SessionClass(viewJson);
    this.bigint = null;
  }

  // Call a method with time arguments, learning once whether times are BigInt.
  timed(name, args, timeIdx) {
    const conv = (big) => args.map((a, i) => (timeIdx.includes(i) ? (big ? BigInt(Math.round(Number(a))) : Number(a)) : a));
    if (this.bigint !== null) return this.session[name](...conv(this.bigint));
    try {
      const out = this.session[name](...conv(true));
      this.bigint = true;
      return out;
    } catch (e) {
      if (!(e instanceof TypeError)) throw e;
      const out = this.session[name](...conv(false));
      this.bigint = false;
      return out;
    }
  }

  openWaveform(bytes, name) { return JSON.parse(this.session.open_waveform(bytes, name)); }
  // Error text, or '' on success.
  setScope(scope) { return this.session.set_scope(scope) || ''; }
  clocks() { return JSON.parse(this.session.clocks()); }
  edges(clockPath, start, end) { return JSON.parse(this.timed('edges', [clockPath, start, end], [1, 2])).map(Number); }
  values(paths, time) { return JSON.parse(this.timed('values', [JSON.stringify(paths), time], [1])); }
  trace(path, time) { return JSON.parse(this.timed('trace', [path, time], [1])); }
  // { last, next, missing } around a time, or null when the session has no such call.
  changes(path, time) {
    if (typeof this.session.changes !== 'function') return null;
    const c = JSON.parse(this.timed('changes', [path, time], [1]));
    return { ...c, last: c.last === null ? null : Number(c.last), next: c.next === null ? null : Number(c.next) };
  }
}

// Errors thrown by wasm-bindgen are strings or Error objects.
export function errorText(e) {
  if (e === null || e === undefined) return 'unknown error';
  if (typeof e === 'string') return e;
  return e.message || String(e);
}
