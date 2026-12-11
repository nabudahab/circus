//! End-to-end runs of the `circus` binary on a tiny project. Needs `slang` on PATH.

use std::path::{Path, PathBuf};
use std::process::{Command, Output};

/// Module `a` registers `y`; `top` wires it to `b.x` through `w`.
const RTL: &str = "module a (input logic clk, output logic [7:0] y);
  always_ff @(posedge clk) y <= y + 8'd1;
endmodule
module b (input logic clk, input logic [7:0] x);
endmodule
module top (input logic clk);
  logic [7:0] w;
  a u_a (.clk(clk), .y(w));
  b u_b (.clk(clk), .x(w));
endmodule
";

fn diagram(edge_rtl: &str, omit: &str) -> String {
    format!(
        r#"<mxfile><diagram id="t" name="top"><mxGraphModel><root>
<object label="" module="top" level="system" id="0"><mxCell/></object>
<mxCell id="1" parent="0"/>
<object label="A" kind="module" rtl="u_a" module="a" id="a"><mxCell vertex="1" parent="1"><mxGeometry x="0" y="0" width="80" height="40" as="geometry"/></mxCell></object>
<object label="B" kind="module" rtl="u_b" module="b" id="b"><mxCell vertex="1" parent="1"><mxGeometry x="200" y="0" width="80" height="40" as="geometry"/></mxCell></object>
<object label="clocks" kind="omit" rtl="{omit}" reason="derived" id="n"><mxCell vertex="1" parent="1"><mxGeometry x="0" y="100" width="80" height="40" as="geometry"/></mxCell></object>
<object label="" rtl="{edge_rtl}" id="e"><mxCell edge="1" parent="1" source="a" target="b"><mxGeometry relative="1" as="geometry"/></mxCell></object>
</root></mxGraphModel></diagram></mxfile>"#
    )
}

fn project(name: &str, edge_rtl: &str) -> PathBuf {
    project_omitting(name, edge_rtl, "clk")
}

fn project_omitting(name: &str, edge_rtl: &str, omit: &str) -> PathBuf {
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR")).join(name);
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(dir.join("diagrams")).unwrap();
    std::fs::create_dir_all(dir.join("rtl")).unwrap();
    std::fs::write(dir.join("circus.toml"), "[design]\nsources = [\"rtl/*.sv\"]\ntop = \"top\"\n").unwrap();
    std::fs::write(dir.join("rtl/top.sv"), RTL).unwrap();
    std::fs::write(dir.join("diagrams/top.drawio"), diagram(edge_rtl, omit)).unwrap();
    dir
}

fn circus(dir: &Path, args: &[&str]) -> Output {
    Command::new(env!("CARGO_BIN_EXE_circus"))
        .args(args)
        .current_dir(dir)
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
    // Scaffolding adds a reset beside the clock; the page omits both.
    let dir = project_omitting("scaffold", "u_a.y u_b.x", "clk rst_n");
    std::fs::remove_file(dir.join("rtl/top.sv")).unwrap();
    let o = circus(&dir, &["scaffold", "circus.toml", "--diagram", "top", "--out", "rtl"]);
    assert_eq!(o.status.code(), Some(0), "{}", text(&o));
    for f in ["a.sv", "b.sv", "top.sv", "tb_top.sv"] {
        assert!(dir.join("rtl").join(f).exists(), "{f}: {}", text(&o));
    }
    // The scaffolded design implements the page, so check reports nothing.
    let o = circus(&dir, &["check", "circus.toml"]);
    assert_eq!(o.status.code(), Some(0), "{}", text(&o));
    let o = circus(&dir, &["scaffold", "circus.toml", "--diagram", "top", "--out", "rtl"]);
    assert_eq!(o.status.code(), Some(2));
    // Refused either because the files exist or because the modules now do.
    assert!(text(&o).contains("exist"), "{}", text(&o));
}

#[test]
fn view_never_writes_over_an_input() {
    let dir = project("view_out", "u_a.y u_b.x");
    for out in ["rtl/top.sv", "circus.toml", "diagrams/top.drawio"] {
        let o = circus(&dir, &["view", "circus.toml", "--out", out]);
        assert_eq!(o.status.code(), Some(2), "{out}: {}", text(&o));
        assert!(text(&o).contains("is the input"), "{}", text(&o));
    }
    assert_eq!(std::fs::read_to_string(dir.join("rtl/top.sv")).unwrap(), RTL);
}
