//! Shared by the example tests: copies of an example with a bug applied,
//! `circus check` runs, and the oracle trace walk.
//!
//! The walk plays the designer: from a wrong value it follows, at each step,
//! an input whose value differs from the clean run at the same time, and stops
//! at the step whose inputs all agree with the clean run. That step is the
//! faulty element. For a register it first follows why it held at its latest
//! edge, then what it loaded.

#![allow(dead_code)]

use circus_core::trace::{self, TraceStep};
use circus_core::waves::Waves;
use std::path::{Path, PathBuf};
use std::process::Command;

pub fn example(name: &str) -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../examples").join(name).canonicalize().unwrap()
}

pub fn run(cmd: &mut Command) -> std::process::Output {
    let out = cmd.output().unwrap_or_else(|e| panic!("cannot run {cmd:?}: {e}"));
    assert!(
        out.status.success(),
        "{cmd:?} failed:\n{}{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
    out
}

/// A copy of `items` of the example under the test temp directory, with
/// `bug` applied. `test` keeps the copies of tests running in parallel apart.
pub fn copy(name: &str, items: &[&str], test: &str, bug: Option<&str>) -> PathBuf {
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("{name}-{test}-{}", bug.unwrap_or("clean")));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    let src = example(name);
    for item in items {
        run(Command::new("cp").arg("-r").arg(src.join(item)).arg(&dir));
    }
    if let Some(b) = bug {
        run(Command::new("patch").args(["-p1", "--quiet", "-i"]).arg(src.join(format!("bugs/{b}.patch"))).current_dir(&dir));
    }
    dir
}

pub fn check_json(dir: &Path) -> (i32, serde_json::Value) {
    let out = Command::new(env!("CARGO_BIN_EXE_circus"))
        .args(["check", "circus.toml", "--format", "json"])
        .current_dir(dir)
        .output()
        .unwrap();
    let v = serde_json::from_slice(&out.stdout).unwrap_or_else(|e| panic!("{e}: {}", String::from_utf8_lossy(&out.stderr)));
    (out.status.code().unwrap(), v)
}

/// (rule, element) of every finding, sorted and deduplicated.
pub fn findings(v: &serde_json::Value) -> Vec<(String, String)> {
    let mut out: Vec<(String, String)> = v["findings"]
        .as_array()
        .unwrap()
        .iter()
        .map(|f| (f["rule"].as_str().unwrap().to_string(), f["element"].as_str().unwrap().to_string()))
        .collect();
    out.sort();
    out.dedup();
    out
}

pub fn pairs(list: &[(&str, &str)]) -> Vec<(String, String)> {
    list.iter().map(|(a, b)| (a.to_string(), b.to_string())).collect()
}

/// An elaborated copy and its waveform.
pub struct Run {
    pub graph: circus_core::graph::ImplGraph,
    pub waves: Waves,
    pub scope: String,
}

impl Run {
    pub fn new(dir: &Path, wave: Vec<u8>) -> Run {
        let manifest = circus_elab::load_manifest(dir.join("circus.toml")).unwrap();
        let graph = circus_elab::elaborate(&manifest).unwrap();
        let waves = Waves::open(wave).unwrap();
        let scope = trace::derive_scope(&graph, &waves).unwrap().scope.expect("one scope matches the top's ports");
        Run { graph, waves, scope }
    }

    pub fn trace(&mut self, path: &str, time: u64) -> TraceStep {
        trace::trace(&self.graph, &mut self.waves, &self.scope, path, time).unwrap()
    }

    pub fn value(&mut self, path: &str, time: u64) -> String {
        let name = trace::waveform_name(&self.scope, &self.graph.top, path);
        match self.waves.value_at(&name, time) {
            Ok(v) => v.display(),
            Err(e) => format!("no-data: {e}"),
        }
    }

    /// Times of the rising edges of `clock`.
    pub fn edges(&mut self, clock: &str) -> Vec<u64> {
        let clk = trace::waveform_name(&self.scope, &self.graph.top, clock);
        let (start, end) = (self.waves.start(), self.waves.end());
        self.waves.edges(&clk, start, end, circus_core::graph::Edge::Pos).unwrap()
    }
}

/// Where the walk looks at a wrong input.
#[derive(Clone, Copy, PartialEq)]
pub enum Follow {
    /// At the time the step names (the trace panel's "step back").
    SameTime,
    /// At the first edge at which that input went wrong: needed when a
    /// program loop makes every value differ after the first divergence.
    FirstWrong,
}

/// The oracle walk from `start` at the first edge of `clock` where it differs
/// from the clean run. Returns the steps taken.
pub fn walk(buggy: &mut Run, clean: &mut Run, start: &str, clock: &str, follow: Follow) -> Vec<TraceStep> {
    let edges = buggy.edges(clock);
    // The first sample, just before an edge, at which `path` differs, up to `until`.
    let first_wrong = |buggy: &mut Run, clean: &mut Run, path: &str, until: u64| -> Option<u64> {
        edges
            .iter()
            .map(|e| e.saturating_sub(1))
            .chain(std::iter::once(until))
            .filter(|&t| t <= until)
            .find(|&t| buggy.value(path, t) != clean.value(path, t))
    };
    let t0 = edges
        .iter()
        .copied()
        .find(|&t| buggy.value(start, t) != clean.value(start, t)).unwrap_or_else(|| panic!("{start} never differs from the clean run"));
    let mut steps = Vec::new();
    let (mut path, mut time) = (start.to_string(), t0);
    for _ in 0..64 {
        let step = buggy.trace(&path, time);
        // Why a register did not load at its latest edge, then what it loaded.
        let held = step.held.iter().flat_map(|h| h.inputs.iter());
        let wrong: Vec<_> = held.chain(step.inputs.iter()).filter(|i| clean.value(&i.path, i.time) != i.value).cloned().collect();
        steps.push(step);
        // Of the wrong inputs, the one that went wrong first.
        let next = match follow {
            Follow::SameTime => wrong.first().map(|i| (i.time, i.path.clone())),
            Follow::FirstWrong => wrong
                .iter()
                .filter_map(|i| first_wrong(buggy, clean, &i.path, i.time).map(|t| (t, i.path.clone())))
                .min(),
        };
        match next {
            Some((t, p)) => (path, time) = (p, t),
            None => return steps,
        }
    }
    panic!("the trace from {start} did not end within 64 steps:\n{}", describe(&steps));
}

pub fn describe(steps: &[TraceStep]) -> String {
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

/// The 1-based line of the first line of `file` in the example holding `needle`.
pub fn line_of(name: &str, file: &str, needle: &str) -> u32 {
    let text = std::fs::read_to_string(example(name).join(file)).unwrap();
    1 + text.lines().position(|l| l.contains(needle)).unwrap_or_else(|| panic!("{needle} not in {file}")) as u32
}
