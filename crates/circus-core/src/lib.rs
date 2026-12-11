//! Circus engine. Builds natively and for wasm32-unknown-unknown.
//!
//! Module owners during the initial build-out (see docs/contracts.md):
//! - `graph`: implementation graph types (shared contract).
//! - `diagram`, `bind`, `check`, `draft`, `scaffold`: draw.io loading, binding, findings, generation.
//! - `eval`, `waves`, `trace`: waveform values, expression evaluation, tracing.
//! - `view`: the view bundle type.

pub mod graph;
pub mod eval;
pub mod trace;
pub mod waves;
pub mod diagram;
pub mod bind;
pub mod draft;
pub mod scaffold;
pub mod check;
