//! WebAssembly API for the view. Contract: docs/contracts.md, "WebAssembly API".
//!
//! `Session` is the wasm-bindgen surface: JSON strings in and out, errors as
//! `JsError`. The work happens in [`Engine`], plain Rust that the native tests
//! drive directly. Times are `u64` (JavaScript `BigInt`).

mod engine;
#[cfg(test)]
mod schemas;

pub use engine::{bundle, Engine};
use wasm_bindgen::prelude::*;

#[wasm_bindgen]
pub struct Session {
    engine: Engine,
}

fn js(e: String) -> JsError {
    JsError::new(&e)
}

#[wasm_bindgen]
impl Session {
    /// A session over a `circus-view/2` bundle (the JSON embedded in the page).
    #[wasm_bindgen(constructor)]
    pub fn new(view_json: &str) -> Result<Session, JsError> {
        Ok(Session { engine: Engine::new(view_json).map_err(js)? })
    }

    /// Opens a VCD, FST or GHW file. Returns `{ scopes, scope, start, end, timescale }`.
    pub fn open_waveform(&mut self, bytes: Vec<u8>, file_name: &str) -> Result<String, JsError> {
        self.engine.open_waveform(bytes, file_name).map_err(js)
    }

    /// Sets the waveform scope of the design top. Returns error text, or an empty string.
    pub fn set_scope(&mut self, scope: &str) -> String {
        self.engine.set_scope(scope).err().unwrap_or_default()
    }

    /// `[ { path, waveform } ]` for every clock that registers use.
    pub fn clocks(&self) -> Result<String, JsError> {
        self.engine.clocks().map_err(js)
    }

    /// Active edge times of a clock in `[start, end]`, as a JSON array.
    pub fn edges(&mut self, clock_path: &str, start: u64, end: u64) -> Result<String, JsError> {
        self.engine.edges(clock_path, start, end).map_err(js)
    }

    /// Values of a JSON array of design paths at `time`:
    /// `[ { path, waveform, value, width, range, recorded_width, missing } ]`.
    pub fn values(&mut self, paths_json: &str, time: u64) -> Result<String, JsError> {
        self.engine.values(paths_json, time).map_err(js)
    }

    /// `{ path, waveform, last, next, missing }`: the last change of a design
    /// path at or before `time` and its first change after it.
    pub fn changes(&mut self, path: &str, time: u64) -> Result<String, JsError> {
        self.engine.changes(path, time).map_err(js)
    }

    /// One trace step for `path` at `time`, as a `TraceStep` JSON object.
    pub fn trace(&mut self, path: &str, time: u64) -> Result<String, JsError> {
        self.engine.trace(path, time).map_err(js)
    }
}
