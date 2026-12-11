//! End-to-end runs on `examples/minisoc`: the clean design and each seeded
//! bug. Needs `slang`, `patch` and Icarus Verilog (`iverilog`, `vvp`) on PATH.
//!
//! Each bug is applied to a copy of the example, which is checked with the
//! `circus` binary and simulated. The trace test plays the designer: starting
//! from the first wrong `gpio_out`, it follows at each step an input whose
//! value differs from the clean run, and stops at the step whose inputs all
//! agree with the clean run. That step is the faulty element.

use circus_core::trace::{self, Element, TraceStep};
use circus_core::waves::Waves;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::OnceLock;

const BUGS: [&str; 5] = ["alu-op", "reset-polarity", "missing-bypass", "swapped-bundle", "no-sync"];

fn example() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../examples/minisoc").canonicalize().unwrap()
}

fn run(cmd: &mut Command) -> std::process::Output {
    let out = cmd.output().unwrap_or_else(|e| panic!("cannot run {cmd:?}: {e}"));
    assert!(
        out.status.success(),
        "{cmd:?} failed:\n{}{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
    out
}

/// A copy of the example under the test temp directory, with `bug` applied.
/// `test` keeps the copies of tests running in parallel apart.
fn copy(test: &str, bug: Option<&str>) -> PathBuf {
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("minisoc-{test}-{}", bug.unwrap_or("clean")));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    let src = example();
    for item in ["circus.toml", "rtl", "tb", "diagrams"] {
        run(Command::new("cp").arg("-r").arg(src.join(item)).arg(&dir));
    }
    if let Some(b) = bug {
        run(Command::new("patch").args(["-p1", "--quiet", "-i"]).arg(src.join(format!("bugs/{b}.patch"))).current_dir(&dir));
    }
    dir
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

fn check_json(dir: &Path) -> (i32, serde_json::Value) {
    let out = Command::new(env!("CARGO_BIN_EXE_circus"))
        .args(["check", "circus.toml", "--format", "json"])
        .current_dir(dir)
        .output()
        .unwrap();
    let v = serde_json::from_slice(&out.stdout)
        .unwrap_or_else(|e| panic!("{e}: {}", String::from_utf8_lossy(&out.stderr)));
    (out.status.code().unwrap(), v)
}

/// (rule, element) of every finding, sorted.
fn findings(v: &serde_json::Value) -> Vec<(String, String)> {
    let mut out: Vec<(String, String)> = v["findings"]
        .as_array()
        .unwrap()
        .iter()
        .map(|f| (f["rule"].as_str().unwrap().to_string(), f["element"].as_str().unwrap().to_string()))
        .collect();
    out.sort();
    out
}

fn pairs(list: &[(&str, &str)]) -> Vec<(String, String)> {
    list.iter().map(|(a, b)| (a.to_string(), b.to_string())).collect()
}

#[test]
fn clean_example_has_no_findings() {
    let (code, v) = check_json(&copy("check", None));
    assert_eq!(findings(&v), vec![], "{v:#}");
    assert_eq!(code, 0);
    // Checks that could not run are listed, never counted as passed.
    assert!(v["not_checked"].as_array().unwrap().iter().all(|n| n["rule"] == "crossing"), "{v:#}");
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
    let readme = std::fs::read_to_string(example().join("README.md")).unwrap();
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

struct Run {
    graph: circus_core::graph::ImplGraph,
    waves: Waves,
    scope: String,
}

impl Run {
    fn new(dir: &Path, vcd: Vec<u8>) -> Run {
        let manifest = circus_elab::load_manifest(dir.join("circus.toml")).unwrap();
        let graph = circus_elab::elaborate(&manifest).unwrap();
        let waves = Waves::open(vcd).unwrap();
        let scope = trace::derive_scope(&graph, &waves).unwrap().scope.expect("one scope matches soc's ports");
        Run { graph, waves, scope }
    }

    fn trace(&mut self, path: &str, time: u64) -> TraceStep {
        trace::trace(&self.graph, &mut self.waves, &self.scope, path, time).unwrap()
    }

    fn value(&mut self, path: &str, time: u64) -> String {
        let name = trace::waveform_name(&self.scope, &self.graph.top, path);
        match self.waves.value_at(&name, time) {
            Ok(v) => v.display(),
            Err(e) => format!("no-data: {e}"),
        }
    }

    /// Times of the rising edges of `soc.clk`.
    fn edges(&mut self) -> Vec<u64> {
        let clk = trace::waveform_name(&self.scope, &self.graph.top, "soc.clk");
        let (start, end) = (self.waves.start(), self.waves.end());
        self.waves.edges(&clk, start, end, circus_core::graph::Edge::Pos).unwrap()
    }
}

fn clean_run() -> &'static std::sync::Mutex<Run> {
    static CLEAN: OnceLock<std::sync::Mutex<Run>> = OnceLock::new();
    CLEAN.get_or_init(|| {
        let dir = copy("trace", None);
        let (_, vcd) = simulate(&dir);
        std::sync::Mutex::new(Run::new(&dir, vcd))
    })
}

/// Traces from the first edge where `gpio_out` differs from the clean run,
/// following a differing input each step. Returns the steps taken.
fn trace_bug(bug: &str) -> Vec<TraceStep> {
    let dir = copy("trace", Some(bug));
    let (_, vcd) = simulate(&dir);
    let mut buggy = Run::new(&dir, vcd);
    let mut clean = clean_run().lock().unwrap();
    let edges = buggy.edges();
    let start = *edges
        .iter()
        .find(|&&t| buggy.value("soc.gpio_out", t) != clean.value("soc.gpio_out", t))
        .expect("gpio_out differs from the clean run");
    let mut steps = Vec::new();
    let (mut path, mut time) = ("soc.gpio_out".to_string(), start);
    for _ in 0..64 {
        let step = buggy.trace(&path, time);
        // Why the register did not load at its latest edge, then what it loaded.
        let held = step.held.iter().flat_map(|h| h.inputs.iter());
        let wrong = held.chain(step.inputs.iter()).find(|i| clean.value(&i.path, i.time) != i.value).cloned();
        steps.push(step);
        match wrong {
            Some(i) => (path, time) = (i.path, i.time),
            None => return steps,
        }
    }
    panic!("{bug}: the trace did not end within 64 steps: {steps:#?}");
}

fn describe(steps: &[TraceStep]) -> String {
    steps
        .iter()
        .map(|s| {
            format!(
                "{} @{} = {} [{:?}] {}",
                s.path,
                s.time,
                s.value,
                s.element,
                s.source.as_ref().map(|r| format!("{}:{}", r.file, r.line)).unwrap_or_default()
            )
        })
        .collect::<Vec<_>>()
        .join("\n")
}

fn line_of(file: &str, needle: &str) -> u32 {
    let text = std::fs::read_to_string(example().join(file)).unwrap();
    1 + text.lines().position(|l| l.contains(needle)).unwrap_or_else(|| panic!("{needle} not in {file}")) as u32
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
    assert_eq!((src.file.as_str(), src.line), ("rtl/core.sv", line_of("rtl/core.sv", "OP_SUB:  alu_y")));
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
    let text = std::fs::read_to_string(example().join("rtl/core.sv")).unwrap();
    let line = text.lines().nth(src.line as usize - 1).unwrap();
    assert!(line.contains("idex_") && line.contains("<="), "line {}: {line}", src.line);
}
