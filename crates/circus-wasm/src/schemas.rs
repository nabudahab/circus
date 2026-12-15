//! JSON Schemas of the contracts, generated from the Rust types and committed
//! under `schemas/`. The test fails when a committed schema is out of date;
//! `CIRCUS_WRITE_SCHEMAS=1 cargo test -p circus-wasm schemas` rewrites them.

use std::path::{Path, PathBuf};

use schemars::generate::SchemaSettings;
use schemars::JsonSchema;
use serde_json::Value;

use crate::engine::{ChangesOut, ClockOut, Opened, ValueOut};
use circus_core::{check, diagram, graph, trace, view};

/// The schema of `T` as written (serialize contract), titled `title`, with
/// `schema` pinned to `version` when the document carries one.
fn schema<T: JsonSchema>(title: &str, version: Option<&str>) -> Value {
    let mut generator = SchemaSettings::draft2020_12().for_serialize().into_generator();
    let mut v = serde_json::to_value(generator.root_schema_for::<T>()).expect("a schema is JSON");
    v["title"] = Value::String(title.into());
    if let Some(version) = version {
        v["properties"]["schema"] = serde_json::json!({ "const": version });
    }
    v
}

fn all() -> Vec<(&'static str, Value)> {
    vec![
        ("circus-impl-graph.schema.json", schema::<graph::ImplGraph>(graph::SCHEMA, Some(graph::SCHEMA))),
        ("circus-diagram.schema.json", schema::<diagram::Diagrams>(diagram::SCHEMA, Some(diagram::SCHEMA))),
        ("circus-check.schema.json", schema::<check::Report>(check::SCHEMA, Some(check::SCHEMA))),
        ("circus-view.schema.json", schema::<view::ViewBundle>(view::SCHEMA, Some(view::SCHEMA))),
        ("wasm/open_waveform.schema.json", schema::<Opened>("Session.open_waveform result", None)),
        ("wasm/clocks.schema.json", schema::<Vec<ClockOut>>("Session.clocks result", None)),
        ("wasm/values.schema.json", schema::<Vec<ValueOut>>("Session.values result", None)),
        ("wasm/changes.schema.json", schema::<ChangesOut>("Session.changes result", None)),
        ("wasm/trace.schema.json", schema::<trace::TraceStep>("Session.trace result: one TraceStep", None)),
        ("circus-sketch.schema.json", schema::<diagram::sketch::Sketch>("Circus text-page sketch", None)),
    ]
}

fn dir() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../schemas")
}

#[test]
fn committed_schemas_are_current() {
    let write = std::env::var_os("CIRCUS_WRITE_SCHEMAS").is_some();
    let mut stale = Vec::new();
    for (name, v) in all() {
        let path = dir().join(name);
        let text = serde_json::to_string_pretty(&v).unwrap() + "\n";
        if write {
            std::fs::create_dir_all(path.parent().unwrap()).unwrap();
            std::fs::write(&path, &text).unwrap();
        } else if std::fs::read_to_string(&path).ok().as_deref() != Some(text.as_str()) {
            stale.push(name);
        }
    }
    assert!(
        stale.is_empty(),
        "schemas out of date: {}; rewrite them with `CIRCUS_WRITE_SCHEMAS=1 cargo test -p circus-wasm schemas` and commit",
        stale.join(", ")
    );
}

#[test]
fn schemas_pin_their_version() {
    for (name, v) in all().into_iter().take(4) {
        let version = v["properties"]["schema"]["const"].as_str().unwrap_or_default();
        assert!(version.starts_with("circus-") && version.contains('/'), "{name}: {v}");
    }
}
