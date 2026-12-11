//! The session logic behind the WebAssembly API, driven natively over the
//! tracer fixtures in `crates/circus-core/tests/fixtures`.

use circus_core::graph::ImplGraph;
use circus_wasm::{bundle, Engine};
use serde_json::{json, Value};

fn fixture(name: &str) -> Vec<u8> {
    let path = format!("{}/../circus-core/tests/fixtures/{name}", env!("CARGO_MANIFEST_DIR"));
    std::fs::read(&path).unwrap_or_else(|e| panic!("{path}: {e}"))
}

fn engine() -> Engine {
    let graph: ImplGraph = serde_json::from_slice(&fixture("trace_top.json")).unwrap();
    Engine::new(&bundle(&graph)).unwrap()
}

fn parse(s: String) -> Value {
    serde_json::from_str(&s).unwrap()
}

#[test]
fn rejects_bad_bundles() {
    let err = |s: &str| Engine::new(s).err().expect("rejected");
    assert!(err("{").contains("not valid JSON"));
    assert!(err(r#"{"schema":"circus-view/2"}"#).contains("this engine reads `circus-view/1`"));
    assert!(err(r#"{"schema":"circus-view/1"}"#).contains("no `graph`"));
    assert!(err(r#"{"schema":"circus-view/1","graph":{"schema":"x"}}"#).contains("`circus-impl-graph/1`"));
}

#[test]
fn session_flow() {
    let mut e = engine();
    assert!(e.clocks().is_ok());
    assert_eq!(e.trace("trace_top.q", 30).unwrap_err(), "no waveform is open");
    assert!(e.open_waveform(Vec::new(), "empty.vcd").unwrap_err().contains("empty.vcd: the file is empty"));
    assert!(e.open_waveform(b"not a waveform".to_vec(), "junk.vcd").unwrap_err().starts_with("junk.vcd: cannot read"));

    let opened = parse(e.open_waveform(fixture("trace_top.vcd"), "trace_top.vcd").unwrap());
    assert_eq!(opened["scope"], json!("tb_trace.dut"));
    assert_eq!(opened["scopes"], json!(["tb_trace.dut", "tb_trace"]));
    assert_eq!(opened["start"], json!(0));
    assert_eq!(opened["timescale"], json!("1ns"));

    assert_eq!(parse(e.clocks().unwrap()), json!([{ "path": "trace_top.clk", "waveform": "tb_trace.dut.clk" }]));
    assert_eq!(parse(e.edges("trace_top.clk", 0, 30).unwrap()), json!([5, 15, 25]));
    assert!(e.edges("trace_top.a", 0, 30).unwrap_err().contains("is not a clock"));

    let vals =
        parse(e.values(r#"["trace_top.q","trace_top.u_inv.i","trace_top.ghost","trace_top.nope"]"#, 30).unwrap());
    assert_eq!(
        vals,
        json!([
            { "path": "trace_top.q", "waveform": "tb_trace.dut.q", "value": "0x2a", "width": 8 },
            { "path": "trace_top.u_inv.i", "waveform": "tb_trace.dut.u_inv.i", "value": "0x5", "width": 8 },
            { "path": "trace_top.ghost", "waveform": "tb_trace.dut.ghost", "value": "no-data", "width": 8 },
            { "path": "trace_top.nope", "waveform": null, "value": "no-data", "width": null }
        ])
    );
    assert!(e.values("not json", 0).unwrap_err().contains("JSON array"));

    let step = parse(e.trace("trace_top.q", 30).unwrap());
    assert_eq!(step["element"], json!("register"));
    assert_eq!(step["load"], json!({ "edge_time": 25, "enable": "0x1", "reset": false }));
    assert_eq!(step["reset"]["active"], json!("low"));
    assert_eq!(step["reset"]["kind"], json!("async"));
    assert_eq!(step["source"], json!({ "file": "trace_top.sv", "line": 19, "column": 18, "end_line": 19, "end_column": 27 }));

    // Switching scope: an unknown scope is refused with the candidates.
    let msg = e.set_scope("tb_trace.nope").unwrap_err();
    assert!(msg.contains("candidates: tb_trace.dut, tb_trace"), "{msg}");
    e.set_scope("tb_trace").unwrap();
    assert_eq!(parse(e.values(r#"["trace_top.a"]"#, 30).unwrap())[0]["waveform"], json!("tb_trace.a"));
}

#[test]
fn ambiguous_scope_waits_for_the_user() {
    let graph = json!({
        "schema": "circus-impl-graph/1", "top": "inv",
        "modules": { "inv": {
            "source": null,
            "ports": [
                { "name": "i", "dir": "in", "width": 8, "source": null },
                { "name": "o", "dir": "out", "width": 8, "source": null }
            ],
            "assignments": [{
                "id": "inv#1", "target": "o", "bits": null, "kind": "comb", "sources": ["i"],
                "rhs": { "op": "bnot", "args": [{ "sig": "i" }] }, "source": null
            }]
        }}
    });
    let graph: ImplGraph = serde_json::from_value(graph).unwrap();
    let mut e = Engine::new(&bundle(&graph)).unwrap();
    let opened = parse(e.open_waveform(fixture("two_duts.vcd"), "two_duts.vcd").unwrap());
    assert_eq!(opened["scope"], Value::Null);
    assert_eq!(opened["scopes"], json!(["tb.dut0", "tb.dut1"]));
    assert!(e.trace("inv.o", 0).unwrap_err().contains("no scope is set"));
    e.set_scope("tb.dut1").unwrap();
    let step = parse(e.trace("inv.o", 0).unwrap());
    assert_eq!(step["value"], json!("0xfe"));
    assert_eq!(step["inputs"], json!([{ "path": "inv.i", "time": 0, "value": "0x1" }]));
}
