//! The tracer: one step back from a signal's value at a time to the element
//! that produced it. Contract: `TraceStep` in `docs/contracts.md`.
//!
//! - A combinational signal shows the taken assignment (the last one, in
//!   source order, whose conditions all hold at that time) and its sources at
//!   the same time. When a condition is `x` or cannot be evaluated, no
//!   assignment is chosen: the step lists every candidate and its sources.
//! - A register shows the active clock edge that loaded its current value,
//!   the assignment taken at that edge with its sources valued just before
//!   the edge, and whether the reset branch applied. An asserted asynchronous
//!   reset is a load event of its own.
//! - A port crosses an instance boundary, in either direction.
//! - A top-level input ends the trace.
//! - The tracer never invents a single cause. When a value has several
//!   (bits written by different assignments), when a condition cannot be
//!   decided, or when several drivers or processes write the signal, the
//!   step names no assignment: `unresolved` says why and `candidates` lists
//!   every candidate with its source line.
//!
//! Values come only from the waveform. A missing signal is `no-data` with a
//! note; the tracer still follows its drivers.

use crate::eval::{self, Bit, Env, Value};
use crate::graph::{
    AssignKind, Assignment, ClockEvent, Condition, Direction, Edge, Expr, ImplGraph, Instance, Level, Module, Op, Register, ResetKind,
    Source,
};
use crate::waves::{ScopeChoice, Waves};
use serde::Serialize;
use std::collections::{BTreeMap, BTreeSet};

/// How many clock edges a register trace scans back for its load.
pub const EDGE_SCAN_LIMIT: usize = 100_000;

pub const NO_DATA: &str = "no-data";

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
#[serde(rename_all = "lowercase")]
pub enum Element {
    Comb,
    Register,
    Input,
    Port,
    Constant,
    Unknown,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct TraceStep {
    pub path: String,
    pub time: u64,
    pub value: String,
    pub element: Element,
    pub module: String,
    pub instance: String,
    /// Left out when no single assignment is certain.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub assignment: Option<String>,
    pub branch: Vec<BranchStep>,
    pub source: Option<SourceRef>,
    pub inputs: Vec<InputValue>,
    /// The event that loaded the whole value; none unless it is certain.
    pub load: Option<Load>,
    /// A register only, when no event is certain to have loaded the whole
    /// value: the events that may have.
    #[serde(skip_serializing_if = "Vec::is_empty")]
    pub load_candidates: Vec<LoadCandidate>,
    /// A register only: the latest active edge after `load` at which no
    /// assignment applied, so the register held its value.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub held: Option<Held>,
    pub reset: Option<ResetInfo>,
    pub notes: Vec<String>,
    /// Why the step names no single assignment; left out when it names one.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub unresolved: Option<Unresolved>,
    /// Every candidate cause when `unresolved` is set.
    #[serde(skip_serializing_if = "Vec::is_empty")]
    pub candidates: Vec<Candidate>,
    /// The exact source range the step stands for, when narrower than
    /// `source`: the selected side of a `?:`, or the port connection.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub span: Option<SourceRef>,
}

/// Why a step names no single assignment.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
#[serde(rename_all = "kebab-case")]
pub enum Unresolved {
    /// A condition is `x` or could not be evaluated, or the bits written
    /// depend on an index, so which assignment applied is unknown.
    Ambiguous,
    /// The value comes from several assignments, each to its own bits, each
    /// certain.
    Parts,
    /// Circus did not trace this step: several drivers or processes write
    /// the signal, no single clock edge loads it, or the waveform lacks the
    /// clock.
    NotRun,
}

/// One candidate cause of an unresolved step.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Candidate {
    /// The assignment, for a candidate inside the module.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub assignment: Option<String>,
    /// The child output port driving the signal, for an instance driver.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub driver: Option<String>,
    /// The bits of the signal it writes; left out for all bits.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub bits: Option<[u32; 2]>,
    /// The statement, the selected side of a `?:`, or the port connection.
    pub source: Option<SourceRef>,
}

/// Why a register did not load at its latest active edge.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Held {
    pub edge_time: u64,
    /// Every condition guarding an assignment to the register, valued just before the edge.
    pub branch: Vec<BranchStep>,
    /// The sources of those conditions, valued just before the edge.
    pub inputs: Vec<InputValue>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct BranchStep {
    pub expr: String,
    pub value: String,
    /// The side of the condition the assignment sits on (`false`: the else side).
    pub taken: bool,
    /// The guard's text in the RTL: the condition, the `case` item, or the
    /// `case` selector when no earlier item matched.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub source: Option<SourceRef>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct SourceRef {
    pub file: String,
    pub line: u32,
    /// The range's last line, when known.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub end_line: Option<u32>,
    /// First column (1-based), when the range is an expression or statement.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub column: Option<u32>,
    /// The column just past the range's end on `end_line`.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub end_column: Option<u32>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct InputValue {
    pub path: String,
    pub time: u64,
    pub value: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Load {
    pub edge_time: u64,
    pub enable: Option<String>,
    pub reset: bool,
}

/// An event that may have loaded a register, or loaded some of its bits.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct LoadCandidate {
    /// The event as the RTL writes it: `posedge clk`.
    pub event: String,
    /// The path of the signal the event watches, when it watches one.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub signal: Option<String>,
    /// When the event last occurred at or before the step's time; left out
    /// when the waveform does not show it or Circus does not evaluate it.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub edge_time: Option<u64>,
    /// The bits certainly loaded then, each `[msb, lsb]`; left out when
    /// whether the event loaded anything is not certain.
    #[serde(skip_serializing_if = "Vec::is_empty")]
    pub bits: Vec<[u32; 2]>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct ResetInfo {
    pub signal: String,
    pub value: String,
    pub active: Level,
    pub kind: ResetKind,
    pub reset_value: Option<String>,
}

/// One instance on the path from the design top.
#[derive(Debug, Clone)]
pub struct Frame<'g> {
    /// Instance path (`soc.u_core`).
    pub path: String,
    pub module_name: &'g str,
    pub module: &'g Module,
    /// This instance's entry in its parent module; `None` for the top.
    pub instance: Option<&'g Instance>,
}

/// A design path resolved to its instance chain and module-local signal.
#[derive(Debug, Clone)]
pub struct Located<'g> {
    pub frames: Vec<Frame<'g>>,
    pub signal: String,
}

impl<'g> Located<'g> {
    pub fn frame(&self) -> &Frame<'g> {
        self.frames.last().expect("at least the top frame")
    }
}

fn module<'g>(graph: &'g ImplGraph, name: &str) -> Result<&'g Module, String> {
    graph.modules.get(name).ok_or_else(|| format!("module `{name}` is not in the implementation graph"))
}

/// Resolves the instance path `top.u_a.u_b` to its frames. Names inside a
/// module may hold dots (an instance in a generate block,
/// `gen.u_x`); the longest instance name that matches wins.
pub fn locate_instance<'g>(graph: &'g ImplGraph, path: &str) -> Result<Vec<Frame<'g>>, String> {
    let parts: Vec<&str> = path.split('.').collect();
    let (frames, used) = descend(graph, &parts)?;
    if used < parts.len() {
        let f = frames.last().unwrap();
        return Err(format!("`{}` (module `{}`) has no instance `{}`", f.path, f.module_name, parts[used..].join(".")));
    }
    Ok(frames)
}

/// Follows instances from the top along `parts` as far as they match.
/// Returns the frames and how many parts they used.
fn descend<'g>(graph: &'g ImplGraph, parts: &[&str]) -> Result<(Vec<Frame<'g>>, usize), String> {
    if parts.first() != Some(&graph.top.as_str()) {
        return Err(format!("`{}` does not start at the design top `{}`", parts.join("."), graph.top));
    }
    let mut frames =
        vec![Frame { path: graph.top.clone(), module_name: graph.top.as_str(), module: module(graph, &graph.top)?, instance: None }];
    let mut used = 1;
    'outer: while used < parts.len() {
        let parent = frames.last().unwrap();
        for end in (used + 1..=parts.len()).rev() {
            let name = parts[used..end].join(".");
            if let Some(inst) = parent.module.instance(&name) {
                let frame = Frame {
                    path: format!("{}.{name}", parent.path),
                    module_name: inst.module.as_str(),
                    module: module(graph, &inst.module)?,
                    instance: Some(inst),
                };
                frames.push(frame);
                used = end;
                continue 'outer;
            }
        }
        break;
    }
    Ok((frames, used))
}

/// Resolves the signal path `top.u_a.sig`. The signal is the rest of the path
/// after the deepest instance that matches (`top.u_a.gen.sig` names `gen.sig`).
pub fn locate<'g>(graph: &'g ImplGraph, path: &str) -> Result<Located<'g>, String> {
    let parts: Vec<&str> = path.split('.').collect();
    if parts.len() < 2 {
        return Err(format!("`{path}` is not a signal path (`{}.<signal>`)", graph.top));
    }
    let (mut frames, mut used) = descend(graph, &parts)?;
    // A signal may share a prefix with an instance name; back off until the rest is a signal.
    loop {
        let f = frames.last().unwrap();
        let signal = parts[used..].join(".");
        if used < parts.len() && f.module.signal_width(&signal).is_some() {
            return Ok(Located { frames, signal });
        }
        if frames.len() == 1 {
            return Err(format!("module `{}` (instance `{}`) has no signal `{signal}`", f.module_name, f.path));
        }
        let popped = frames.pop().unwrap();
        used -= popped.instance.map(|i| i.name.split('.').count()).unwrap_or(1);
    }
}

/// Waveform name of a design path under `scope` (`soc.u_core.x` → `TOP.tb.dut.u_core.x`).
pub fn waveform_name(scope: &str, top: &str, path: &str) -> String {
    match path.strip_prefix(top) {
        Some(rest) if rest.is_empty() || rest.starts_with('.') => format!("{scope}{rest}"),
        _ => format!("{scope}.{path}"),
    }
}

/// Every signal read by an expression.
pub fn expr_signals(e: &Expr, out: &mut BTreeSet<String>) {
    match e {
        Expr::Sig { sig, .. } => {
            out.insert(sig.clone());
        }
        Expr::Const { .. } => {}
        Expr::Opaque { sources, .. } => out.extend(sources.iter().cloned()),
        Expr::Op { args, .. } => args.iter().for_each(|a| expr_signals(a, out)),
    }
}

/// Evaluation environment: one instance's signals at one time.
struct ModEnv<'a, 'g> {
    waves: &'a mut Waves,
    /// Waveform name of the instance.
    prefix: String,
    module: &'g Module,
    /// Source text by file, for the text of guards.
    files: &'g BTreeMap<String, String>,
    /// `None` means "before time 0": nothing is recorded.
    time: Option<u64>,
}

impl Env for ModEnv<'_, '_> {
    fn value(&mut self, name: &str) -> Result<Value, String> {
        let wf = format!("{}.{name}", self.prefix);
        let t = self.time.ok_or_else(|| format!("no data: nothing is recorded before time 0 for `{wf}`"))?;
        let v = self.waves.value_at(&wf, t)?;
        match self.module.signal_width(name) {
            Some(w) if w != v.width() => Err(width_mismatch(&wf, v.width(), w)),
            _ => Ok(v),
        }
    }

    fn width(&self, name: &str) -> Option<u32> {
        self.module.signal_width(name)
    }

    fn signed(&self, name: &str) -> bool {
        self.module.signal_signed(name)
    }
}

/// What the assignments to one signal do at one time, resolved bit by bit:
/// a later assignment overrides an earlier one only in the bits it writes.
enum Outcome<'g> {
    /// Certain assignments, in source order, each with the bits no later one
    /// overrides; and the bits none of them writes.
    Taken(Vec<Write<'g>>, Vec<[u32; 2]>),
    /// Some bits are undecided: a condition was `x` or not evaluated, or an
    /// index selects the bits. Every candidate, in source order.
    Ambiguous(Vec<&'g Assignment>),
    NoneApplies,
}

/// An assignment and the bits whose value it decides, most significant first.
struct Write<'g> {
    a: &'g Assignment,
    bits: Vec<[u32; 2]>,
}

/// The text of a guard: as written in the RTL (`fwd_grant[0][1]`), or its
/// expression where the RTL has no such text, as for a `case` item
/// (`sel === 2'd0`), a guard the elaborator rewrote, or a graph without
/// guard sources.
fn guard_text(c: &Condition, files: &BTreeMap<String, String>) -> String {
    fn generated(e: &Expr) -> bool {
        match e {
            Expr::Opaque { .. } | Expr::Op { op: Op::Ceq, .. } => true,
            Expr::Op { op: Op::Or, args } => args.iter().any(generated),
            _ => false,
        }
    }
    let written = c.source.as_ref().filter(|_| !generated(&c.expr)).and_then(|s| source_text(s, files));
    written.filter(|t| !t.is_empty()).unwrap_or_else(|| eval::expr_text(&c.expr))
}

/// The text of a source range with columns, its white space collapsed.
fn source_text(s: &Source, files: &BTreeMap<String, String>) -> Option<String> {
    let first = s.line.checked_sub(1)? as usize;
    let rows = s.end_line?.checked_sub(s.line)? as usize + 1;
    let (from, to) = (s.column?.checked_sub(1)? as usize, s.end_column?.checked_sub(1)? as usize);
    let mut out = String::new();
    for (i, l) in files.get(&s.file)?.lines().skip(first).take(rows).enumerate() {
        let start = if i == 0 { from } else { 0 };
        let end = if i + 1 == rows { to } else { l.len() };
        out.push_str(l.get(start..end)?);
        out.push(' ');
    }
    Some(out.split_whitespace().collect::<Vec<_>>().join(" "))
}

/// `Ok(true)` when every condition holds, `Ok(false)` when one fails,
/// `Err(reason)` when none fails but one is undecided.
fn applies(a: &Assignment, env: &mut ModEnv) -> Result<bool, String> {
    let mut undecided = None;
    for c in &a.conditions {
        match eval::eval_truth(&c.expr, env) {
            Ok(Bit::One) if !c.taken => return Ok(false),
            Ok(Bit::Zero) if c.taken => return Ok(false),
            Ok(Bit::One | Bit::Zero) => {}
            Ok(_) => {
                undecided.get_or_insert_with(|| format!("condition `{}` is x", guard_text(c, env.files)));
            }
            Err(e) => {
                undecided.get_or_insert_with(|| format!("condition `{}` not evaluated: {e}", guard_text(c, env.files)));
            }
        }
    }
    match undecided {
        Some(r) => Err(r),
        None => Ok(true),
    }
}

/// Resolves `assigns` (in source order) to a signal of `width` bits.
fn choose<'g>(assigns: &[&'g Assignment], width: u32, env: &mut ModEnv, notes: &mut Notes) -> Outcome<'g> {
    let mut open = vec![interval(None, width)];
    let (mut taken, mut unsure): (Vec<Write>, Vec<&Assignment>) = (Vec::new(), Vec::new());
    for a in assigns.iter().rev() {
        let (bits, rest) = split(&open, interval(a.bits, width));
        if bits.is_empty() {
            continue; // Later assignments write every bit it does.
        }
        match applies(a, env) {
            Ok(true) if a.indexed => {
                notes.push(format!("{}: which bits of `{}` it writes depends on an index, which is not evaluated", a.id, a.target));
                unsure.push(a);
            }
            Ok(true) => {
                taken.push(Write { a, bits });
                open = rest;
            }
            Ok(false) => {}
            Err(reason) => {
                notes.push(format!("{}: {reason}", a.id));
                unsure.push(a);
            }
        }
    }
    taken.reverse();
    if unsure.is_empty() {
        return if taken.is_empty() { Outcome::NoneApplies } else { Outcome::Taken(taken, open) };
    }
    let all: Vec<&'g Assignment> =
        assigns.iter().copied().filter(|a| unsure.iter().chain(taken.iter().map(|w| &w.a)).any(|b| std::ptr::eq(*a, *b))).collect();
    notes.push(format!("no single assignment is certain; candidates: {}", all.iter().map(|a| describe(a)).collect::<Vec<_>>().join(", ")));
    Outcome::Ambiguous(all)
}

/// The parts of `open` inside `by`, and the parts outside it.
fn split(open: &[[u32; 2]], by: [u32; 2]) -> (Vec<[u32; 2]>, Vec<[u32; 2]>) {
    let (mut inside, mut outside) = (Vec::new(), Vec::new());
    for &o in open {
        if !overlap(o, by) {
            outside.push(o);
            continue;
        }
        inside.push([o[0].min(by[0]), o[1].max(by[1])]);
        if o[0] > by[0] {
            outside.push([o[0], by[0] + 1]);
        }
        if by[1] > o[1] {
            outside.push([by[1] - 1, o[1]]);
        }
    }
    (inside, outside)
}

fn describe(a: &Assignment) -> String {
    match &a.source {
        Some(s) => format!("{} ({}:{})", a.id, s.file, s.line),
        None => a.id.clone(),
    }
}

/// Notes in first-seen order, without repeats.
#[derive(Default)]
struct Notes(Vec<String>);

impl Notes {
    fn push(&mut self, n: String) {
        if !self.0.contains(&n) {
            self.0.push(n);
        }
    }
}

/// The reason a value recorded with another width than the design declares
/// is not used: it is never padded or truncated to fit.
fn width_mismatch(wf: &str, recorded: u32, declared: u32) -> String {
    format!("width mismatch: the waveform records `{wf}` with {recorded} bits; the design declares {declared}")
}

fn display(v: &Result<Value, String>) -> String {
    match v {
        Ok(v) => v.display(),
        Err(_) => NO_DATA.to_string(),
    }
}

fn source_ref(s: &Option<crate::graph::Source>) -> Option<SourceRef> {
    s.as_ref().map(|s| SourceRef { file: s.file.clone(), line: s.line, end_line: s.end_line, column: s.column, end_column: s.end_column })
}

fn bits_text(bits: Option<[u32; 2]>) -> String {
    match bits {
        Some([m, l]) if m == l => format!("[{m}]"),
        Some([m, l]) => format!("[{m}:{l}]"),
        None => String::new(),
    }
}

/// A candidate for an assignment: its selected `?:` side, else its statement.
fn candidate(a: &Assignment) -> Candidate {
    Candidate { assignment: Some(a.id.clone()), driver: None, bits: a.bits, source: source_ref(&a.arm).or_else(|| source_ref(&a.source)) }
}

/// Bit intervals `[msb, lsb]` (msb >= lsb) overlap.
fn overlap(a: [u32; 2], b: [u32; 2]) -> bool {
    a[1] <= b[0] && b[1] <= a[0]
}

fn interval(bits: Option<[u32; 2]>, width: u32) -> [u32; 2] {
    match bits {
        Some([m, l]) => [m.max(l), m.min(l)],
        // A width of 0 is unknown.
        None => [width.checked_sub(1).unwrap_or(u32::MAX), 0],
    }
}

/// `[7:4], [0]`.
fn ranges_text(bits: &[[u32; 2]]) -> String {
    bits.iter().map(|b| bits_text(Some(*b))).collect::<Vec<_>>().join(", ")
}

/// Whether every pair of bit sets (one per driver) is disjoint.
fn pairwise_disjoint(sets: &[Vec<[u32; 2]>]) -> bool {
    for (i, a) in sets.iter().enumerate() {
        for b in &sets[i + 1..] {
            if a.iter().any(|x| b.iter().any(|y| overlap(*x, *y))) {
                return false;
            }
        }
    }
    true
}

/// The drivers of one signal in one module.
struct Drivers<'g> {
    /// Combinational assignments by process.
    comb: BTreeMap<Option<u32>, Vec<&'g Assignment>>,
    /// Clocked assignments by process.
    seq: BTreeMap<Option<u32>, Vec<&'g Assignment>>,
    /// Child instances whose output ports drive the signal, with the connection.
    children: Vec<(&'g Instance, &'g crate::graph::Connection)>,
}

impl Drivers<'_> {
    fn count(&self) -> usize {
        self.comb.len() + self.seq.len() + self.children.len()
    }
}

fn branch(a: &Assignment, env: &mut ModEnv) -> Vec<BranchStep> {
    a.conditions
        .iter()
        .map(|c| BranchStep {
            expr: guard_text(c, env.files),
            value: match eval::eval(&c.expr, env) {
                Ok(v) => v.display(),
                Err(e) if e.starts_with("no data") => NO_DATA.into(),
                Err(_) => "not evaluated".into(),
            },
            taken: c.taken,
            source: source_ref(&c.source),
        })
        .collect()
}

/// Shared state of one trace call.
struct Tracer<'a, 'g> {
    graph: &'g ImplGraph,
    waves: &'a mut Waves,
    scope: &'a str,
    notes: Notes,
}

impl<'a, 'g> Tracer<'a, 'g> {
    fn wf(&self, path: &str) -> String {
        waveform_name(self.scope, &self.graph.top, path)
    }

    fn env<'b>(&'b mut self, frame: &Frame<'g>, time: Option<u64>) -> ModEnv<'b, 'g> {
        let prefix = waveform_name(self.scope, &self.graph.top, &frame.path);
        ModEnv { waves: &mut *self.waves, prefix, module: frame.module, files: &self.graph.files, time }
    }

    /// Values of design paths at `time` (`None`: before time 0).
    fn inputs(&mut self, paths: impl IntoIterator<Item = String>, time: Option<u64>) -> Vec<InputValue> {
        let mut out = Vec::new();
        for path in paths {
            let wf = self.wf(&path);
            let v = match time {
                Some(t) => self.waves.value_at(&wf, t),
                None => Err(format!("no data: nothing is recorded before time 0 for `{wf}`")),
            };
            if let Err(e) = &v {
                self.notes.push(e.clone());
            }
            self.check_width(&path, &wf, &v);
            out.push(InputValue { path, time: time.unwrap_or(0), value: display(&v) });
        }
        out
    }

    /// Notes a recorded value whose width differs from the design's. The
    /// value is shown as recorded and evaluation does not use it.
    fn check_width(&mut self, path: &str, wf: &str, v: &Result<Value, String>) {
        let Ok(v) = v else { return };
        let Ok(loc) = locate(self.graph, path) else { return };
        if let Some(w) = loc.frame().module.signal_width(&loc.signal) {
            if w != v.width() {
                self.notes.push(width_mismatch(wf, v.width(), w));
            }
        }
    }

    fn local_inputs(&mut self, frame: &Frame<'g>, names: &BTreeSet<String>, time: Option<u64>) -> Vec<InputValue> {
        self.inputs(names.iter().map(|n| format!("{}.{n}", frame.path)), time)
    }

    /// Notes when the rhs, evaluated from recorded inputs, disagrees with the
    /// recorded value in the bits it decides, or why it could not be evaluated.
    fn check_rhs(&mut self, frame: &Frame<'g>, w: &Write<'g>, at: Option<u64>, recorded: &Result<Value, String>) {
        let a = w.a;
        let Some(width) = frame.module.signal_width(&a.target) else {
            return;
        };
        let [msb, lsb] = interval(a.bits, width);
        let width = if a.bits.is_some() { msb - lsb + 1 } else { width };
        let mut env = self.env(frame, at);
        match eval::eval_sized(&a.rhs, &mut env, width) {
            Ok(v) => {
                for &[m, l] in w.bits.iter().filter(|b| b[0] < lsb.saturating_add(width)) {
                    let Ok(r) = recorded else { return };
                    let (r, v) = (r.slice(m, l), v.slice(m - lsb, l - lsb));
                    if r != v {
                        let part = if w.bits.len() > 1 { format!(" in bits {}", bits_text(Some([m, l]))) } else { String::new() };
                        self.notes.push(format!(
                            "rhs of {} evaluates to {}{part} from the recorded inputs; the waveform shows {}",
                            a.id,
                            v.display(),
                            r.display()
                        ));
                    }
                }
            }
            Err(e) => self.notes.push(format!("rhs not evaluated: {e}")),
        }
    }

    fn comb(&mut self, frame: &Frame<'g>, signal: &str, step: &mut TraceStep, recorded: &Result<Value, String>) {
        step.element = Element::Comb;
        let assigns: Vec<&'g Assignment> =
            frame.module.assignments.iter().filter(|a| a.target == signal && a.kind == AssignKind::Comb).collect();
        let width = frame.module.signal_width(signal).unwrap_or(0);
        let time = Some(step.time);
        let mut sources = BTreeSet::new();
        let mut notes = Notes::default();
        let mut env = self.env(frame, time);
        let outcome = choose(&assigns, width, &mut env, &mut notes);
        notes.0.into_iter().for_each(|n| self.notes.push(n));
        match outcome {
            Outcome::Taken(taken, left) if taken.len() == 1 && left.is_empty() => {
                let a = taken[0].a;
                sources.extend(a.sources.iter().cloned());
                step.assignment = Some(a.id.clone());
                step.source = source_ref(&a.source);
                step.span = source_ref(&a.arm);
                let mut env = self.env(frame, time);
                step.branch = branch(a, &mut env);
                self.check_rhs(frame, &taken[0], time, recorded);
                if a.sources.is_empty() && a.conditions.is_empty() && matches!(a.rhs, Expr::Const { .. }) {
                    step.element = Element::Constant;
                }
            }
            Outcome::Taken(taken, left) => {
                taken.iter().for_each(|w| sources.extend(w.a.sources.iter().cloned()));
                self.parts(frame, signal, &taken, &left, None, time, recorded, step);
            }
            Outcome::Ambiguous(cands) => {
                cands.iter().for_each(|a| sources.extend(a.sources.iter().cloned()));
                step.unresolved = Some(Unresolved::Ambiguous);
                step.candidates = cands.iter().map(|a| candidate(a)).collect();
                // The statement is known even when its branch is not: name the first line.
                step.source = source_ref(&cands[0].source);
            }
            Outcome::NoneApplies => {
                self.notes.push(format!("no assignment to `{signal}` applies at {}", step.time));
                // The value is held, as in a latch: when it was loaded is not traced.
                self.notes.push(format!("`{signal}` holds an earlier value; the assignment that loaded it is not traced"));
                step.unresolved = Some(Unresolved::NotRun);
                step.candidates = assigns.iter().map(|a| candidate(a)).collect();
                step.source = source_ref(&assigns[0].source);
            }
        }
        step.inputs = self.local_inputs(frame, &sources, time);
    }

    /// A value assembled from the assignments `taken`, each certain in its
    /// own bits, at `edge` (a register) or at the step's time. Nothing writes
    /// the bits `left`.
    #[allow(clippy::too_many_arguments)]
    fn parts(
        &mut self,
        frame: &Frame<'g>,
        signal: &str,
        taken: &[Write<'g>],
        left: &[[u32; 2]],
        edge: Option<u64>,
        at: Option<u64>,
        recorded: &Result<Value, String>,
        step: &mut TraceStep,
    ) {
        step.unresolved = Some(Unresolved::Parts);
        for w in taken {
            step.candidates.extend(w.bits.iter().map(|b| Candidate { bits: Some(*b), ..candidate(w.a) }));
        }
        step.source = source_ref(&taken[0].a.source);
        let when = edge.map(|t| format!(" at the edge at {t}")).unwrap_or_default();
        let list: Vec<String> = taken.iter().map(|w| format!("{} writes {}", describe(w.a), ranges_text(&w.bits))).collect();
        self.notes.push(format!("`{signal}` is assigned in parts{when}: {}", list.join("; ")));
        if !left.is_empty() {
            self.notes.push(format!(
                "no assignment writes bits {} of `{signal}` {}: they hold an earlier value or have no driver",
                ranges_text(left),
                if edge.is_some() { "at that edge" } else { "now" }
            ));
        }
        for w in taken {
            self.check_rhs(frame, w, at, recorded);
        }
    }

    /// The events of the clocked processes that make `seq`, each with its
    /// latest occurrence at or before `time`.
    fn events(&mut self, frame: &Frame<'g>, seq: &[&'g Assignment], time: u64) -> Vec<LoadCandidate> {
        let mut processes: Vec<Option<u32>> = seq.iter().map(|a| a.process).collect();
        processes.dedup();
        let of = |p: &crate::graph::ClockedProcess| processes.contains(&Some(p.process));
        let mut out: Vec<LoadCandidate> = Vec::new();
        for e in frame.module.clocked.iter().filter(|p| of(p)).flat_map(|p| &p.events) {
            let signal = e.signal.as_ref().map(|s| format!("{}.{s}", frame.path));
            let edge_time = match (&signal, e.bit, e.edge) {
                (Some(path), None, Some(edge)) => {
                    let wf = self.wf(path);
                    match self.waves.edges_back(&wf, time, edge, 1) {
                        Ok(v) => v.first().copied(),
                        Err(err) => {
                            self.notes.push(err);
                            None
                        }
                    }
                }
                _ => None,
            };
            let c = LoadCandidate { event: e.text.clone(), signal, edge_time, bits: Vec::new() };
            if !out.contains(&c) {
                out.push(c);
            }
        }
        out
    }

    /// Several drivers or processes write `signal`: list every candidate and
    /// do not choose one.
    fn not_run(&mut self, frame: &Frame<'g>, signal: &str, d: &Drivers<'g>, step: &mut TraceStep) {
        step.unresolved = Some(Unresolved::NotRun);
        step.element = if d.seq.is_empty() { Element::Comb } else { Element::Register };
        for a in d.seq.values().chain(d.comb.values()).flatten() {
            step.candidates.push(candidate(a));
        }
        for (inst, conn) in &d.children {
            step.candidates.push(Candidate {
                assignment: None,
                driver: Some(format!("{}.{}.{}", frame.path, inst.name, conn.port)),
                bits: match &conn.expr {
                    Some(Expr::Sig { bits, .. }) => *bits,
                    _ => None,
                },
                source: source_ref(&conn.source).or_else(|| source_ref(&inst.source)),
            });
        }
        step.candidates.sort_by(|a, b| {
            let key =
                |c: &Candidate| (c.source.as_ref().map(|s| (s.file.clone(), s.line, s.column)), c.assignment.clone(), c.driver.clone());
            key(a).cmp(&key(b))
        });
        step.source = step.candidates.first().and_then(|c| c.source.clone());
        let list: Vec<String> = step
            .candidates
            .iter()
            .map(|c| {
                let what = c.assignment.clone().or_else(|| c.driver.clone()).unwrap_or_default();
                match &c.source {
                    Some(s) => format!("{what}{} ({}:{})", bits_text(c.bits), s.file, s.line),
                    None => format!("{what}{}", bits_text(c.bits)),
                }
            })
            .collect();
        if d.seq.len() > 1 && d.comb.is_empty() && d.children.is_empty() {
            self.notes.push(format!(
                "`{signal}` is written by {} clocked processes; which one loaded it is not traced. Candidates: {}",
                d.seq.len(),
                list.join(", ")
            ));
            let seq: Vec<&Assignment> = d.seq.values().flatten().copied().collect();
            step.load_candidates = self.events(frame, &seq, step.time);
        } else {
            self.notes.push(format!(
                "`{signal}` has {} drivers; a net with several drivers resolves by drive strength, which Circus does not trace. Candidates: {}",
                d.count(),
                list.join(", ")
            ));
        }
        // Combinational drivers act now: their sources and outputs at this time help the designer choose.
        if d.seq.is_empty() {
            let time = Some(step.time);
            let mut src = BTreeSet::new();
            d.comb.values().flatten().for_each(|a| src.extend(a.sources.iter().cloned()));
            let mut inputs = self.local_inputs(frame, &src, time);
            let ports: Vec<String> = d.children.iter().map(|(i, c)| format!("{}.{}.{}", frame.path, i.name, c.port)).collect();
            inputs.extend(self.inputs(ports, time));
            step.inputs = inputs;
        }
    }

    /// Every driver of `signal` in `frame`.
    fn drivers(&self, frame: &Frame<'g>, signal: &str) -> Drivers<'g> {
        let mut d = Drivers { comb: Default::default(), seq: Default::default(), children: self.child_drivers(frame, signal) };
        for a in frame.module.assignments.iter().filter(|a| a.target == signal) {
            let map = match a.kind {
                AssignKind::Comb => &mut d.comb,
                AssignKind::Seq => &mut d.seq,
            };
            map.entry(a.process).or_default().push(a);
        }
        d
    }

    /// Whether `d` is one cause or parts the tracer resolves: a single
    /// process or child, or combinational processes writing disjoint bits.
    fn resolvable(&self, frame: &Frame<'g>, signal: &str, d: &Drivers<'g>) -> bool {
        if d.count() <= 1 {
            return true;
        }
        if !d.seq.is_empty() {
            return false;
        }
        let width = frame.module.signal_width(signal).unwrap_or(0);
        let mut sets: Vec<Vec<[u32; 2]>> = d.comb.values().map(|v| v.iter().map(|a| interval(a.bits, width)).collect()).collect();
        for (_, conn) in &d.children {
            let mut set = Vec::new();
            let mut parts = vec![conn.expr.as_ref()];
            while let Some(e) = parts.pop() {
                match e {
                    Some(Expr::Sig { sig, bits }) if sig == signal => set.push(interval(*bits, width)),
                    Some(Expr::Op { op: crate::graph::Op::Concat, args }) => parts.extend(args.iter().map(Some)),
                    Some(Expr::Sig { .. }) | Some(Expr::Const { .. }) => {}
                    _ => set.push(interval(None, width)),
                }
            }
            sets.push(set);
        }
        pairwise_disjoint(&sets) && (d.children.is_empty() || d.comb.is_empty())
    }

    fn register(&mut self, frame: &Frame<'g>, reg: &'g Register, step: &mut TraceStep, recorded: &Result<Value, String>) {
        step.element = Element::Register;
        let signal = reg.signal.as_str();
        let seq: Vec<&'g Assignment> =
            frame.module.assignments.iter().filter(|a| a.target == signal && a.kind == AssignKind::Seq).collect();
        let width = frame.module.signal_width(signal).unwrap_or(0);
        let time = step.time;
        let events = frame.module.events_of(seq[0]);
        if let Some(events) = events.filter(|e| !matches!(e, [ClockEvent { signal: Some(_), bit: None, edge: Some(_), .. }])) {
            let list = events.iter().map(|e| format!("`{}`", e.text)).collect::<Vec<_>>().join(", ");
            self.notes.push(if events.len() == 1 {
                format!("the block that writes `{signal}` runs at {list}, which Circus does not evaluate: its load is not traced")
            } else {
                format!("the block that writes `{signal}` runs at each of {list}: which one loaded it is not traced")
            });
            self.load_not_run(frame, reg, &seq, step);
            return;
        }
        let clock = format!("{}.{}", frame.path, reg.clock);
        let clock_wf = self.wf(&clock);
        let reg_wf = self.wf(&step.path);
        let last_change = self.waves.last_change(&reg_wf, time).ok().flatten();

        // Asserting an asynchronous reset runs the block, like a clock edge.
        let reset_path = reg.reset.as_ref().map(|r| format!("{}.{}", frame.path, r.signal));
        let mut resets: Vec<u64> = Vec::new();
        if let (Some(r), Some(rp)) = (&reg.reset, &reset_path) {
            if r.kind == ResetKind::Async {
                let edge = if r.active == Level::Low { Edge::Neg } else { Edge::Pos };
                let wf = self.wf(rp);
                match self.waves.edges_back(&wf, time, edge, EDGE_SCAN_LIMIT) {
                    Ok(v) => resets = v,
                    Err(e) => self.notes.push(format!("reset assertions not found: {e}")),
                }
            }
        }
        let mut resets = resets.into_iter().peekable();
        // Clock edges, latest first, fetched in chunks.
        const CHUNK: usize = 256;
        let mut clock_buf: std::collections::VecDeque<u64> = Default::default();
        let mut cursor = Some(time);
        let mut clock_ok = true;
        let mut first_fetch = true;
        let mut no_edges = false;
        let mut gave_up = false;

        enum Found<'x> {
            /// The event, the assignments taken with their bits, and the bits none writes.
            Load(LoadEvent, Vec<Write<'x>>, Vec<[u32; 2]>),
            Ambiguous(LoadEvent, Vec<&'x Assignment>),
        }
        #[derive(Clone, Copy)]
        struct LoadEvent {
            time: u64,
            /// When the block's reads are valued; `None` before time 0.
            sample: Option<u64>,
            is_reset: bool,
        }
        let mut found = None;
        // The latest clock edge at which nothing loaded, with its sample time.
        let mut hold: Option<(u64, Option<u64>)> = None;
        let mut unexplained = false;
        let mut scanned = 0usize;
        loop {
            if clock_buf.is_empty() && clock_ok {
                if let Some(c) = cursor {
                    match self.waves.edges_back(&clock_wf, c, reg.edge, CHUNK) {
                        Ok(v) => {
                            no_edges = first_fetch && v.is_empty();
                            cursor = if v.len() < CHUNK { None } else { v.last().and_then(|t| t.checked_sub(1)) };
                            clock_buf.extend(v);
                        }
                        Err(e) => {
                            self.notes.push(format!("load edge not found: {e}"));
                            clock_ok = false;
                        }
                    }
                    first_fetch = false;
                }
            }
            if !clock_ok {
                break; // Without the clock, any later edge may have loaded it.
            }
            // Latest event first; at equal times the reset assertion wins.
            let (t, is_reset) = match (clock_buf.front().copied(), resets.peek().copied()) {
                (None, None) => break,
                (Some(c), Some(r)) if r >= c => (resets.next().unwrap(), true),
                (None, Some(_)) => (resets.next().unwrap(), true),
                (Some(_), _) => (clock_buf.pop_front().unwrap(), false),
            };
            scanned += 1;
            // A clock edge samples the values just before it; a reset
            // assertion runs the block with the reset already at its new level.
            let sample = if is_reset { Some(t) } else { t.checked_sub(1) };
            let mut notes = Notes::default();
            let mut env = self.env(frame, sample);
            let event = LoadEvent { time: t, sample, is_reset };
            match choose(&seq, width, &mut env, &mut notes) {
                Outcome::Taken(writes, left) => {
                    found = Some(Found::Load(event, writes, left));
                    break;
                }
                Outcome::Ambiguous(c) => {
                    notes.0.into_iter().for_each(|n| self.notes.push(n));
                    found = Some(Found::Ambiguous(event, c));
                    break;
                }
                Outcome::NoneApplies => {
                    if hold.is_none() && !is_reset {
                        hold = Some((t, sample));
                    }
                }
            }
            // Nothing loaded at this event: the register held. Holding past
            // the register's last change leaves that change unexplained.
            if last_change.is_some_and(|tc| t <= tc) {
                unexplained = true;
                break;
            }
            if scanned >= EDGE_SCAN_LIMIT {
                self.notes.push(format!("no load found in the last {EDGE_SCAN_LIMIT} events before {time}"));
                gave_up = true;
                break;
            }
        }
        if !clock_ok || gave_up {
            self.load_not_run(frame, reg, &seq, step);
            return;
        }
        if found.is_none() {
            if no_edges {
                self.notes.push(format!("no active {}edge of `{clock}` at or before {time}", edge_name(reg.edge)));
            }
            if let Some(tc) = last_change {
                let initial = tc.checked_sub(1).is_none_or(|b| matches!(self.waves.last_change(&reg_wf, b), Ok(None)));
                if initial && !unexplained {
                    self.notes.push(format!(
                        "`{}` holds the value recorded when the waveform starts at {tc}: no clock edge or reset has loaded it",
                        step.path
                    ));
                } else {
                    self.notes.push(format!("`{}` changed at {tc}, but no active clock edge or reset assertion loaded it then", step.path));
                }
            }
        }

        let mut sample: Option<u64> = Some(time);
        let candidate_event = |e: &LoadEvent, bits: Vec<[u32; 2]>| {
            let (word, signal) = match (&reg.reset, e.is_reset) {
                (Some(r), true) => (if r.active == Level::Low { "negedge" } else { "posedge" }, r.signal.as_str()),
                _ => (if reg.edge == Edge::Neg { "negedge" } else { "posedge" }, reg.clock.as_str()),
            };
            LoadCandidate {
                event: format!("{word} {signal}"),
                signal: Some(format!("{}.{signal}", frame.path)),
                edge_time: Some(e.time),
                bits,
            }
        };
        match found {
            Some(Found::Load(e, taken, left)) if taken.len() > 1 || !left.is_empty() => {
                sample = e.sample;
                let src: BTreeSet<String> = taken.iter().flat_map(|w| w.a.sources.iter().cloned()).collect();
                step.inputs = self.local_inputs(frame, &src, sample);
                // An edge that writes some bits did not load the whole value.
                if left.is_empty() {
                    step.load = Some(Load { edge_time: e.time, enable: None, reset: taken.iter().all(|w| w.a.reset) });
                } else {
                    let mut bits: Vec<[u32; 2]> = taken.iter().flat_map(|w| w.bits.iter().copied()).collect();
                    bits.sort_by(|a, b| b.cmp(a));
                    step.load_candidates = vec![candidate_event(&e, bits)];
                }
                if e.is_reset {
                    let rp = reset_path.as_deref().unwrap_or_default();
                    self.notes.push(format!("asynchronous reset `{rp}` was asserted at {}", e.time));
                }
                self.parts(frame, signal, &taken, &left, Some(e.time), sample, recorded, step);
                if let Some((h, at)) = hold {
                    step.held = Some(self.held(frame, &seq, h, at));
                    self.notes.push(format!("held at {h}: no assignment to `{signal}` applied; it last loaded at {}", e.time));
                }
            }
            Some(Found::Load(e, taken, _)) => {
                let a = taken[0].a;
                let t = e.time;
                sample = e.sample;
                step.assignment = Some(a.id.clone());
                step.source = source_ref(&a.source);
                step.span = source_ref(&a.arm);
                let mut env = self.env(frame, sample);
                step.branch = branch(a, &mut env);
                let src: BTreeSet<String> = a.sources.iter().cloned().collect();
                step.inputs = self.local_inputs(frame, &src, sample);
                let reset_sig = reg.reset.as_ref().map(|r| r.signal.as_str());
                let has_enable = !a.reset
                    && a.conditions.iter().any(|c| {
                        let mut s = BTreeSet::new();
                        expr_signals(&c.expr, &mut s);
                        reset_sig.is_none_or(|r| !s.contains(r))
                    });
                step.load = Some(Load { edge_time: t, enable: has_enable.then(|| "0x1".into()), reset: a.reset });
                if e.is_reset {
                    let rp = reset_path.as_deref().unwrap_or_default();
                    self.notes.push(if a.reset {
                        format!("loaded when asynchronous reset `{rp}` was asserted at {t}")
                    } else {
                        format!("asynchronous reset `{rp}` was asserted at {t}, but the block took a non-reset branch")
                    });
                }
                self.check_rhs(frame, &taken[0], sample, recorded);
                if let Some((h, at)) = hold {
                    step.held = Some(self.held(frame, &seq, h, at));
                    self.notes.push(format!("held at {h}: no assignment to `{signal}` applied; it last loaded at {t}"));
                }
            }
            Some(Found::Ambiguous(e, cands)) => {
                sample = e.sample;
                let mut src = BTreeSet::new();
                cands.iter().for_each(|a| src.extend(a.sources.iter().cloned()));
                step.inputs = self.local_inputs(frame, &src, sample);
                step.source = source_ref(&reg.source);
                step.unresolved = Some(Unresolved::Ambiguous);
                step.candidates = cands.iter().map(|a| candidate(a)).collect();
                // The event may have loaded the register or left it as it was.
                step.load_candidates = vec![candidate_event(&e, Vec::new())];
                self.notes.push(format!("whether the event at {} loaded `{signal}`, and from what, is not certain", e.time));
                if let Some(tc) = last_change.filter(|tc| *tc < e.time) {
                    self.notes.push(format!("`{}` last changed at {tc}", step.path));
                }
            }
            None => step.source = source_ref(&reg.source),
        }
        if let (Some(r), Some(rp)) = (&reg.reset, reset_path) {
            let wf = self.wf(&rp);
            let v = match sample {
                Some(t) => self.waves.value_at(&wf, t),
                None => Err(format!("no data: nothing is recorded before time 0 for `{wf}`")),
            };
            if let Err(e) = &v {
                self.notes.push(e.clone());
            }
            // The reset branch applied while the reset was at its inactive level.
            if let (Some(load), Ok(val)) = (&step.load, &v) {
                let inactive = match r.active {
                    Level::Low => val.truth() == Bit::One,
                    Level::High => val.truth() == Bit::Zero,
                };
                if load.reset && inactive {
                    self.notes.push(format!(
                        "the reset branch applied while `{rp}` was {}, its inactive level (active {})",
                        val.display(),
                        level_name(r.active)
                    ));
                }
            }
            step.reset = Some(ResetInfo { signal: rp, value: display(&v), active: r.active, kind: r.kind, reset_value: r.value.clone() });
        }
    }

    /// The register's load was not traced: every event and every assignment
    /// is a candidate.
    fn load_not_run(&mut self, frame: &Frame<'g>, reg: &Register, seq: &[&'g Assignment], step: &mut TraceStep) {
        step.load_candidates = self.events(frame, seq, step.time);
        if let Some(r) = reg.reset.as_ref().filter(|r| r.kind == ResetKind::Async) {
            let (edge, word) = if r.active == Level::Low { (Edge::Neg, "negedge") } else { (Edge::Pos, "posedge") };
            let path = format!("{}.{}", frame.path, r.signal);
            let at = self.waves.edges_back(&self.wf(&path), step.time, edge, 1);
            step.load_candidates.push(LoadCandidate {
                event: format!("{word} {}", r.signal),
                signal: Some(path),
                edge_time: at.ok().and_then(|v| v.first().copied()),
                bits: Vec::new(),
            });
        }
        step.unresolved = Some(Unresolved::NotRun);
        step.candidates = seq.iter().map(|a| candidate(a)).collect();
        step.source = source_ref(&reg.source);
    }

    /// The conditions of a register's assignments at an edge where none applied.
    fn held(&mut self, frame: &Frame<'g>, seq: &[&'g Assignment], edge_time: u64, at: Option<u64>) -> Held {
        let mut guards: Vec<&Condition> = Vec::new();
        for c in seq.iter().flat_map(|a| &a.conditions) {
            if !guards.iter().any(|g| g.expr == c.expr) {
                guards.push(c);
            }
        }
        let mut src = BTreeSet::new();
        guards.iter().for_each(|c| expr_signals(&c.expr, &mut src));
        let mut env = self.env(frame, at);
        let branch = guards
            .iter()
            .map(|c| {
                // `taken` only when the condition is known true: x or no data is not.
                let (value, taken) = match eval::eval(&c.expr, &mut env) {
                    Ok(v) => (v.display(), v.truth() == Bit::One),
                    Err(_) => (NO_DATA.to_string(), false),
                };
                BranchStep { expr: guard_text(c, env.files), value, taken, source: source_ref(&c.source) }
            })
            .collect();
        let inputs = self.local_inputs(frame, &src, at);
        Held { edge_time, branch, inputs }
    }

    /// `signal` is an input port of a non-top instance: step to the parent's connection.
    fn step_to_parent(&mut self, frames: &[Frame<'g>], signal: &str, step: &mut TraceStep) {
        step.element = Element::Port;
        let child = frames.last().unwrap();
        let parent = &frames[frames.len() - 2];
        let inst = child.instance.expect("non-top frame has an instance");
        step.source = source_ref(&inst.source);
        let Some(conn) = inst.connections.iter().find(|c| c.port == signal) else {
            self.notes.push(format!("port `{signal}` of `{}` is not connected", child.path));
            return;
        };
        // The connection's own line, not the instance header.
        if conn.source.is_some() {
            step.source = source_ref(&conn.source);
            step.span = source_ref(&conn.source);
        }
        let time = Some(step.time);
        match &conn.expr {
            None => self.notes.push(format!("port `{signal}` of `{}` is not connected", child.path)),
            Some(Expr::Sig { sig, bits }) => {
                if let Some([m, l]) = bits {
                    self.notes.push(format!("connected to `{sig}[{m}:{l}]` in `{}`", parent.path));
                }
                step.inputs = self.inputs([format!("{}.{sig}", parent.path)], time);
            }
            Some(e) => {
                self.notes.push(format!("connected to the expression `{}` in `{}`", eval::expr_text(e), parent.path));
                let src: BTreeSet<String> = conn.sources.iter().cloned().collect();
                step.inputs = self.local_inputs(parent, &src, time);
            }
        }
    }

    /// Child instances whose output ports drive `signal` in `frame`, with the connection.
    fn child_drivers(&self, frame: &Frame<'g>, signal: &str) -> Vec<(&'g Instance, &'g crate::graph::Connection)> {
        let mut out = Vec::new();
        for inst in &frame.module.instances {
            let Some(child) = self.graph.modules.get(&inst.module) else {
                continue;
            };
            for conn in &inst.connections {
                let drives = child.ports.iter().any(|p| p.name == conn.port && matches!(p.dir, Direction::Out | Direction::Inout));
                if drives && conn.sources.iter().any(|s| s == signal) {
                    out.push((inst, conn));
                }
            }
        }
        out
    }
}

fn level_name(l: Level) -> &'static str {
    match l {
        Level::Low => "low",
        Level::High => "high",
    }
}

fn edge_name(e: Edge) -> &'static str {
    match e {
        Edge::Pos => "pos",
        Edge::Neg => "neg",
    }
}

/// One trace step for the signal `path` at `time`, with waveform names under `scope`.
pub fn trace(graph: &ImplGraph, waves: &mut Waves, scope: &str, path: &str, time: u64) -> Result<TraceStep, String> {
    let loc = locate(graph, path)?;
    let frame = loc.frame().clone();
    let signal = loc.signal.as_str();
    let mut t = Tracer { graph, waves, scope, notes: Notes::default() };
    let wf = t.wf(path);
    let recorded = t.waves.value_at(&wf, time);
    if let Err(e) = &recorded {
        t.notes.push(e.clone());
    }
    t.check_width(path, &wf, &recorded);
    let mut step = TraceStep {
        path: path.to_string(),
        time,
        value: display(&recorded),
        element: Element::Unknown,
        module: frame.module_name.to_string(),
        instance: frame.path.clone(),
        assignment: None,
        branch: Vec::new(),
        source: None,
        inputs: Vec::new(),
        load: None,
        load_candidates: Vec::new(),
        held: None,
        reset: None,
        notes: Vec::new(),
        unresolved: None,
        candidates: Vec::new(),
        span: None,
    };
    let module = frame.module;
    let port = module.ports.iter().find(|p| p.name == signal);
    let drivers = t.drivers(&frame, signal);
    if !t.resolvable(&frame, signal, &drivers) {
        t.not_run(&frame, signal, &drivers, &mut step);
    } else if let Some(reg) = module.register(signal).filter(|_| !drivers.seq.is_empty()) {
        t.register(&frame, reg, &mut step, &recorded);
    } else if !drivers.comb.is_empty() {
        t.comb(&frame, signal, &mut step, &recorded);
    } else if let children @ [_, ..] = drivers.children.as_slice() {
        step.element = Element::Port;
        let (inst, conn) = children[0];
        step.source = source_ref(&conn.source).or_else(|| source_ref(&inst.source));
        step.span = source_ref(&conn.source);
        if children.len() > 1 {
            step.unresolved = Some(Unresolved::Parts);
            step.candidates = children
                .iter()
                .map(|(i, c)| Candidate {
                    assignment: None,
                    driver: Some(format!("{}.{}.{}", frame.path, i.name, c.port)),
                    bits: match &c.expr {
                        Some(Expr::Sig { bits, .. }) => *bits,
                        _ => None,
                    },
                    source: source_ref(&c.source).or_else(|| source_ref(&i.source)),
                })
                .collect();
            t.notes.push(format!("`{signal}` is driven in parts by {} instance ports", children.len()));
        }
        let paths: Vec<String> = children.iter().map(|(i, c)| format!("{}.{}.{}", frame.path, i.name, c.port)).collect();
        step.inputs = t.inputs(paths, Some(time));
    } else if port.is_some_and(|p| p.dir == Direction::In) {
        if loc.frames.len() == 1 {
            step.element = Element::Input;
            step.source = source_ref(&port.unwrap().source);
        } else {
            t.step_to_parent(&loc.frames, signal, &mut step);
        }
    } else {
        t.notes.push(format!("no driver of `{signal}` in module `{}`", frame.module_name));
        step.source = source_ref(
            &port
                .map(|p| p.source.clone())
                .unwrap_or_else(|| module.signals.iter().find(|s| s.name == signal).and_then(|s| s.source.clone())),
        );
    }
    step.notes = t.notes.0;
    Ok(step)
}

/// Finds the waveform scope of the design top: the scope whose variables
/// include every top-level port, ranked by how many of the top's signals and
/// instances it also holds. Ties leave the choice to the user.
pub fn derive_scope(graph: &ImplGraph, waves: &Waves) -> Result<ScopeChoice, String> {
    let top = module(graph, &graph.top)?;
    let ports: Vec<(&str, u32)> = top.ports.iter().map(|p| (p.name.as_str(), p.width)).collect();
    let names: Vec<&str> = ports
        .iter()
        .map(|p| p.0)
        .chain(top.signals.iter().map(|s| s.name.as_str()))
        .chain(top.instances.iter().map(|i| i.name.as_str()))
        .collect();
    Ok(waves.derive_scope(&graph.top, &ports, &names))
}

/// A clock net and the edges registers use on it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Clock {
    /// Highest design path of the clock net (`soc.clk`).
    pub path: String,
    pub pos: bool,
    pub neg: bool,
}

/// Every clock used by a register, resolved up through port connections to
/// the highest instance that names it, sorted by path.
pub fn clocks(graph: &ImplGraph) -> Result<Vec<Clock>, String> {
    let mut found: std::collections::BTreeMap<String, Clock> = Default::default();
    let top = locate_instance(graph, &graph.top)?;
    let mut stack: Vec<Vec<Frame>> = vec![top];
    while let Some(frames) = stack.pop() {
        if frames.len() > 64 {
            return Err(format!("instance hierarchy deeper than 64 at `{}`", frames.last().unwrap().path));
        }
        let f = frames.last().unwrap();
        // Every event that watches a whole signal; the waveform is stepped by signals.
        let mut uses: Vec<(&str, Option<Edge>)> = Vec::new();
        if f.module.clocked.is_empty() {
            uses.extend(f.module.registers.iter().map(|r| (r.clock.as_str(), Some(r.edge))));
        }
        for e in f.module.clocked.iter().flat_map(|p| &p.events).filter(|e| e.bit.is_none()) {
            uses.extend(e.signal.as_deref().map(|s| (s, e.edge)));
        }
        for (clock, edge) in uses {
            let path = resolve_up(&frames, clock);
            let c = found.entry(path.clone()).or_insert(Clock { path, pos: false, neg: false });
            c.pos |= edge != Some(Edge::Neg);
            c.neg |= edge != Some(Edge::Pos);
        }
        for inst in f.module.instances.iter().rev() {
            let mut next = frames.clone();
            next.push(Frame {
                path: format!("{}.{}", f.path, inst.name),
                module_name: inst.module.as_str(),
                module: module(graph, &inst.module)?,
                instance: Some(inst),
            });
            stack.push(next);
        }
    }
    Ok(found.into_values().collect())
}

/// Follows an input port up through plain signal connections.
fn resolve_up(frames: &[Frame], name: &str) -> String {
    let mut depth = frames.len() - 1;
    let mut name = name.to_string();
    while depth > 0 {
        let f = &frames[depth];
        let is_input = f.module.ports.iter().any(|p| p.name == name && p.dir == Direction::In);
        let conn = f.instance.and_then(|i| i.connections.iter().find(|c| c.port == name));
        match (is_input, conn.and_then(|c| c.expr.as_ref())) {
            (true, Some(Expr::Sig { sig, bits: None })) => {
                name = sig.clone();
                depth -= 1;
            }
            _ => break,
        }
    }
    format!("{}.{name}", frames[depth].path)
}
