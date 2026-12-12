//! End-to-end runs on `examples/minisoc`: the clean design and each seeded
//! bug. Needs `slang`, `patch` and Icarus Verilog (`iverilog`, `vvp`) on PATH.
//! Each bug is applied to a copy of the example, which is checked with the
//! `circus` binary, simulated and traced (see `common`).

mod common;

use circus_core::trace::{Element, TraceStep};
use common::*;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::{Mutex, OnceLock};

const BUGS: [&str; 5] = ["alu-op", "reset-polarity", "missing-bypass", "swapped-bundle", "no-sync"];
const ITEMS: [&str; 4] = ["circus.toml", "rtl", "tb", "diagrams"];

fn copy(test: &str, bug: Option<&str>) -> PathBuf {
    common::copy("minisoc", &ITEMS, test, bug)
}

/// Simulates the copy and returns the testbench's `gpio_out observed:` line and the waveform.
fn simulate(dir: &Path) -> (String, Vec<u8>) {
    let mut sources: Vec<PathBuf> = std::fs::read_dir(dir.join("rtl")).unwrap().map(|e| e.unwrap().path()).collect();
    sources.sort();
    run(Command::new("iverilog").args(["-g2012", "-o", "sim.vvp"]).args(&sources).arg("tb/tb_soc.sv").current_dir(dir));
    let out = run(Command::new("vvp").args(["-n", "sim.vvp"]).current_dir(dir));
    let log = String::from_utf8_lossy(&out.stdout).into_owned();
    let observed = log.lines().find(|l| l.starts_with("gpio_out observed:")).unwrap_or("").to_string();
    (observed, std::fs::read(dir.join("run.vcd")).unwrap())
}

#[test]
fn clean_example_has_no_findings() {
    let (code, v) = check_json(&copy("check", None));
    assert_eq!(findings(&v), vec![], "{v:#}");
    assert_eq!(code, 0);
    // Every edge between registers is compared, so no crossing check is
    // left not run (it was 6 entries on minisoc and 58 on spectrum when
    // ports and child registers had no clock). The edges that end at a page
    // port or a module's interface are compared on the parent's page.
    assert!(v["not_checked"].as_array().unwrap().is_empty(), "{v:#}");
    let not_applicable: Vec<&str> = v["not_applicable"]
        .as_array()
        .unwrap()
        .iter()
        .filter(|n| n["rule"] == "crossing")
        .flat_map(|n| n["elements"].as_array().unwrap().iter().map(|e| e.as_str().unwrap()))
        .collect();
    assert_eq!(not_applicable, ["e_btn_br", "e_dmem_wb", "e_idex_dmem", "e_gpio_out"], "{v:#}");
}

#[test]
fn structural_bugs_are_findings() {
    let expect: [(&str, Vec<(String, String)>); 5] = [
        ("alu-op", vec![]),
        ("reset-polarity", vec![]),
        (
            "missing-bypass",
            pairs(&[("unconnected", "e_fwd_a"), ("unconnected", "e_fwd_b"), ("unconnected", "e_wb_a"), ("unconnected", "e_wb_b")]),
        ),
        ("swapped-bundle", pairs(&[("unconnected", "e_xbar_gpio"), ("unconnected", "e_xbar_ram")])),
        ("no-sync", pairs(&[("unconnected", "e_sync_core")])),
    ];
    for (bug, want) in expect {
        let (code, v) = check_json(&copy("check", Some(bug)));
        assert_eq!(findings(&v), want, "{bug}: {v:#}");
        assert_eq!(code, i32::from(!want.is_empty()), "{bug}");
    }
}

/// The testbench's observed `gpio_out` writes, clean and with each bug, as
/// the example README states them.
#[test]
fn testbench_outputs_match_the_readme() {
    let readme = std::fs::read_to_string(example("minisoc").join("README.md")).unwrap();
    let (clean, _) = simulate(&copy("sim", None));
    assert_eq!(clean, "gpio_out observed: 0008@7 0005@9 0015@13 0095@17 0085@45");
    assert!(readme.contains(&clean[18..]), "README lacks the clean run {clean}");
    for bug in BUGS {
        let (observed, _) = simulate(&copy("sim", Some(bug)));
        let values = observed.trim_start_matches("gpio_out observed: ");
        let row = readme.lines().find(|l| l.starts_with(&format!("| `{bug}` "))).expect(bug);
        assert!(row.contains(&format!("`{values}`")), "{bug}: observed {values}; README row: {row}");
    }
}

fn clean_run() -> &'static Mutex<Run> {
    static CLEAN: OnceLock<Mutex<Run>> = OnceLock::new();
    CLEAN.get_or_init(|| {
        let dir = copy("trace", None);
        let (_, vcd) = simulate(&dir);
        Mutex::new(Run::new(&dir, vcd))
    })
}

/// The oracle walk from the first wrong `gpio_out`.
fn trace_bug(bug: &str) -> Vec<TraceStep> {
    let dir = copy("trace", Some(bug));
    let (_, vcd) = simulate(&dir);
    let mut buggy = Run::new(&dir, vcd);
    walk(&mut buggy, &mut clean_run().lock().unwrap(), "soc.gpio_out", "soc.clk", Follow::SameTime)
}

#[test]
fn alu_op_trace_reaches_the_alu_line() {
    let steps = trace_bug("alu-op");
    let last = steps.last().unwrap();
    eprintln!("alu-op: {} steps\n{}", steps.len(), describe(&steps));
    assert_eq!(last.path, "soc.u_core.alu_y", "{}", describe(&steps));
    assert_eq!(last.element, Element::Comb);
    // The patched line in the bug's copy sits where the clean SUB line is.
    let src = last.source.as_ref().unwrap();
    assert_eq!((src.file.as_str(), src.line), ("rtl/core.sv", line_of("minisoc", "rtl/core.sv", "OP_SUB:  alu_y")));
    // Both guards name their text: the selector, where no earlier item
    // matched, and the `OP_SUB` item itself.
    let case = line_of("minisoc", "rtl/core.sv", "OP_ADD:  alu_y") - 1;
    let at: Vec<_> = last.branch.iter().map(|b| (b.taken, b.source.as_ref().unwrap())).collect();
    assert_eq!(at.iter().map(|(t, s)| (*t, s.line)).collect::<Vec<_>>(), [(false, case), (true, src.line)], "{last:#?}");
    assert_eq!(at[1].1.end_column.unwrap() - at[1].1.column.unwrap(), "OP_SUB".len() as u32);
}

#[test]
fn reset_polarity_trace_reaches_the_reset_branch() {
    let steps = trace_bug("reset-polarity");
    let last = steps.last().unwrap();
    eprintln!("reset-polarity: {} steps\n{}", steps.len(), describe(&steps));
    assert!(last.path.starts_with("soc.u_core.idex_"), "{}\n{last:#?}", describe(&steps));
    assert_eq!(last.element, Element::Register);
    assert!(last.load.as_ref().is_some_and(|l| l.reset), "the load took the reset branch: {last:#?}");
    let src = last.source.as_ref().unwrap();
    assert_eq!(src.file, "rtl/core.sv");
    // The step names a line inside the ID/EX register's reset branch.
    let text = std::fs::read_to_string(example("minisoc").join("rtl/core.sv")).unwrap();
    let line = text.lines().nth(src.line as usize - 1).unwrap();
    assert!(line.contains("idex_") && line.contains("<="), "line {}: {line}", src.line);
}
