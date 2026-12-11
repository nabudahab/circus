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
//!
//! Values come only from the waveform. A missing signal is `no-data` with a
//! note; the tracer still follows its drivers.

use crate::eval::{self, Bit, Env, Value};
use crate::graph::{
    AssignKind, Assignment, Direction, Edge, Expr, ImplGraph, Instance, Level, Module, Register, ResetKind,
};
use crate::waves::{ScopeChoice, Waves};
use serde::Serialize;
use std::collections::BTreeSet;

/// How many clock edges a register trace scans back for its load.
pub const EDGE_SCAN_LIMIT: usize = 100_000;

pub const NO_DATA: &str = "no-data";

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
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
    pub load: Option<Load>,
    /// A register only: the latest active edge after `load` at which no
    /// assignment applied, so the register held its value.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub held: Option<Held>,
    pub reset: Option<ResetInfo>,
    pub notes: Vec<String>,
}

/// Why a register did not load at its latest active edge.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct Held {
    pub edge_time: u64,
    /// Every condition guarding an assignment to the register, valued just before the edge.
    pub branch: Vec<BranchStep>,
    /// The sources of those conditions, valued just before the edge.
    pub inputs: Vec<InputValue>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct BranchStep {
    pub expr: String,
    pub value: String,
    /// The side of the condition the assignment sits on (`false`: the else side).
    pub taken: bool,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct SourceRef {
    pub file: String,
    pub line: u32,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct InputValue {
    pub path: String,
    pub time: u64,
    pub value: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct Load {
    pub edge_time: u64,
    pub enable: Option<String>,
    pub reset: bool,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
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
    let mut frames = vec![Frame {
        path: graph.top.clone(),
        module_name: graph.top.as_str(),
        module: module(graph, &graph.top)?,
        instance: None,
    }];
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
    /// `None` means "before time 0": nothing is recorded.
    time: Option<u64>,
}

impl Env for ModEnv<'_, '_> {
    fn value(&mut self, name: &str) -> Result<Value, String> {
        let wf = format!("{}.{name}", self.prefix);
        let t = self.time.ok_or_else(|| format!("no data: nothing is recorded before time 0 for `{wf}`"))?;
        let v = self.waves.value_at(&wf, t)?;
        Ok(match self.module.signal_width(name) {
            Some(w) => v.resize(w, false),
            None => v,
        })
    }

    fn width(&self, name: &str) -> Option<u32> {
        self.module.signal_width(name)
    }

    fn signed(&self, _name: &str) -> bool {
        // The implementation graph does not record signedness yet.
        false
    }
}

enum Choice<'g> {
    Taken(&'g Assignment),
    /// No assignment is certain: a condition was `x` or not evaluated.
    Ambiguous(Vec<&'g Assignment>),
    NoneApplies,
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
                undecided.get_or_insert_with(|| format!("condition `{}` is x", eval::expr_text(&c.expr)));
            }
            Err(e) => {
                undecided.get_or_insert_with(|| format!("condition `{}` not evaluated: {e}", eval::expr_text(&c.expr)));
            }
        }
    }
    match undecided {
        Some(r) => Err(r),
        None => Ok(true),
    }
}

/// Picks the last applicable assignment (later assignments override earlier ones).
fn choose<'g>(assigns: &[&'g Assignment], env: &mut ModEnv, notes: &mut Notes) -> Choice<'g> {
    let mut unsure: Vec<&'g Assignment> = Vec::new();
    for a in assigns.iter().rev() {
        match applies(a, env) {
            Ok(true) if unsure.is_empty() => return Choice::Taken(a),
            Ok(true) => {
                unsure.push(a);
                break;
            }
            Ok(false) => {}
            Err(reason) => {
                notes.push(format!("{}: {reason}", a.id));
                unsure.push(a);
            }
        }
    }
    if unsure.is_empty() {
        return Choice::NoneApplies;
    }
    unsure.reverse();
    notes.push(format!(
        "no single assignment is certain; candidates: {}",
        unsure.iter().map(|a| describe(a)).collect::<Vec<_>>().join(", ")
    ));
    Choice::Ambiguous(unsure)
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

fn display(v: &Result<Value, String>) -> String {
    match v {
        Ok(v) => v.display(),
        Err(_) => NO_DATA.to_string(),
    }
}

fn source_ref(s: &Option<crate::graph::Source>) -> Option<SourceRef> {
    s.as_ref().map(|s| SourceRef { file: s.file.clone(), line: s.line })
}

fn branch(a: &Assignment, env: &mut ModEnv) -> Vec<BranchStep> {
    a.conditions
        .iter()
        .map(|c| BranchStep {
            expr: eval::expr_text(&c.expr),
            value: match eval::eval(&c.expr, env) {
                Ok(v) => v.display(),
                Err(e) if e.starts_with("no data") => NO_DATA.into(),
                Err(_) => "not evaluated".into(),
            },
            taken: c.taken,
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
        ModEnv { waves: &mut *self.waves, prefix, module: frame.module, time }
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
            out.push(InputValue { path, time: time.unwrap_or(0), value: display(&v) });
        }
        out
    }

    fn local_inputs(&mut self, frame: &Frame<'g>, names: &BTreeSet<String>, time: Option<u64>) -> Vec<InputValue> {
        self.inputs(names.iter().map(|n| format!("{}.{n}", frame.path)), time)
    }

    /// Notes when the rhs, evaluated from recorded inputs, disagrees with the
    /// recorded value, or why it could not be evaluated.
    fn check_rhs(&mut self, frame: &Frame<'g>, a: &Assignment, at: Option<u64>, recorded: &Result<Value, String>) {
        let Some(width) = frame.module.signal_width(&a.target) else {
            return;
        };
        let width = match a.bits {
            Some([m, l]) => m.abs_diff(l) + 1,
            None => width,
        };
        let mut env = self.env(frame, at);
        match eval::eval_sized(&a.rhs, &mut env, width) {
            Ok(v) => {
                if let Ok(r) = recorded {
                    let r = match a.bits {
                        Some([m, l]) => r.slice(m, l),
                        None => r.clone(),
                    };
                    if r != v {
                        self.notes.push(format!(
                            "rhs of {} evaluates to {} from the recorded inputs; the waveform shows {}",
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
        let mut groups: Vec<(Option<[u32; 2]>, Vec<&'g Assignment>)> = Vec::new();
        for a in frame.module.assignments.iter().filter(|a| a.target == signal && a.kind == AssignKind::Comb) {
            match groups.iter_mut().find(|g| g.0 == a.bits) {
                Some(g) => g.1.push(a),
                None => groups.push((a.bits, vec![a])),
            }
        }
        let time = Some(step.time);
        let mut sources = BTreeSet::new();
        let mut taken: Vec<&'g Assignment> = Vec::new();
        let mut unsure: Option<&'g Assignment> = None;
        for (bits, assigns) in &groups {
            let mut notes = Notes::default();
            let mut env = self.env(frame, time);
            let choice = choose(assigns, &mut env, &mut notes);
            notes.0.into_iter().for_each(|n| self.notes.push(n));
            match choice {
                Choice::Taken(a) => {
                    sources.extend(a.sources.iter().cloned());
                    taken.push(a);
                }
                Choice::Ambiguous(cands) => {
                    cands.iter().for_each(|a| sources.extend(a.sources.iter().cloned()));
                    unsure = unsure.or(cands.first().copied());
                }
                Choice::NoneApplies => self.notes.push(format!(
                    "no assignment to `{signal}`{} applies at {}",
                    bits.map(|[m, l]| format!("[{m}:{l}]")).unwrap_or_default(),
                    step.time
                )),
            }
        }
        if groups.len() > 1 {
            let parts: Vec<String> = taken
                .iter()
                .map(|a| {
                    format!(
                        "{} drives {}",
                        a.id,
                        a.bits.map(|[m, l]| format!("[{m}:{l}]")).unwrap_or("all bits".into())
                    )
                })
                .collect();
            if !parts.is_empty() {
                self.notes.push(format!("`{signal}` is assigned in parts: {}", parts.join("; ")));
            }
        }
        if let Some(a) = taken.first().copied() {
            step.assignment = Some(a.id.clone());
            step.source = source_ref(&a.source);
            let mut env = self.env(frame, time);
            step.branch = branch(a, &mut env);
            if groups.len() == 1 {
                self.check_rhs(frame, a, time, recorded);
                if a.sources.is_empty() && a.conditions.is_empty() && matches!(a.rhs, Expr::Const { .. }) {
                    step.element = Element::Constant;
                }
            }
        } else if let Some(a) = unsure {
            // The branch is unknown, but the statement is not: name its line.
            step.source = source_ref(&a.source);
        }
        step.inputs = self.local_inputs(frame, &sources, time);
    }

    fn register(
        &mut self,
        frame: &Frame<'g>,
        reg: &'g Register,
        step: &mut TraceStep,
        recorded: &Result<Value, String>,
    ) {
        step.element = Element::Register;
        let signal = reg.signal.as_str();
        let seq: Vec<&'g Assignment> =
            frame.module.assignments.iter().filter(|a| a.target == signal && a.kind == AssignKind::Seq).collect();
        let time = step.time;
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

        enum Found<'x> {
            /// Event time, the assignment taken, the sample time, and whether the event was a reset assertion.
            Load(u64, &'x Assignment, Option<u64>, bool),
            Ambiguous(u64, Vec<&'x Assignment>, Option<u64>),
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
            match choose(&seq, &mut env, &mut notes) {
                Choice::Taken(a) => {
                    found = Some(Found::Load(t, a, sample, is_reset));
                    break;
                }
                Choice::Ambiguous(c) => {
                    notes.0.into_iter().for_each(|n| self.notes.push(n));
                    found = Some(Found::Ambiguous(t, c, sample));
                    break;
                }
                Choice::NoneApplies => {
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
                break;
            }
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
                    self.notes.push(format!(
                        "`{}` changed at {tc}, but no active clock edge or reset assertion loaded it then",
                        step.path
                    ));
                }
            }
        }

        let mut sample: Option<u64> = Some(time);
        match found {
            Some(Found::Load(t, a, at, is_reset)) => {
                sample = at;
                step.assignment = Some(a.id.clone());
                step.source = source_ref(&a.source);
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
                if is_reset {
                    let rp = reset_path.as_deref().unwrap_or_default();
                    self.notes.push(if a.reset {
                        format!("loaded when asynchronous reset `{rp}` was asserted at {t}")
                    } else {
                        format!("asynchronous reset `{rp}` was asserted at {t}, but the block took a non-reset branch")
                    });
                }
                self.check_rhs(frame, a, sample, recorded);
                if let Some((h, at)) = hold {
                    step.held = Some(self.held(frame, &seq, h, at));
                    self.notes.push(format!("held at {h}: no assignment to `{signal}` applied; it last loaded at {t}"));
                }
            }
            Some(Found::Ambiguous(t, cands, at)) => {
                sample = at;
                let mut src = BTreeSet::new();
                cands.iter().for_each(|a| src.extend(a.sources.iter().cloned()));
                step.inputs = self.local_inputs(frame, &src, sample);
                step.source = source_ref(&reg.source);
                step.load = Some(Load { edge_time: t, enable: None, reset: cands.iter().all(|a| a.reset) });
                if let Some(tc) = last_change.filter(|tc| *tc < t) {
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
            step.reset = Some(ResetInfo {
                signal: rp,
                value: display(&v),
                active: r.active,
                kind: r.kind,
                reset_value: r.value.clone(),
            });
        }
    }

    /// The conditions of a register's assignments at an edge where none applied.
    fn held(&mut self, frame: &Frame<'g>, seq: &[&'g Assignment], edge_time: u64, at: Option<u64>) -> Held {
        let mut exprs: Vec<&Expr> = Vec::new();
        for a in seq {
            for c in &a.conditions {
                if !exprs.contains(&&c.expr) {
                    exprs.push(&c.expr);
                }
            }
        }
        let mut src = BTreeSet::new();
        exprs.iter().for_each(|e| expr_signals(e, &mut src));
        let mut env = self.env(frame, at);
        let branch = exprs
            .iter()
            .map(|e| {
                // `taken` only when the condition is known true: x or no data is not.
                let (value, taken) = match eval::eval(e, &mut env) {
                    Ok(v) => (v.display(), v.truth() == Bit::One),
                    Err(_) => (NO_DATA.to_string(), false),
                };
                BranchStep { expr: eval::expr_text(e), value, taken }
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

    /// Child instances whose output ports drive `signal` in `frame`.
    fn child_drivers(&self, frame: &Frame<'g>, signal: &str) -> Vec<(&'g Instance, String)> {
        let mut out = Vec::new();
        for inst in &frame.module.instances {
            let Some(child) = self.graph.modules.get(&inst.module) else {
                continue;
            };
            for conn in &inst.connections {
                let drives = child
                    .ports
                    .iter()
                    .any(|p| p.name == conn.port && matches!(p.dir, Direction::Out | Direction::Inout));
                if drives && conn.sources.iter().any(|s| s == signal) {
                    out.push((inst, conn.port.clone()));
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
        held: None,
        reset: None,
        notes: Vec::new(),
    };
    let module = frame.module;
    let port = module.ports.iter().find(|p| p.name == signal);
    if let Some(reg) = module.register(signal) {
        t.register(&frame, reg, &mut step, &recorded);
    } else if module.assignments.iter().any(|a| a.target == signal && a.kind == AssignKind::Comb) {
        t.comb(&frame, signal, &mut step, &recorded);
    } else if let drivers @ [_, ..] = t.child_drivers(&frame, signal).as_slice() {
        step.element = Element::Port;
        step.source = source_ref(&drivers[0].0.source);
        let paths: Vec<String> = drivers.iter().map(|(i, p)| format!("{}.{}.{p}", frame.path, i.name)).collect();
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
    let ports: Vec<&str> = top.ports.iter().map(|p| p.name.as_str()).collect();
    let names: Vec<&str> = ports
        .iter()
        .copied()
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
        for reg in &f.module.registers {
            let path = resolve_up(&frames, &reg.clock);
            let c = found.entry(path.clone()).or_insert(Clock { path, pos: false, neg: false });
            match reg.edge {
                Edge::Pos => c.pos = true,
                Edge::Neg => c.neg = true,
            }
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
