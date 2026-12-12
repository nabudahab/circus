//! The implementation graph: the elaborated RTL structure Circus compares
//! diagrams against and traces values through. Contract: `docs/contracts.md`.
//! Names inside a `Module` are local to that module.

use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;

pub const SCHEMA: &str = "circus-impl-graph/2";

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct ImplGraph {
    pub schema: String,
    /// Name of the top module.
    pub top: String,
    /// Source text of every file, keyed by path relative to the manifest.
    #[serde(default)]
    pub files: BTreeMap<String, String>,
    pub modules: BTreeMap<String, Module>,
}

impl ImplGraph {
    /// The declared module name of the module keyed `key` (diagrams name
    /// modules by it).
    pub fn definition<'a>(&'a self, key: &'a str) -> &'a str {
        self.modules.get(key).and_then(|m| m.definition.as_deref()).unwrap_or(key)
    }
}

/// A location in a source file. `file` is a key of `ImplGraph::files`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Source {
    pub file: String,
    pub line: u32,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub end_line: Option<u32>,
    /// First column (1-based) of an expression or statement range; left out
    /// for a declaration's line.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub column: Option<u32>,
    /// The column just past the range's end on `end_line`.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub end_column: Option<u32>,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Module {
    /// The module's declared name, when its key in `modules` differs: a
    /// parameterization other than the first one elaborated gets its own key
    /// (`pipeline_register(DATA_WIDTH=39)`).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub definition: Option<String>,
    pub source: Option<Source>,
    #[serde(default)]
    pub ports: Vec<Port>,
    #[serde(default)]
    pub signals: Vec<Signal>,
    #[serde(default)]
    pub registers: Vec<Register>,
    /// Every clocked process with the events that run it. Left out by older
    /// graphs, whose registers then name their one clock.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub clocked: Vec<ClockedProcess>,
    #[serde(default)]
    pub assignments: Vec<Assignment>,
    #[serde(default)]
    pub instances: Vec<Instance>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
#[serde(rename_all = "lowercase")]
pub enum Direction {
    In,
    Out,
    Inout,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Port {
    pub name: String,
    pub dir: Direction,
    pub width: u32,
    /// Declared signed (`logic signed`, `int`); left out when unsigned.
    #[serde(default, skip_serializing_if = "is_false")]
    pub signed: bool,
    pub source: Option<Source>,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Signal {
    pub name: String,
    pub width: u32,
    /// Declared signed; left out when unsigned.
    #[serde(default, skip_serializing_if = "is_false")]
    pub signed: bool,
    pub source: Option<Source>,
}

fn is_false(b: &bool) -> bool {
    !*b
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
#[serde(rename_all = "lowercase")]
pub enum Edge {
    Pos,
    Neg,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
#[serde(rename_all = "lowercase")]
pub enum Level {
    Low,
    High,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
#[serde(rename_all = "lowercase")]
pub enum ResetKind {
    Sync,
    Async,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Reset {
    /// Module-local signal name.
    pub signal: String,
    pub active: Level,
    pub kind: ResetKind,
    /// Reset value as SystemVerilog literal text, when it is a constant.
    pub value: Option<String>,
}

/// One `always` block run by clock events.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct ClockedProcess {
    /// The `process` number of its assignments.
    pub process: u32,
    /// The events that run the block, except the asynchronous reset its
    /// registers name. With more than one, no single clock loads them.
    pub events: Vec<ClockEvent>,
}

/// One entry of an `always` block's event list.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct ClockEvent {
    /// The event as the RTL writes it: `posedge clk[0]`.
    pub text: String,
    /// The signal the event watches. Left out when the event is more than an
    /// edge of a signal or of one of its bits (an expression, an `iff`, an
    /// event inside the block): Circus does not evaluate it.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub signal: Option<String>,
    /// The watched bit, counted from the least significant, when the event
    /// selects one.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub bit: Option<u32>,
    /// Left out for both edges or any change.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub edge: Option<Edge>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub source: Option<Source>,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Register {
    pub signal: String,
    /// The clock of the first process that writes it. `Module::clocked` says
    /// whether that process, or the signal, has others.
    pub clock: String,
    pub edge: Edge,
    pub reset: Option<Reset>,
    pub source: Option<Source>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
#[serde(rename_all = "lowercase")]
pub enum AssignKind {
    Comb,
    Seq,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Condition {
    pub expr: Expr,
    /// True when the assignment sits on the side where `expr` holds.
    pub taken: bool,
    /// The guard's text: an `if` or `?:` condition, a `case` item's
    /// expressions, or the `case` selector when no earlier item matched.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub source: Option<Source>,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Assignment {
    /// Unique within the graph: `<module>#<n>`.
    pub id: String,
    pub target: String,
    /// `[msb, lsb]` of the target written, or `None` for the whole signal.
    pub bits: Option<[u32; 2]>,
    /// The target is selected by an index the graph does not resolve
    /// (`mem[addr] <= d`): the assignment writes some part of `target`.
    #[serde(default, skip_serializing_if = "is_false")]
    pub indexed: bool,
    pub kind: AssignKind,
    /// True for the reset branch of a register.
    #[serde(default)]
    pub reset: bool,
    /// Every signal read by `rhs` and `conditions`, sorted, deduplicated.
    pub sources: Vec<String>,
    /// Outermost first.
    #[serde(default)]
    pub conditions: Vec<Condition>,
    pub rhs: Expr,
    pub source: Option<Source>,
    /// The statement's source text.
    #[serde(default)]
    pub text: String,
    /// The process that makes this assignment, numbered within the module:
    /// one `always` block, one continuous `assign`, one net initialiser or
    /// one interface port connection. Assignments of one process run in
    /// source order; different processes are independent drivers. Left out
    /// by older graphs, which then count as one process.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub process: Option<u32>,
    /// The selected side of a `?:` this assignment was split from: the range
    /// of its right-hand side within the statement.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub arm: Option<Source>,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Connection {
    pub port: String,
    pub expr: Option<Expr>,
    /// Parent-module signals read or driven by `expr`.
    pub sources: Vec<String>,
    /// The range of the connected expression (`.port(expr)`), when known.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub source: Option<Source>,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Instance {
    pub name: String,
    pub module: String,
    pub connections: Vec<Connection>,
    pub source: Option<Source>,
}

/// An expression the tracer can evaluate. Serialized untagged, as in the
/// contract: `{"sig":..}`, `{"const":..}`, `{"op":..,"args":[..]}`.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
#[serde(untagged)]
pub enum Expr {
    Sig {
        sig: String,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        bits: Option<[u32; 2]>,
    },
    Const {
        #[serde(rename = "const")]
        value: String,
    },
    Opaque {
        op: OpaqueTag,
        text: String,
        #[serde(default)]
        sources: Vec<String>,
    },
    Op {
        op: Op,
        args: Vec<Expr>,
    },
}

/// Marker so `{"op":"opaque",...}` deserializes to `Expr::Opaque`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
#[serde(rename_all = "lowercase")]
pub enum OpaqueTag {
    Opaque,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
#[serde(rename_all = "lowercase")]
pub enum Op {
    Not,
    Bnot,
    Neg,
    And,
    Or,
    Band,
    Bor,
    Bxor,
    Eq,
    Ne,
    /// Case equality `===` (also how a `case` item matches): x and z bits
    /// compare as values, so the result is always 0 or 1.
    Ceq,
    /// Case inequality `!==`.
    Cne,
    Lt,
    Le,
    Gt,
    Ge,
    Add,
    Sub,
    Mul,
    Shl,
    Shr,
    Ashr,
    Concat,
    Repl,
    Cond,
    Redand,
    Redor,
    Redxor,
    Index,
}

impl Module {
    pub fn signal_width(&self, name: &str) -> Option<u32> {
        self.ports
            .iter()
            .find(|p| p.name == name)
            .map(|p| p.width)
            .or_else(|| self.signals.iter().find(|s| s.name == name).map(|s| s.width))
    }

    /// Whether a port or signal is declared signed.
    pub fn signal_signed(&self, name: &str) -> bool {
        self.ports
            .iter()
            .find(|p| p.name == name)
            .map(|p| p.signed)
            .or_else(|| self.signals.iter().find(|s| s.name == name).map(|s| s.signed))
            .unwrap_or(false)
    }

    pub fn register(&self, name: &str) -> Option<&Register> {
        self.registers.iter().find(|r| r.signal == name)
    }

    /// The events that run the clocked process of `a`. `None` for a graph
    /// without `clocked` (its registers name the clock).
    pub fn events_of(&self, a: &Assignment) -> Option<&[ClockEvent]> {
        self.clocked.iter().find(|p| Some(p.process) == a.process).map(|p| p.events.as_slice())
    }

    pub fn assignments_to<'a>(&'a self, name: &'a str) -> impl Iterator<Item = &'a Assignment> + 'a {
        self.assignments.iter().filter(move |a| a.target == name)
    }

    pub fn instance(&self, name: &str) -> Option<&Instance> {
        self.instances.iter().find(|i| i.name == name)
    }
}
