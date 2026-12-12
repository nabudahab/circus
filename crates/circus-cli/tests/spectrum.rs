//! End-to-end runs on `examples/spectrum-soc`. Needs `slang`, `patch` and
//! Verilator 5.020 or newer on PATH; each simulation takes about ten seconds.

mod common;

use circus_core::trace::{Element, TraceStep};
use common::*;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::{Mutex, OnceLock};

const ITEMS: [&str; 5] = ["circus.toml", "rtl", "tb", "diagrams", "run.sh"];

fn copy(test: &str, bug: Option<&str>) -> PathBuf {
    common::copy("spectrum-soc", &ITEMS, test, bug)
}

/// Runs the testbench in the copy (`run.sh` builds and runs it there) and
/// returns its VCD.
fn simulate(dir: &Path) -> Vec<u8> {
    let out = Command::new("./run.sh").current_dir(dir).output().unwrap();
    let log = String::from_utf8_lossy(&out.stdout);
    assert!(log.contains("PASS tb_soc") || log.contains("FAIL tb_soc"), "{log}{}", String::from_utf8_lossy(&out.stderr));
    std::fs::read(dir.join("out/clean/tb_soc.vcd")).unwrap()
}

fn clean_run() -> &'static Mutex<Run> {
    static CLEAN: OnceLock<Mutex<Run>> = OnceLock::new();
    CLEAN.get_or_init(|| {
        let dir = copy("trace", None);
        let vcd = simulate(&dir);
        Mutex::new(Run::new(&dir, vcd))
    })
}

fn trace_bug(bug: &str, start: &str) -> Vec<TraceStep> {
    let dir = copy("trace", Some(bug));
    let vcd = simulate(&dir);
    let mut buggy = Run::new(&dir, vcd);
    let steps = walk(&mut buggy, &mut clean_run().lock().unwrap(), start, "soc.clk", Follow::FirstWrong);
    eprintln!("{bug}: {} steps from {start}\n{}", steps.len(), describe(&steps));
    steps
}

/// Asserts that the trace ends on `path`, of kind `element`, at the line of
/// `file` that holds `needle` (in the clean source, which the patch does not
/// shift).
fn ends_at(steps: &[TraceStep], path: &str, element: Element, file: &str, needle: &str) {
    let last = steps.last().unwrap();
    assert_eq!((last.path.as_str(), last.element), (path, element), "{}", describe(steps));
    let src = last.source.as_ref().unwrap();
    assert_eq!((src.file.as_str(), src.line), (file, line_of("spectrum-soc", file, needle)), "{}", describe(steps));
}

#[test]
fn clean_example_has_no_findings() {
    let (code, v) = check_json(&copy("clean", None));
    assert_eq!(findings(&v), vec![], "{v:#}");
    assert_eq!(code, 0);
    // Every edge between registers is compared, so no crossing check is
    // left not run (it was 6 entries on minisoc and 58 on spectrum when
    // ports and child registers had no clock). The edges that end at a page
    // port or a module's interface are compared on the parent's page.
    // gpio_in comes from outside the design: nothing says on which clock.
    let not_checked: Vec<_> = v["not_checked"].as_array().unwrap().iter().map(|n| (n["element"].as_str(), n["rule"].as_str())).collect();
    assert_eq!(not_checked, [(Some("e_gpio_in"), Some("crossing"))], "{v:#}");
    let not_applicable: Vec<&str> = v["not_applicable"]
        .as_array()
        .unwrap()
        .iter()
        .filter(|n| n["rule"] == "crossing")
        .flat_map(|n| n["elements"].as_array().unwrap().iter().map(|e| e.as_str().unwrap()))
        .collect();
    assert_eq!(not_applicable, ["e_dmem_wait", "e_ex_addr", "e_ex_store", "e_ex_wdata", "e_rdata", "e_gpio_out"], "{v:#}");
}

#[test]
fn structural_bugs_are_findings() {
    let expect: [(&str, Vec<(String, String)>); 5] = [
        ("forward-ex-disconnected", pairs(&[("unconnected", "e_ex_fwd_a")])),
        ("ex-reset-polarity", vec![]),
        ("decoder-targets-swapped", vec![]),
        ("and-or-swapped", vec![]),
        // With the bridge gone, the bus carries the core's clk values
        // combinationally to the GPIO registers on io_clk: crossing.
        (
            "cdc-bridge-bypassed",
            pairs(&[
                ("crossing", "e_dec_addr"),
                ("crossing", "e_dec_hit"),
                ("crossing", "e_dmem"),
                ("unbound", "bridge"),
                ("unbound", "n_clocks"),
                ("undrawn", "bus"),
                ("undrawn", "gpio"),
            ]),
        ),
    ];
    for (bug, want) in expect {
        let (code, v) = check_json(&copy("check", Some(bug)));
        assert_eq!(findings(&v), want, "{bug}: {v:#}");
        assert_eq!(code, i32::from(!want.is_empty()), "{bug}");
    }
}

#[test]
fn forward_ex_trace_reaches_the_forwarding_mux() {
    let steps = trace_bug("forward-ex-disconnected", "soc.gpio_out");
    ends_at(&steps, "soc.u_core.fwd_a", Element::Comb, "rtl/core.sv", "fwd_a =");
    // The select `fwd_grant[0][1]` is known, so the step names the arm it
    // picks (the register file value) and marks the select in the text.
    let last = steps.last().unwrap();
    assert_eq!((last.unresolved, last.candidates.len()), (None, 0), "{last:#?}");
    assert!(last.assignment.is_some(), "{last:#?}");
    assert_eq!(last.inputs.iter().map(|i| i.path.as_str()).collect::<Vec<_>>(), ["soc.u_core.fwd_grant", "soc.u_core.rs1_val"]);
    let guards: Vec<_> = last.branch.iter().map(|b| (b.expr.as_str(), b.value.as_str(), b.taken)).collect();
    assert_eq!(guards, [("fwd_grant[0][1]", "0x0", false)]);
    let line = "    assign fwd_a = fwd_grant[0][1] ? wb_result : rs1_val;";
    let (at, span) = (last.branch[0].source.as_ref().unwrap(), last.span.as_ref().unwrap());
    let cut = |s: &circus_core::trace::SourceRef| &line[s.column.unwrap() as usize - 1..s.end_column.unwrap() as usize - 1];
    assert_eq!((at.line, cut(at), cut(span)), (last.source.as_ref().unwrap().line, "fwd_grant[0][1]", "rs1_val"));
}

#[test]
fn ex_reset_polarity_trace_reaches_the_reset_connection() {
    let steps = trace_bug("ex-reset-polarity", "soc.gpio_out");
    // A port step names the connection's own line (the one the patch
    // changes), not the instance header.
    ends_at(&steps, "soc.u_core.u_ex.n_rst", Element::Port, "rtl/core.sv", ".n_rst(rst_n), .load_enable(issue)");
}

#[test]
fn and_or_trace_reaches_the_decode_line() {
    let steps = trace_bug("and-or-swapped", "soc.u_core.wb_result");
    ends_at(&steps, "soc.u_core.alu_op", Element::Comb, "rtl/core.sv", "4'h3: begin alu_op");
}

#[test]
fn decoder_trace_reaches_the_window_offset() {
    let steps = trace_bug("decoder-targets-swapped", "soc.u_core.wb_result");
    // The offset subtracts a BASE from the right address: the wrong BASE comes
    // from u_dec's parameters.
    let path = "soc.u_dec.window[0].enabled_window.offset";
    let file = "rtl/spectrum/interconnect/address_decoder/rtl/address_decoder.sv";
    ends_at(&steps, path, Element::Comb, file, "- BASE;");
    let inputs: Vec<&str> = steps.last().unwrap().inputs.iter().map(|i| i.path.as_str()).collect();
    assert_eq!(inputs, ["soc.u_dec.address"]);
}
