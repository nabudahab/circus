//! Circus engine. Builds natively and for wasm32-unknown-unknown.
//!
//! Module owners during the initial build-out (see docs/contracts.md):
//! - `graph`: implementation graph types (shared contract).
//! - `diagram`, `bind`, `check`, `draft`, `scaffold`: draw.io loading, binding, findings, generation.
//! - `eval`, `waves`, `trace`: waveform values, expression evaluation, tracing.
//! - `view`: the view bundle type.

pub mod bind;
pub mod check;
pub mod diagram;
pub mod draft;
pub mod eval;
pub mod graph;
pub mod scaffold;
pub mod trace;
pub mod view;
pub mod waves;
