use circus_elab::manifest::{parse_manifest, Value};
use circus_elab::{load_manifest, Error};
use std::path::{Path, PathBuf};

fn fixture(name: &str) -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/fixtures").join(name).join("circus.toml")
}

fn message(e: Error) -> String {
    match e {
        Error::Manifest { message, .. } => message,
        other => panic!("expected a manifest error, got {other}"),
    }
}

#[test]
fn loads_design_and_defaults() {
    let m = load_manifest(fixture("basic")).unwrap();
    assert_eq!(m.design.top, "basic");
    assert_eq!(m.source_files().unwrap(), vec!["rtl/basic.sv"]);
    assert_eq!(m.diagrams.paths, vec!["diagrams/*.drawio*"]);
    assert!(m.interfaces.paths.is_empty());
}

#[test]
fn loads_includes_defines_and_parameters() {
    let m = load_manifest(fixture("hier")).unwrap();
    assert_eq!(m.design.include_dirs, vec!["rtl/include"]);
    assert_eq!(m.design.defines.get("SECOND_STAGE"), Some(&Value::Int(1)));
    assert_eq!(m.design.parameters.get("WIDTH"), Some(&Value::Int(8)));
    assert_eq!(m.source_files().unwrap(), vec!["rtl/leaf.sv", "rtl/mid.sv", "rtl/top.sv"]);
    assert_eq!(m.include_dirs(), vec![m.root.join("rtl/include")]);
}

#[test]
fn values_print_as_slang_arguments() {
    assert_eq!(Value::Int(8).to_string(), "8");
    assert_eq!(Value::Bool(true).to_string(), "1");
    assert_eq!(Value::Str("4'hA".into()).to_string(), "4'hA");
}

#[test]
fn rejects_unknown_design_key_naming_legal_keys() {
    let text = "[design]\nsources = [\"rtl/*.sv\"]\ntop = \"t\"\nsrcs = []\n";
    let msg = message(parse_manifest(Path::new("circus.toml"), text).unwrap_err());
    assert!(msg.contains("srcs"), "{msg}");
    for legal in ["sources", "include_dirs", "defines", "top", "parameters"] {
        assert!(msg.contains(legal), "{legal} missing from: {msg}");
    }
}

#[test]
fn rejects_unknown_table_naming_legal_tables() {
    let text = "[design]\nsources = [\"rtl/*.sv\"]\ntop = \"t\"\n[waves]\nfile = \"a.vcd\"\n";
    let msg = message(parse_manifest(Path::new("circus.toml"), text).unwrap_err());
    assert!(msg.contains("waves"), "{msg}");
    for legal in ["design", "diagrams", "interfaces"] {
        assert!(msg.contains(legal), "{legal} missing from: {msg}");
    }
}

#[test]
fn rejects_unknown_diagrams_key() {
    let text = "[design]\nsources = [\"a.sv\"]\ntop = \"t\"\n[diagrams]\npath = []\n";
    let msg = message(parse_manifest(Path::new("circus.toml"), text).unwrap_err());
    assert!(msg.contains("path") && msg.contains("paths"), "{msg}");
}

#[test]
fn requires_top_and_sources() {
    let msg = message(parse_manifest(Path::new("circus.toml"), "[design]\nsources = [\"a.sv\"]\n").unwrap_err());
    assert!(msg.contains("top"), "{msg}");
    let text = "[design]\nsources = []\ntop = \"t\"\n";
    let msg = message(parse_manifest(Path::new("circus.toml"), text).unwrap_err());
    assert!(msg.contains("sources"), "{msg}");
}

#[test]
fn glob_matching_nothing_is_named() {
    let path = fixture("basic");
    let text = "[design]\nsources = [\"rtl/*.sv\", \"nope/*.v\"]\ntop = \"basic\"\n";
    let m = parse_manifest(&path, text).unwrap();
    let msg = message(m.source_files().unwrap_err());
    assert!(msg.contains("nope/*.v"), "{msg}");
}
