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
    Command::new(env!("CARGO_BIN_EXE_circus")).args(args).current_dir(dir).output().unwrap()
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
    assert_eq!(v["schema"], "circus-check/2");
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

/// A project whose RTL includes `rtl/inc/defs.svh` and which reads an
/// interface type file, with a symbolic and a hard link to the RTL.
fn guarded_project(name: &str) -> PathBuf {
    let dir = project(name, "u_a.y u_b.x");
    std::fs::create_dir_all(dir.join("rtl/inc")).unwrap();
    std::fs::write(dir.join("rtl/inc/defs.svh"), "`define W 8\n").unwrap();
    std::fs::write(dir.join("rtl/top.sv"), format!("`include \"defs.svh\"\n{RTL}")).unwrap();
    std::fs::write(dir.join("types.toml"), "").unwrap();
    std::fs::write(
        dir.join("circus.toml"),
        "[design]\nsources = [\"rtl/*.sv\"]\ninclude_dirs = [\"rtl/inc\"]\ntop = \"top\"\n[interfaces]\npaths = [\"types.toml\"]\n",
    )
    .unwrap();
    #[cfg(unix)]
    std::os::unix::fs::symlink(dir.join("rtl/top.sv"), dir.join("alias.sv")).unwrap();
    std::fs::hard_link(dir.join("rtl/top.sv"), dir.join("hard.sv")).unwrap();
    dir
}

/// `--out` naming any input, directly or through a link, is refused with
/// exit status 2 and leaves every input byte unchanged.
#[test]
fn check_and_view_never_write_over_an_input() {
    let dir = guarded_project("guard_out");
    let read = |f: &str| std::fs::read(dir.join(f)).unwrap();
    let files = ["circus.toml", "rtl/top.sv", "rtl/inc/defs.svh", "diagrams/top.drawio", "types.toml"];
    let before: Vec<Vec<u8>> = files.iter().map(|f| read(f)).collect();
    let mut outs: Vec<&str> = files.to_vec();
    outs.push("hard.sv");
    if cfg!(unix) {
        outs.push("alias.sv");
    }
    for verb in ["check", "view"] {
        for out in &outs {
            let o = circus(&dir, &[verb, "circus.toml", "--out", out]);
            assert_eq!(o.status.code(), Some(2), "{verb} --out {out}: {}", text(&o));
            assert!(text(&o).contains("is the input"), "{verb} --out {out}: {}", text(&o));
        }
    }
    let after: Vec<Vec<u8>> = files.iter().map(|f| read(f)).collect();
    assert_eq!(before, after);
    // A new file is written.
    let o = circus(&dir, &["check", "circus.toml", "--out", "report.txt"]);
    assert_eq!(o.status.code(), Some(0), "{}", text(&o));
    assert!(std::fs::read_to_string(dir.join("report.txt")).unwrap().contains("0 findings on 1 page"));
}

/// The elaborator names the files it read, so a header that only a macro
/// names, and that holds nothing but macros, is an input too. So are the
/// files the page is built from.
#[test]
fn a_header_named_by_a_macro_is_never_overwritten() {
    let dir = project("guard_macro", "u_a.y u_b.x");
    std::fs::create_dir_all(dir.join("inc")).unwrap();
    const HEADER: &str = "`define STEP 8'd1\n";
    let reset = || std::fs::write(dir.join("inc/defs.svh"), HEADER).unwrap();
    reset();
    let rtl = RTL.replace("8'd1", "`STEP");
    std::fs::write(dir.join("rtl/top.sv"), format!("`define HDR \"defs.svh\"\n`include `HDR\n{rtl}")).unwrap();
    std::fs::write(dir.join("circus.toml"), "[design]\nsources = [\"rtl/*.sv\"]\ninclude_dirs = [\"inc\"]\ntop = \"top\"\n").unwrap();
    let mut outs = vec!["inc/defs.svh", "hard.svh"];
    std::fs::hard_link(dir.join("inc/defs.svh"), dir.join("hard.svh")).unwrap();
    #[cfg(unix)]
    {
        std::os::unix::fs::symlink("inc/defs.svh", dir.join("alias.svh")).unwrap();
        outs.push("alias.svh");
    }
    for verb in ["check", "view"] {
        for out in &outs {
            let o = circus(&dir, &[verb, "circus.toml", "--out", out]);
            assert_eq!(o.status.code(), Some(2), "{verb} --out {out}: {}", text(&o));
            assert!(text(&o).contains("is the input"), "{verb} --out {out}: {}", text(&o));
            assert_eq!(std::fs::read_to_string(dir.join("inc/defs.svh")).unwrap(), HEADER, "{verb} --out {out}");
        }
    }
    // A file the design does not read is written.
    let o = circus(&dir, &["check", "circus.toml", "--out", "inc/other.svh"]);
    assert_eq!(o.status.code(), Some(0), "{}", text(&o));

    // The viewer's parts.
    let dist = dir.join("dist");
    std::fs::create_dir_all(&dist).unwrap();
    for f in ["template.html", "circus_wasm_bg.wasm", "circus_wasm.js"] {
        std::fs::write(dist.join(f), "@@CIRCUS_BUNDLE@@@@CIRCUS_WAVE@@@@CIRCUS_WASM@@@@CIRCUS_GLUE@@").unwrap();
    }
    let view = |out: &str| {
        let mut c = Command::new(env!("CARGO_BIN_EXE_circus"));
        c.args(["view", "circus.toml", "--out", out]).current_dir(&dir).env("CIRCUS_VIEW_DIST", &dist).output().unwrap()
    };
    for f in ["template.html", "circus_wasm_bg.wasm", "circus_wasm.js"] {
        let o = view(&format!("dist/{f}"));
        assert_eq!(o.status.code(), Some(2), "{f}: {}", text(&o));
    }
    let o = view("page.html");
    assert_eq!(o.status.code(), Some(0), "{}", text(&o));
}

/// A project with nothing to compare is an input error, never a clean report.
#[test]
fn check_without_a_diagram_is_an_error() {
    // A mistyped pattern.
    let dir = project("no_diagram_glob", "u_a.y u_b.x");
    std::fs::write(
        dir.join("circus.toml"),
        "[design]\nsources = [\"rtl/*.sv\"]\ntop = \"top\"\n[diagrams]\npaths = [\"diagram/*.drawio\"]\n",
    )
    .unwrap();
    for verb in ["check", "view"] {
        let o = circus(&dir, &[verb, "circus.toml", "--out", "x.out"]);
        assert_eq!(o.status.code(), Some(2), "{verb}: {}", text(&o));
        assert!(text(&o).contains("\"diagram/*.drawio\" matches no file"), "{verb}: {}", text(&o));
    }
    // Files that hold no page with Circus data.
    let dir = project("no_diagram_page", "u_a.y u_b.x");
    std::fs::write(
        dir.join("diagrams/top.drawio"),
        r#"<mxfile><diagram id="a" name="notes"><mxGraphModel><root><mxCell id="0"/><mxCell id="1" parent="0"/></root></mxGraphModel></diagram></mxfile>"#,
    )
    .unwrap();
    let o = circus(&dir, &["check", "circus.toml"]);
    assert_eq!(o.status.code(), Some(2), "{}", text(&o));
    assert!(text(&o).contains("no diagram page with Circus data"), "{}", text(&o));
    // A malformed file is an error too.
    std::fs::write(dir.join("diagrams/top.drawio"), r#"<mxfile><diagram id="a" name="top"></diagram></mxfile>"#).unwrap();
    let o = circus(&dir, &["check", "circus.toml"]);
    assert_eq!(o.status.code(), Some(2), "{}", text(&o));
    assert!(text(&o).contains("compressed content"), "{}", text(&o));
}

/// The interface fixture of circus-elab: `producer u_p` and `consumer u_c`
/// joined by a `stream_if` interface instance.
fn iface_project(name: &str, interfaces: Option<&str>) -> PathBuf {
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR")).join(name);
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(dir.join("diagrams")).unwrap();
    let rtl = Path::new(env!("CARGO_MANIFEST_DIR")).join("../circus-elab/tests/fixtures/iface/rtl");
    let mut toml = format!("[design]\nsources = [\"{}/*.sv\"]\ntop = \"top\"\n", rtl.display());
    if let Some(text) = interfaces {
        std::fs::write(dir.join("stream.toml"), text).unwrap();
        toml.push_str("[interfaces]\npaths = [\"stream.toml\"]\n");
    }
    std::fs::write(dir.join("circus.toml"), toml).unwrap();
    let page = r#"<mxfile><diagram id="t" name="top"><mxGraphModel><root>
<object label="" module="top" level="system" id="0"><mxCell/></object>
<mxCell id="1" parent="0"/>
<object label="P" kind="module" rtl="u_p" module="producer" id="p"><mxCell vertex="1" parent="1"><mxGeometry x="0" y="0" width="80" height="40" as="geometry"/></mxCell></object>
<object label="C" kind="module" rtl="u_c" module="consumer" id="c"><mxCell vertex="1" parent="1"><mxGeometry x="200" y="0" width="80" height="40" as="geometry"/></mxCell></object>
<object label="last" kind="port" rtl="last" id="l"><mxCell vertex="1" parent="1"><mxGeometry x="400" y="0" width="80" height="40" as="geometry"/></mxCell></object>
<object label="clocks" kind="omit" rtl="clk rst_n" reason="derived" id="n"><mxCell vertex="1" parent="1"><mxGeometry x="0" y="100" width="80" height="40" as="geometry"/></mxCell></object>
<object label="" rtl="u_p.out u_c.in" id="e"><mxCell edge="1" parent="1" source="p" target="c"><mxGeometry relative="1" as="geometry"/></mxCell></object>
<object label="" rtl="u_c.last last" id="e2"><mxCell edge="1" parent="1" source="c" target="l"><mxGeometry relative="1" as="geometry"/></mxCell></object>
</root></mxGraphModel></diagram></mxfile>"#;
    std::fs::write(dir.join("diagrams/top.drawio"), page).unwrap();
    dir
}

#[test]
fn interface_port_edge_binds_its_members() {
    const STREAM: &str = r#"
[[interface]]
name = "stream"
clock = "clk"
reset = "rst_n"
reset_active = "low"
signal = [
  { name = "valid", role = "valid", dir = "out", width = 1 },
  { name = "ready", role = "ready", dir = "in", width = 1 },
  { name = "data", role = "data", dir = "out", width = 8 },
]

[[bundle]]
module = "producer"
name = "out"
interface = "stream"
side = "initiator"

[[bundle]]
module = "consumer"
name = "in"
interface = "stream"
side = "target"
"#;
    for (name, types) in [("iface_plain", None), ("iface_declared", Some(STREAM))] {
        let dir = iface_project(name, types);
        let o = circus(&dir, &["check", "circus.toml", "--format", "json"]);
        let v: serde_json::Value = serde_json::from_slice(&o.stdout).unwrap_or_else(|_| panic!("{name}: {}", text(&o)));
        assert_eq!(v["findings"], serde_json::json!([]), "{name}: {v:#}");
        let e = &v["bindings"]["diagrams/top.drawio#top"]["edges"]["e"];
        assert!(e["pairs"].as_array().unwrap().contains(&serde_json::json!(["u_p.out.valid", "u_c.in.valid"])), "{name}: {e:#}");
    }
}

#[test]
fn version_and_help_name_exit_status_and_page_keys() {
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR"));
    let o = circus(dir, &["--version"]);
    assert_eq!(o.status.code(), Some(0));
    assert_eq!(text(&o).trim(), format!("circus {}", env!("CARGO_PKG_VERSION")));
    let o = circus(dir, &["check", "--help"]);
    let help = text(&o);
    assert!(help.contains("Exit status: 0 no findings; 1 at least one finding; 2 an input error"), "{help}");
    assert!(help.contains("FILE#PAGE with FILE relative to the manifest"), "{help}");
    assert!(help.contains("not checked"), "{help}");
}

/// A text page drawn with no Edit Data: a counter streams to a checker.
const TEXT_PAGE: &str = r#"<mxfile><diagram id="p" name="pipe"><mxGraphModel><root><mxCell id="0"/><mxCell id="1" parent="0"/>
<mxCell id="i" value="interface stream&lt;br&gt;out valid&lt;br&gt;in ready&lt;br&gt;out logic [7:0] data" style="html=1;" vertex="1" parent="1"><mxGeometry x="0" y="200" width="200" height="80" as="geometry"/></mxCell>
<mxCell id="p" value="module producer" style="html=1;" vertex="1" parent="1"><mxGeometry x="0" y="0" width="120" height="80" as="geometry"/></mxCell>
<mxCell id="c" value="module consumer" style="html=1;" vertex="1" parent="1"><mxGeometry x="300" y="0" width="120" height="80" as="geometry"/></mxCell>
<mxCell id="o" value="output logic [7:0] total" style="html=1;" vertex="1" parent="1"><mxGeometry x="600" y="20" width="160" height="40" as="geometry"/></mxCell>
<mxCell id="e1" value="stream bytes" style="html=1;" edge="1" parent="1" source="p" target="c"><mxGeometry relative="1" as="geometry"/></mxCell>
<mxCell id="e2" value="" style="html=1;" edge="1" parent="1" source="c" target="o"><mxGeometry relative="1" as="geometry"/></mxCell>
</root></mxGraphModel></diagram></mxfile>"#;

fn text_project(name: &str) -> PathBuf {
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR")).join(name);
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(dir.join("diagrams")).unwrap();
    std::fs::write(dir.join("circus.toml"), "[design]\nsources = [\"rtl/*.sv\"]\ntop = \"pipe\"\n").unwrap();
    std::fs::write(dir.join("diagrams/pipe.drawio"), TEXT_PAGE).unwrap();
    let o = circus(&dir, &["scaffold", "circus.toml", "--diagram", "pipe", "--out", "rtl"]);
    assert_eq!(o.status.code(), Some(0), "{}", text(&o));
    dir
}

/// Replaces a scaffolded module's empty body.
fn fill_body(dir: &Path, module: &str, body: &str) {
    let path = dir.join(format!("rtl/{module}.sv"));
    let sv = std::fs::read_to_string(&path).unwrap();
    assert!(sv.contains(");\n\nendmodule"), "{sv}");
    std::fs::write(&path, sv.replace(");\n\nendmodule", &format!(");\n{body}\nendmodule"))).unwrap();
}

#[test]
fn a_text_page_scaffolds_and_checks() {
    let dir = text_project("text_page");
    let o = circus(&dir, &["check", "circus.toml"]);
    assert_eq!(o.status.code(), Some(0), "{}", text(&o));
    // The RTL drifts from the width the diagram states.
    let path = dir.join("rtl/consumer.sv");
    let sv = std::fs::read_to_string(&path).unwrap().replace("output logic [7:0] total", "output logic [3:0] total");
    std::fs::write(&path, sv).unwrap();
    let o = circus(&dir, &["check", "circus.toml"]);
    assert_eq!(o.status.code(), Some(1), "{}", text(&o));
    assert!(text(&o).contains("u_consumer.total is 4 bits, but the diagram declares total as 8"), "{}", text(&o));
}

/// Draw, scaffold, fill in, run: the page holds the run. Needs Verilator.
#[test]
fn run_simulates_and_writes_the_view() {
    let dir = text_project("run");
    fill_body(
        &dir,
        "producer",
        "  assign bytes.valid = 1'b1;\n  always_ff @(posedge clk or negedge rst_n)\n    if (!rst_n) bytes.data <= 8'd1;\n    else if (bytes.ready) bytes.data <= bytes.data + 8'd1;",
    );
    fill_body(
        &dir,
        "consumer",
        "  assign bytes.ready = 1'b1;\n  always_ff @(posedge clk or negedge rst_n)\n    if (!rst_n) total <= 8'd0;\n    else if (bytes.valid) total <= total + bytes.data;",
    );
    // The page is assembled from stand-ins, so this test needs no view build.
    let dist = dir.join("dist");
    std::fs::create_dir_all(&dist).unwrap();
    std::fs::write(dist.join("template.html"), "@@CIRCUS_BUNDLE@@\n@@CIRCUS_WAVE@@\n@@CIRCUS_WASM@@\n@@CIRCUS_GLUE@@").unwrap();
    std::fs::write(dist.join("circus_wasm_bg.wasm"), "w").unwrap();
    std::fs::write(dist.join("circus_wasm.js"), "g").unwrap();
    let run = |args: &[&str]| {
        let args = [&["run", "circus.toml"], args].concat();
        Command::new(env!("CARGO_BIN_EXE_circus")).args(args).current_dir(&dir).env("CIRCUS_VIEW_DIST", &dist).output().unwrap()
    };
    let o = run(&[]);
    assert_eq!(o.status.code(), Some(0), "{}", text(&o));
    let page = std::fs::read_to_string(dir.join("build/run/view.html")).unwrap();
    assert!(page.contains("\"name\":\"tb_pipe.vcd\""), "the page embeds the run");

    // A testbench that ends in $fatal still gets its page, and exit status 1.
    let tb = dir.join("rtl/tb_pipe.sv");
    let good = std::fs::read_to_string(&tb).unwrap();
    std::fs::write(&tb, good.replace("    $finish;", "    $fatal(1, \"wrong\");")).unwrap();
    std::fs::remove_file(dir.join("build/run/view.html")).unwrap();
    let o = run(&[]);
    assert_eq!(o.status.code(), Some(1), "{}", text(&o));
    assert!(dir.join("build/run/view.html").exists());

    // No waveform from this run: an error, never the last run's waveform.
    std::fs::write(&tb, good.replace("$dumpvars(0, tb_pipe);", "").replace("$dumpfile(\"tb_pipe.vcd\");", "")).unwrap();
    let o = run(&[]);
    assert_eq!(o.status.code(), Some(2), "{}", text(&o));
    assert!(text(&o).contains("wrote no waveform"), "{}", text(&o));

    let o = run(&["--bench", "nope"]);
    assert_eq!(o.status.code(), Some(2));
    assert!(text(&o).contains("could not build testbench nope"), "{}", text(&o));
}

/// The shipped text-only example agrees with the RTL filled in from it.
#[test]
fn the_pipe_example_checks_clean() {
    let dir = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../examples/pipe");
    let o = circus(&dir, &["check", "circus.toml"]);
    assert_eq!(o.status.code(), Some(0), "{}", text(&o));
    assert!(text(&o).contains("0 findings on 1 page"), "{}", text(&o));
}

/// A text page with no `interface` box uses an interface defined in `rtl/stream.sv`,
/// including custom modport names; scaffold does not overwrite or generate `stream.sv`,
/// writes `stream.source`/`stream.sink` ports, and `check` reports 0 findings.
#[test]
fn sv_defined_interface_scaffolds_and_checks() {
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR")).join("sv_iface_page");
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(dir.join("diagrams")).unwrap();
    std::fs::create_dir_all(dir.join("rtl")).unwrap();
    std::fs::write(dir.join("circus.toml"), "[design]\nsources = [\"rtl/*.sv\"]\ntop = \"pipe\"\n").unwrap();
    const SV_STREAM: &str = "\
`timescale 1ns/1ps
interface stream (input logic clk, input logic rst_n);
  logic valid;
  logic ready;
  logic [7:0] data;
  modport source (input clk, rst_n, output valid, input ready, output data);
  modport sink (input clk, rst_n, input valid, output ready, input data);
endinterface
";
    std::fs::write(dir.join("rtl/stream.sv"), SV_STREAM).unwrap();
    let page_without_iface = r#"<mxfile><diagram id="p" name="pipe"><mxGraphModel><root><mxCell id="0"/><mxCell id="1" parent="0"/>
<mxCell id="p" value="module producer" style="html=1;" vertex="1" parent="1"><mxGeometry x="0" y="0" width="120" height="80" as="geometry"/></mxCell>
<mxCell id="c" value="module consumer" style="html=1;" vertex="1" parent="1"><mxGeometry x="300" y="0" width="120" height="80" as="geometry"/></mxCell>
<mxCell id="o" value="output logic [7:0] total" style="html=1;" vertex="1" parent="1"><mxGeometry x="600" y="20" width="160" height="40" as="geometry"/></mxCell>
<mxCell id="e1" value="stream out -&gt; in" style="html=1;" edge="1" parent="1" source="p" target="c"><mxGeometry relative="1" as="geometry"/></mxCell>
<mxCell id="e2" value="" style="html=1;" edge="1" parent="1" source="c" target="o"><mxGeometry relative="1" as="geometry"/></mxCell>
</root></mxGraphModel></diagram></mxfile>"#;
    std::fs::write(dir.join("diagrams/pipe.drawio"), page_without_iface).unwrap();

    let o = circus(&dir, &["scaffold", "circus.toml", "--diagram", "pipe", "--out", "rtl"]);
    assert_eq!(o.status.code(), Some(0), "{}", text(&o));
    let out = text(&o);
    assert!(!out.contains("rtl/stream.sv"), "scaffold must not write existing SV interface:\n{out}");
    assert_eq!(std::fs::read_to_string(dir.join("rtl/stream.sv")).unwrap(), SV_STREAM);
    let prod = std::fs::read_to_string(dir.join("rtl/producer.sv")).unwrap();
    let cons = std::fs::read_to_string(dir.join("rtl/consumer.sv")).unwrap();
    assert!(prod.contains("stream.source out"), "{prod}");
    assert!(cons.contains("stream.sink in"), "{cons}");

    let o = circus(&dir, &["check", "circus.toml"]);
    assert_eq!(o.status.code(), Some(0), "{}", text(&o));
    assert!(text(&o).contains("0 findings on 1 page"), "{}", text(&o));
}

/// Conflicts and out-of-subset SV interfaces report clear errors naming both places.
#[test]
fn sv_interface_conflicts_and_out_of_subset_errors() {
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR")).join("sv_iface_conflict");
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(dir.join("diagrams")).unwrap();
    std::fs::create_dir_all(dir.join("rtl")).unwrap();
    std::fs::write(dir.join("circus.toml"), "[design]\nsources = [\"rtl/*.sv\"]\ntop = \"pipe\"\n").unwrap();
    // Same interface name as TEXT_PAGE (`stream`), but 16-bit data instead of 8-bit.
    std::fs::write(
        dir.join("rtl/stream.sv"),
        "interface stream (input logic clk, input logic rst_n);\n  logic valid;\n  logic ready;\n  logic [15:0] data;\n  modport initiator (input clk, rst_n, output valid, input ready, output data);\n  modport target (input clk, rst_n, input valid, output ready, input data);\nendinterface\n",
    )
    .unwrap();
    std::fs::write(dir.join("diagrams/pipe.drawio"), TEXT_PAGE).unwrap();
    let o = circus(&dir, &["check", "circus.toml"]);
    assert_eq!(o.status.code(), Some(2), "{}", text(&o));
    let msg = text(&o);
    assert!(msg.contains("diagrams/pipe.drawio#pipe") && msg.contains("rtl/stream.sv") && msg.contains("differently"), "{msg}");

    // Out-of-subset SV interface named by a diagram without an interface box.
    std::fs::write(
        dir.join("rtl/stream.sv"),
        "interface stream #(parameter int W = 8) (input logic clk, input logic rst_n);\n  logic [W-1:0] data;\n  modport initiator (input clk, rst_n, output data);\n  modport target (input clk, rst_n, input data);\nendinterface\n",
    )
    .unwrap();
    let page_no_box = TEXT_PAGE.replace(
        "<mxCell id=\"i\" value=\"interface stream&lt;br&gt;out valid&lt;br&gt;in ready&lt;br&gt;out logic [7:0] data\" style=\"html=1;\" vertex=\"1\" parent=\"1\"><mxGeometry x=\"0\" y=\"200\" width=\"200\" height=\"80\" as=\"geometry\"/></mxCell>",
        "",
    );
    std::fs::write(dir.join("diagrams/pipe.drawio"), page_no_box).unwrap();
    let o = circus(&dir, &["check", "circus.toml"]);
    assert_eq!(o.status.code(), Some(2), "{}", text(&o));
    let msg = text(&o);
    assert!(msg.contains("rtl/stream.sv") && msg.contains("outside the editable subset") && msg.contains("parameters"), "{msg}");
}
