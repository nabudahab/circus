//! End-to-end runs of the `circus` binary on a tiny project. The elaborator
//! stand-in reads the graph from CIRCUS_IMPL_GRAPH.

use std::path::{Path, PathBuf};
use std::process::{Command, Output};

const GRAPH: &str = r#"{
  "schema": "circus-impl-graph/1", "top": "top", "files": {},
  "modules": {
    "a": { "source": null,
      "ports": [ {"name": "clk", "dir": "in", "width": 1, "source": null}, {"name": "y", "dir": "out", "width": 8, "source": null} ],
      "registers": [ {"signal": "y", "clock": "clk", "edge": "pos", "reset": null, "source": null} ],
      "assignments": [ {"id": "a#1", "target": "y", "bits": null, "kind": "seq", "sources": ["y"], "rhs": {"sig": "y"}, "source": null} ] },
    "b": { "source": null,
      "ports": [ {"name": "clk", "dir": "in", "width": 1, "source": null}, {"name": "x", "dir": "in", "width": 8, "source": null} ] },
    "top": { "source": null,
      "ports": [ {"name": "clk", "dir": "in", "width": 1, "source": null} ],
      "signals": [ {"name": "w", "width": 8, "source": null} ],
      "instances": [
        {"name": "u_a", "module": "a", "connections": [ {"port": "clk", "expr": null, "sources": ["clk"]}, {"port": "y", "expr": null, "sources": ["w"]} ], "source": null},
        {"name": "u_b", "module": "b", "connections": [ {"port": "clk", "expr": null, "sources": ["clk"]}, {"port": "x", "expr": null, "sources": ["w"]} ], "source": null}
      ] }
  }
}"#;

fn diagram(edge_rtl: &str) -> String {
    format!(
        r#"<mxfile><diagram id="t" name="top"><mxGraphModel><root>
<object label="" module="top" level="system" id="0"><mxCell/></object>
<mxCell id="1" parent="0"/>
<object label="A" kind="module" rtl="u_a" module="a" id="a"><mxCell vertex="1" parent="1"><mxGeometry x="0" y="0" width="80" height="40" as="geometry"/></mxCell></object>
<object label="B" kind="module" rtl="u_b" module="b" id="b"><mxCell vertex="1" parent="1"><mxGeometry x="200" y="0" width="80" height="40" as="geometry"/></mxCell></object>
<object label="clocks" kind="omit" rtl="clk" reason="derived" id="n"><mxCell vertex="1" parent="1"><mxGeometry x="0" y="100" width="80" height="40" as="geometry"/></mxCell></object>
<object label="" rtl="{edge_rtl}" id="e"><mxCell edge="1" parent="1" source="a" target="b"><mxGeometry relative="1" as="geometry"/></mxCell></object>
</root></mxGraphModel></diagram></mxfile>"#
    )
}

fn project(name: &str, edge_rtl: &str) -> PathBuf {
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR")).join(name);
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(dir.join("diagrams")).unwrap();
    std::fs::write(dir.join("circus.toml"), "[design]\nsources = [\"rtl/*.sv\"]\ntop = \"top\"\n").unwrap();
    std::fs::write(dir.join("graph.json"), GRAPH).unwrap();
    std::fs::write(dir.join("diagrams/top.drawio"), diagram(edge_rtl)).unwrap();
    dir
}

fn circus(dir: &Path, args: &[&str]) -> Output {
    Command::new(env!("CARGO_BIN_EXE_circus"))
        .args(args)
        .current_dir(dir)
        .env("CIRCUS_IMPL_GRAPH", dir.join("graph.json"))
        .output()
        .unwrap()
}

fn text(o: &Output) -> String {
    format!("{}{}", String::from_utf8_lossy(&o.stdout), String::from_utf8_lossy(&o.stderr))
}

#[test]
fn check_exit_status_and_formats() {
    let dir = project("check", "u_a.y u_b.x");
    let o = circus(&dir, &["check", "circus.toml"]);
    assert_eq!(o.status.code(), Some(0), "{}", text(&o));
    assert!(text(&o).contains("0 findings on 1 page"), "{}", text(&o));

    let dir = project("check_bad", "u_a.y u_b.z");
    let o = circus(&dir, &["check", "circus.toml", "--format", "json"]);
    assert_eq!(o.status.code(), Some(1), "{}", text(&o));
    let v: serde_json::Value = serde_json::from_slice(&o.stdout).unwrap();
    assert_eq!(v["schema"], "circus-check/1");
    let findings = v["findings"].as_array().unwrap();
    assert!(findings.iter().any(|f| f["rule"] == "unbound" && f["element"] == "e"), "{findings:?}");

    let o = circus(&dir, &["check", "circus.toml", "--diagram", "nope"]);
    assert_eq!(o.status.code(), Some(2));
    assert!(text(&o).contains("no diagram named nope; diagrams: diagrams/top.drawio#top"), "{}", text(&o));
}

#[test]
fn draft_writes_once() {
    let dir = project("draft", "u_a.y u_b.x");
    let o = circus(&dir, &["draft", "circus.toml", "--module", "top", "--level", "system", "--out", "diagrams/new.drawio"]);
    assert_eq!(o.status.code(), Some(0), "{}", text(&o));
    let drawn = std::fs::read_to_string(dir.join("diagrams/new.drawio")).unwrap();
    assert!(drawn.contains("rtl=\"u_a.y u_b.x\""), "{drawn}");
    // Both pages bind the same RTL, so check stays clean with the draft beside the original.
    let o = circus(&dir, &["check", "circus.toml"]);
    assert_eq!(o.status.code(), Some(0), "{}", text(&o));
    let o = circus(&dir, &["draft", "circus.toml", "--module", "top", "--level", "system", "--out", "diagrams/new.drawio"]);
    assert_eq!(o.status.code(), Some(2));
    assert!(text(&o).contains("exists; draft writes only new files"), "{}", text(&o));
    let o = circus(&dir, &["draft", "circus.toml", "--module", "top", "--level", "system", "--wave", "x.vcd"]);
    assert!(text(&o).contains("reads no waveform"), "{}", text(&o));
}

#[test]
fn scaffold_writes_once() {
    let dir = project("scaffold", "u_a.y u_b.x");
    let o = circus(&dir, &["scaffold", "circus.toml", "--diagram", "top", "--out", "rtl"]);
    assert_eq!(o.status.code(), Some(0), "{}", text(&o));
    for f in ["a.sv", "b.sv", "top.sv", "tb_top.sv"] {
        assert!(dir.join("rtl").join(f).exists(), "{f}: {}", text(&o));
    }
    let o = circus(&dir, &["scaffold", "circus.toml", "--diagram", "top", "--out", "rtl"]);
    assert_eq!(o.status.code(), Some(2));
    // Refused either because the files exist or because the modules now do.
    assert!(text(&o).contains("exist"), "{}", text(&o));
}
