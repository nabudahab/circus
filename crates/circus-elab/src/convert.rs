//! Converts slang's elaborated AST JSON (`slang --ast-json
//! --ast-json-source-info`, slang 12) into the implementation graph.
//!
//! What it recognises:
//! - Ports, nets and variables with widths from their types (packed arrays,
//!   integer types, enums, packed structs and unions, typedefs). A width of
//!   0 means the type could not be sized.
//! - Registers: an `always_ff`, or an `always` whose event list has an edge.
//!   With several events, a block whose every statement is an `if` that
//!   tests one of them (`rst`, `!rst_n`, `~rst_n`, `rst_n == 0`) makes it an
//!   asynchronous reset; the remaining event is the clock. When more than
//!   one remains, or it is not an edge of a signal, `clocked` says so and no
//!   single clock is claimed. With one edge event, a
//!   top-level `if` testing a one-bit signal whose name contains `rst` or
//!   `reset`, one of whose sides assigns only constants, is a synchronous
//!   reset. The reset branch is the side that assigns only constants (when
//!   both or neither do, the side the test selects at the active level).
//!   Polarity comes from the async event edge or the sync test, the reset
//!   value from the constant assigned in the reset branch.
//! - Assignments from continuous assigns, net initialisers, procedural blocks
//!   and interface instance port connections. Conditions come from `if`,
//!   `case` (an `eq` per item, `or` over several items; `default` is the
//!   `or` of all items, not taken) and a `?:` at the top of a right-hand
//!   side, which splits into one assignment per side. `casez`/`casex` item
//!   matches, loops and other statements become opaque conditions.
//! - Struct member selects become bit ranges of the struct signal.
//! - Instances with one connection per port. Interface ports are flattened
//!   into `<port>.<signal>` ports (direction from the modport; `inout` for a
//!   generic interface port), connected to `<instance>.<signal>` in the
//!   parent. An interface instance contributes `<instance>.<signal>` signals
//!   and its own assignments to the module that instantiates it.
//! - Generate blocks prefix names with `<block>.` or `<block>[<index>].`.
//!
//! - Every assignment names its process (always block, continuous assign,
//!   net initialiser, interface connection). A `case` item matches with
//!   `===` and only when no earlier item matched. A read whose value at that
//!   point of a procedural block differs from the waveform's (after a
//!   blocking write in a clocked block, before a later write in a
//!   combinational one) is opaque. A narrowing cast or conversion is a select
//!   of the low bits of a signal, else opaque.
//!
//! Known limitations:
//! - A module elaborated with different parameters gets one key per
//!   parameterization (`stage(W=39)`).
//! - Expressions outside the `Expr` ops (`/`, `%`, `**`, calls, `$signed`,
//!   dynamic part-selects, ...) are `opaque` with their sources.
//! - An expression nested more than `MAX_EXPR_DEPTH` operators deep (a long
//!   `a + b + c + ...` chain) keeps its outer operators; the rest is one
//!   `opaque` expression with its sources.
//! - Writes with a dynamic index (`mem[addr] <= d`) target the whole signal
//!   and have an opaque right-hand side naming the index sources.
//! - Assignments to procedural-local (automatic) variables are left out.
//! - Instance arrays, interface arrays and top-level interface ports are not
//!   expanded. `initial` and `final` blocks are not hardware and are skipped.

use crate::Error;
use circus_core::graph::{
    AssignKind, Assignment, ClockEvent, ClockedProcess, Condition, Connection, Direction, Edge, Expr, ImplGraph, Instance, Level, Module,
    Op, OpaqueTag, Port, Register, Reset, ResetKind, Signal, Source, SCHEMA,
};
use serde_json::Value as J;
use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};
use std::path::Path;

pub fn convert(ast: &J, top: &str, mut files: BTreeMap<String, String>, root: &Path) -> Result<ImplGraph, Error> {
    let design = ast.get("design").unwrap_or(ast);
    // Every file a source range names, including `include`d ones.
    let mut named = BTreeSet::new();
    collect_files(ast, &mut named);
    for f in named {
        if let std::collections::btree_map::Entry::Vacant(e) = files.entry(f) {
            if let Ok(text) = std::fs::read_to_string(root.join(e.key())) {
                e.insert(text);
            }
        }
    }
    let mut index = HashMap::new();
    index_symbols(ast, &mut index);
    let lines = files.iter().map(|(k, v)| (k.clone(), line_starts(v))).collect();
    let mut iface_targets = HashSet::new();
    collect_iface_targets(ast, &mut iface_targets);
    let mut aliases = HashMap::new();
    let mut by_addr: Vec<(u64, &J)> = index.iter().map(|(a, v)| (*a, *v)).collect();
    by_addr.sort_by_key(|(a, _)| *a);
    for (_, sym) in by_addr {
        if kind(sym) == "TypeAlias" {
            if let Some(t) = s(sym, "target") {
                aliases.entry(name(sym).to_string()).or_insert(t);
            }
        }
    }
    let mut cx = Cx {
        index,
        files: &files,
        lines,
        modules: BTreeMap::new(),
        iface_targets,
        aliases,
        specs: Default::default(),
        process: Default::default(),
        blk: Default::default(),
    };
    let top_inst = design
        .get("members")
        .and_then(J::as_array)
        .into_iter()
        .flatten()
        .find(|m| kind(m) == "Instance" && m.get("name").and_then(J::as_str) == Some(top))
        .ok_or_else(|| Error::Ast(format!("no top instance named `{top}`")))?;
    cx.instance_body(top_inst, &HashMap::new())?;
    let modules = std::mem::take(&mut cx.modules);
    Ok(ImplGraph { schema: SCHEMA.to_string(), top: top.to_string(), files, modules })
}

// ---------------------------------------------------------------------------
// JSON helpers

fn kind(v: &J) -> &str {
    v.get("kind").and_then(J::as_str).unwrap_or("")
}

fn name(v: &J) -> &str {
    v.get("name").and_then(J::as_str).unwrap_or("")
}

fn s<'a>(v: &'a J, key: &str) -> Option<&'a str> {
    v.get(key).and_then(J::as_str)
}

fn arr<'a>(v: &'a J, key: &str) -> &'a [J] {
    v.get(key).and_then(J::as_array).map(Vec::as_slice).unwrap_or(&[])
}

/// Splits slang's `"<addr> <name>"` symbol reference.
fn sym_ref(v: &str) -> Option<(u64, &str)> {
    let (a, n) = v.split_once(' ').unwrap_or((v, ""));
    a.parse().ok().map(|a| (a, n))
}

/// Every node under `v`, depth first in document order, without recursion:
/// slang's AST nests one level per statement or operator, so real designs
/// can be deeper than the call stack allows.
fn nodes(v: &J) -> impl Iterator<Item = &J> {
    let mut stack = vec![v];
    std::iter::from_fn(move || {
        let v = stack.pop()?;
        match v {
            J::Object(o) => stack.extend(o.values().rev()),
            J::Array(a) => stack.extend(a.iter().rev()),
            _ => {}
        }
        Some(v)
    })
}

fn index_symbols<'a>(v: &'a J, index: &mut HashMap<u64, &'a J>) {
    for n in nodes(v) {
        if let Some(a) = n.get("addr").and_then(J::as_u64) {
            index.entry(a).or_insert(n);
        }
    }
}

fn collect_files(v: &J, out: &mut BTreeSet<String>) {
    for n in nodes(v) {
        for key in ["source_file", "source_file_start", "source_file_end"] {
            if let Some(f) = s(n, key) {
                out.insert(f.to_string());
            }
        }
    }
}

fn collect_iface_targets(v: &J, out: &mut HashSet<u64>) {
    for n in nodes(v) {
        if let Some((a, _)) = s(n, "ifaceInstance").and_then(sym_ref) {
            out.insert(a);
        }
    }
}

fn line_starts(text: &str) -> Vec<usize> {
    let mut v = vec![0];
    v.extend(text.match_indices('\n').map(|(i, _)| i + 1));
    v
}

fn parse_int(v: &str) -> Option<i64> {
    let v = v.trim();
    if let Ok(i) = v.parse() {
        return Some(i);
    }
    // Sized or based literal: 8'd3, 'h1f, 32'sd5.
    let (_, rest) = v.split_once('\'')?;
    let rest = rest.trim_start_matches(['s', 'S']);
    let (radix, digits) = match rest.chars().next()? {
        'd' | 'D' => (10, &rest[1..]),
        'h' | 'H' => (16, &rest[1..]),
        'b' | 'B' => (2, &rest[1..]),
        'o' | 'O' => (8, &rest[1..]),
        _ => return None,
    };
    i64::from_str_radix(&digits.replace('_', ""), radix).ok()
}

/// The size of a sized literal (`8'hA5` → 8).
fn literal_size(v: &str) -> Option<u32> {
    let (size, rest) = v.trim().split_once('\'')?;
    if rest.is_empty() {
        return None;
    }
    size.trim().parse().ok()
}

fn is_sized_literal(v: &str) -> bool {
    let v = v.trim();
    let Some((size, rest)) = v.split_once('\'') else {
        return false;
    };
    let rest = rest.trim_start_matches(['s', 'S']);
    !size.is_empty()
        && size.chars().all(|c| c.is_ascii_digit())
        && rest.len() > 1
        && "dDhHbBoO".contains(&rest[..1])
        && rest[1..].chars().all(|c| c.is_ascii_hexdigit() || "_xXzZ?".contains(c))
}

fn bin(op: Op, a: Expr, b: Expr) -> Expr {
    Expr::Op { op, args: vec![a, b] }
}

fn un(op: Op, a: Expr) -> Expr {
    Expr::Op { op, args: vec![a] }
}

fn konst(v: impl Into<String>) -> Expr {
    Expr::Const { value: v.into() }
}

fn opaque(text: impl Into<String>, sources: Vec<String>) -> Expr {
    Expr::Opaque { op: OpaqueTag::Opaque, text: text.into(), sources }
}

/// Every signal an expression reads, sorted and deduplicated.
fn expr_sources(e: &Expr, out: &mut BTreeSet<String>) {
    match e {
        Expr::Sig { sig, .. } => {
            out.insert(sig.clone());
        }
        Expr::Const { .. } => {}
        Expr::Opaque { sources, .. } => out.extend(sources.iter().cloned()),
        Expr::Op { args, .. } => args.iter().for_each(|a| expr_sources(a, out)),
    }
}

fn sources_of<'e>(exprs: impl IntoIterator<Item = &'e Expr>) -> Vec<String> {
    let mut out = BTreeSet::new();
    for e in exprs {
        expr_sources(e, &mut out);
    }
    out.into_iter().collect()
}

// ---------------------------------------------------------------------------
// Design walk

/// Operators an `Expr` may nest before the rest becomes opaque. The graph is
/// read back by serde_json with its default limit of 128 nested JSON values
/// (the view bundle), and each `Expr` level takes two of them.
const MAX_EXPR_DEPTH: usize = 48;

/// Statement nesting follows the AST without a bound (a long `else if`
/// chain); recursive statement walks grow their stack on the heap by
/// `STACK_GROW` when less than `STACK_RED_ZONE` is left.
const STACK_RED_ZONE: usize = 64 * 1024;
const STACK_GROW: usize = 1024 * 1024;

struct Cx<'a> {
    index: HashMap<u64, &'a J>,
    files: &'a BTreeMap<String, String>,
    lines: HashMap<String, Vec<usize>>,
    modules: BTreeMap<String, Module>,
    /// Addresses of interface instances some connection names.
    iface_targets: HashSet<u64>,
    /// Typedef name (unqualified) → target type string, for types slang
    /// prints by name.
    aliases: HashMap<String, &'a str>,
    /// Definition name → its parameterizations seen so far.
    specs: std::cell::RefCell<HashMap<String, Vec<Spec>>>,
    /// The process (statement) whose assignments are being converted,
    /// numbered from 1 within the current module.
    process: std::cell::Cell<u32>,
    /// While a procedural block is walked the second time: where it writes.
    blk: std::cell::RefCell<Option<Blk>>,
}

/// The writes of one procedural block, by target, as positions in the
/// block's assignment list. A read whose value at that point of the block
/// differs from the settled waveform value is not evaluable.
struct Blk {
    writes: HashMap<String, Vec<usize>>,
    /// A clocked block: the waveform holds a variable's value from before
    /// the edge, so a read after a blocking write in the block differs. In a
    /// combinational block the waveform holds the settled value, so a read
    /// before a later write differs.
    clocked: bool,
}

impl Blk {
    fn hazard(&self, sig: &str, pos: usize) -> Option<&'static str> {
        let w = self.writes.get(sig)?;
        if self.clocked {
            w.iter().any(|&i| i < pos).then_some("as written earlier in this block, not the value before the edge")
        } else {
            w.iter().any(|&i| i >= pos).then_some("before a later write in this block, not the settled value")
        }
    }

    /// Replaces each read with a hazard by an opaque expression naming it.
    fn mark(&self, e: Expr, pos: usize) -> Expr {
        match e {
            Expr::Sig { sig, bits } => match self.hazard(&sig, pos) {
                Some(why) => {
                    let name = match bits {
                        Some([m, l]) if m == l => format!("{sig}[{m}]"),
                        Some([m, l]) => format!("{sig}[{m}:{l}]"),
                        None => sig.clone(),
                    };
                    opaque(format!("{name} ({why})"), vec![sig])
                }
                None => Expr::Sig { sig, bits },
            },
            Expr::Op { op, args } => Expr::Op { op, args: args.into_iter().map(|a| self.mark(a, pos)).collect() },
            other => other,
        }
    }
}

/// One parameterization of a module: its parameters and the key its body got
/// in `modules`.
type Spec = (Vec<Param>, String);

/// A parameter of an instance body, or an interface port, whose interface
/// instance shapes the body as a parameter does.
#[derive(PartialEq)]
struct Param {
    name: String,
    /// Decides whether two bodies are one parameterization: a value, or a
    /// type with its typedefs followed. May hold slang's symbol addresses.
    value: String,
    /// The value or type as a key shows it.
    shown: String,
}

/// The interface instance and modport a parent connects to an interface port.
#[derive(Clone, Copy)]
struct IfaceConn {
    instance: u64,
    modport: Option<u64>,
}

/// Names visible in one module body.
#[derive(Default, Clone)]
struct Scope {
    /// Symbol address → module-local signal name.
    names: HashMap<u64, String>,
    /// Every local signal name.
    locals: HashSet<String>,
    /// Interface instance address → local prefix (`s`, or a port name).
    ifaces: HashMap<u64, String>,
    /// Local name → declared type string.
    types: HashMap<String, String>,
}

/// The statement an assignment comes from.
struct Stmt<'a> {
    /// The node whose text and lines the assignment reports.
    at: &'a J,
    /// Statement text, when it differs from `at`'s text.
    text: Option<String>,
    reset: bool,
    blocking: bool,
}

/// One event of a procedural block.
struct Event {
    event: ClockEvent,
    /// The signal the event reads, or its text.
    name: String,
    is_edge: bool,
}

/// A raw assignment from a statement walk.
struct Raw<'a> {
    target: String,
    bits: Option<[u32; 2]>,
    /// The target is selected by an index that is not resolved.
    indexed: bool,
    rhs: Expr,
    conditions: Vec<Condition>,
    reset: bool,
    /// The node whose text and lines the assignment reports.
    at: &'a J,
    /// Statement text, when it differs from `at`'s text.
    text: Option<String>,
    /// A blocking (`=`) procedural assignment.
    blocking: bool,
    /// The selected side of a `?:` the assignment was split from.
    arm: Option<&'a J>,
}

impl<'a> Cx<'a> {
    fn lookup(&self, r: &str) -> Option<&'a J> {
        sym_ref(r).and_then(|(a, _)| self.index.get(&a).copied())
    }

    fn body_of(&self, inst: &'a J) -> Option<&'a J> {
        match inst.get("body")? {
            J::String(r) => self.lookup(r),
            b => Some(b),
        }
    }

    /// The port a connection names: slang writes it as a `"<addr> <name>"`
    /// link; older output inlines the symbol.
    fn port_of<'b>(&self, c: &'b J) -> Option<(&'b str, Option<&'a J>)>
    where
        'a: 'b,
    {
        match c.get("port")? {
            J::String(r) => {
                let (_, n) = sym_ref(r)?;
                Some((n, self.lookup(r)))
            }
            p => Some((name(p), None)).filter(|(n, _)| !n.is_empty()),
        }
    }

    /// An instance of an interface: by its definition's kind, or, when the
    /// definition is not in the AST, by having modports or being connected
    /// to an interface port.
    fn is_interface(&self, inst: &J, body: &J) -> bool {
        if let Some(k) = s(body, "definition").and_then(|r| self.lookup(r)).and_then(|d| s(d, "definitionKind")) {
            return k == "Interface";
        }
        arr(body, "members").iter().any(|m| kind(m) == "Modport")
            || inst.get("addr").and_then(J::as_u64).is_some_and(|a| self.iface_targets.contains(&a))
    }

    /// The key of an instance's body in `modules`: its definition name for
    /// the first parameterization, else the name with the parameters that
    /// differ from the first (`r(W=39)`, `r(T=logic[1:0])`).
    fn module_key(&self, inst: &J, body: &J) -> String {
        let def = self.definition_name(body).to_string();
        let mut params = self.params(body);
        // An interface port's members have the widths of the connected
        // interface instance's parameters.
        for c in arr(inst, "connections") {
            let (Some((port, _)), Some(iface)) = (self.port_of(c), s(c, "ifaceInstance").and_then(|r| self.lookup(r))) else { continue };
            let Some(iface_body) = self.body_of(iface) else { continue };
            let inner = self.params(iface_body);
            let name = self.definition_name(iface_body);
            let list = |f: fn(&Param) -> &str| inner.iter().map(|p| format!("{}={}", p.name, f(p))).collect::<Vec<_>>().join(",");
            params.push(Param {
                name: port.to_string(),
                value: format!("{name}({})", list(|p| &p.value)),
                shown: format!("{name}({})", list(|p| &p.shown)),
            });
        }
        let mut specs = self.specs.borrow_mut();
        let seen = specs.entry(def.clone()).or_default();
        if let Some((_, key)) = seen.iter().find(|(p, _)| *p == params) {
            return key.clone();
        }
        let key = match seen.first() {
            None => def.clone(),
            Some((first, _)) => {
                let diff: Vec<String> = params.iter().filter(|p| !first.contains(p)).map(|p| format!("{}={}", p.name, p.shown)).collect();
                let mut key = format!("{def}({})", diff.join(","));
                let mut n = 2;
                while seen.iter().any(|(_, k)| *k == key) {
                    key = format!("{def}({}#{n})", diff.join(","));
                    n += 1;
                }
                key
            }
        };
        seen.push((params, key.clone()));
        key
    }

    /// The value and type parameters of an instance body that an instance
    /// can set, as elaborated.
    fn params(&self, body: &J) -> Vec<Param> {
        arr(body, "members")
            .iter()
            .filter(|m| matches!(kind(m), "Parameter" | "TypeParameter"))
            .filter(|m| m.get("isLocal").and_then(J::as_bool) != Some(true))
            .map(|m| {
                let name = name(m).to_string();
                if kind(m) == "Parameter" {
                    let value = s(m, "value").unwrap_or("").to_string();
                    return Param { name, shown: value.clone(), value };
                }
                // A typedef is its target. An enum stays itself: two enums
                // of one base type differ in their values.
                let written = s(m, "type").or_else(|| s(m, "target")).unwrap_or("");
                let mut t = written;
                while let Some(sym) = self.lookup(t).filter(|x| kind(x) == "TypeAlias") {
                    match s(sym, "target") {
                        Some(next) if next != t => t = next,
                        _ => break,
                    }
                }
                let shown = sym_ref(written).map_or(written, |(_, n)| n);
                Param { name, value: t.trim().to_string(), shown: shown.trim().to_string() }
            })
            .collect()
    }

    fn definition_name<'b>(&self, body: &'b J) -> &'b str {
        s(body, "definition").and_then(|r| sym_ref(r)).map(|(_, n)| n).filter(|n| !n.is_empty()).unwrap_or_else(|| name(body))
    }

    // ----- source text

    fn text(&self, n: &J) -> Option<String> {
        let f = s(n, "source_file_start")?;
        if s(n, "source_file_end") != Some(f) {
            return None;
        }
        let pos = |l: &str, c: &str| -> Option<usize> {
            let l = n.get(l)?.as_u64()? as usize;
            let c = n.get(c)?.as_u64()? as usize;
            Some(self.lines.get(f)?.get(l.checked_sub(1)?)? + c.checked_sub(1)?)
        };
        let a = pos("source_line_start", "source_column_start")?;
        let b = pos("source_line_end", "source_column_end")?;
        self.files.get(f)?.get(a..b).map(str::to_string)
    }

    fn line_text(&self, file: &str, line: u32) -> Option<String> {
        let starts = self.lines.get(file)?;
        let text = self.files.get(file)?;
        let a = *starts.get(line.checked_sub(1)? as usize)?;
        let b = starts.get(line as usize).copied().unwrap_or(text.len());
        Some(text[a..b].trim().to_string())
    }

    fn range_source(&self, n: &J) -> Option<Source> {
        let num = |k: &str| n.get(k).and_then(J::as_u64).map(|v| v as u32);
        let same_file = s(n, "source_file_end").is_none_or(|f| Some(f) == s(n, "source_file_start"));
        Some(Source {
            file: s(n, "source_file_start")?.to_string(),
            line: num("source_line_start")?,
            end_line: num("source_line_end"),
            column: num("source_column_start"),
            end_column: num("source_column_end").filter(|_| same_file),
        })
    }

    /// The range from the start of `a` to the end of `b`, in one file.
    fn range_between(&self, a: &J, b: &J) -> Option<Source> {
        let (a, b) = (self.range_source(a)?, self.range_source(b)?);
        if a.file != b.file {
            return Some(a);
        }
        Some(Source { end_line: b.end_line, end_column: b.end_column, ..a })
    }

    fn symbol_source(&self, n: &J) -> Option<Source> {
        Some(Source {
            file: s(n, "source_file")?.to_string(),
            line: n.get("source_line")?.as_u64()? as u32,
            end_line: None,
            column: None,
            end_column: None,
        })
    }

    /// Starts the next process of the current module.
    fn next_process(&self) {
        self.process.set(self.process.get() + 1);
    }

    /// `e` as read at position `pos` of the procedural block being walked.
    fn at_pos(&self, e: Expr, pos: usize) -> Expr {
        match self.blk.borrow().as_ref() {
            Some(b) => b.mark(e, pos),
            None => e,
        }
    }

    /// Walks a procedural block with `walk`. When a read in the block sees
    /// a value that differs from the waveform's (see [`Blk`]), walks it again
    /// with those reads marked not evaluable.
    fn walk_block(&self, clocked: bool, walk: impl Fn(&mut Vec<Raw<'a>>)) -> Vec<Raw<'a>> {
        let mut first = Vec::new();
        walk(&mut first);
        let mut writes: HashMap<String, Vec<usize>> = HashMap::new();
        for (i, r) in first.iter().enumerate() {
            if !clocked || r.blocking {
                writes.entry(r.target.clone()).or_default().push(i);
            }
        }
        let blk = Blk { writes, clocked };
        let read_hazard = first.iter().enumerate().any(|(i, r)| {
            let mut reads = BTreeSet::new();
            expr_sources(&r.rhs, &mut reads);
            r.conditions.iter().for_each(|c| expr_sources(&c.expr, &mut reads));
            // Conditions are read at or before `i`; the earliest write decides.
            reads.iter().any(|v| blk.writes.contains_key(v) && (blk.hazard(v, i).is_some() || blk.hazard(v, 0).is_some()))
        });
        if !read_hazard {
            return first;
        }
        *self.blk.borrow_mut() = Some(blk);
        let mut second = Vec::new();
        walk(&mut second);
        *self.blk.borrow_mut() = None;
        second
    }

    // ----- types

    /// Follows typedef references to a type string.
    fn resolve_type(&self, t: &str) -> String {
        let mut t = t.trim().to_string();
        for _ in 0..16 {
            let Some((addr, _)) = sym_ref(&t).filter(|(_, n)| !n.is_empty()) else {
                // A typedef printed by name alone.
                if !t.is_empty() && t.chars().all(|c| c.is_ascii_alphanumeric() || c == '_' || c == ':') {
                    let short = t.rsplit("::").next().unwrap_or(&t);
                    if let Some(target) = self.aliases.get(short).filter(|x| x.trim() != t) {
                        t = target.trim().to_string();
                        continue;
                    }
                }
                break;
            };
            let Some(sym) = self.index.get(&addr) else { break };
            let next = match kind(sym) {
                "TypeAlias" => s(sym, "target"),
                "EnumType" => s(sym, "baseType"),
                _ => None,
            };
            match next {
                Some(n) => t = n.trim().to_string(),
                None => break,
            }
        }
        t
    }

    fn type_width(&self, t: &str) -> Option<u32> {
        let t = self.resolve_type(t);
        if sym_ref(&t).is_some_and(|(_, n)| !n.is_empty()) {
            return None;
        }
        // Unpacked dimensions (`$[0:3]`) do not change the element width.
        let t = t.split('$').next().unwrap_or("");
        for (prefix, union) in [("struct packed", false), ("union packed", true)] {
            if let Some(rest) = t.strip_prefix(prefix) {
                let (fields, _) = struct_fields(rest)?;
                let widths: Option<Vec<u32>> = fields.iter().map(|(ft, _)| self.type_width(ft)).collect();
                let widths = widths?;
                let inner = if union { widths.into_iter().max().unwrap_or(0) } else { widths.into_iter().sum() };
                return Some(inner * dims_product(after_braces(rest)?)?);
            }
        }
        if let Some(rest) = t.strip_prefix("enum") {
            // enum{A=2'd0,B=2'd1}name: the size of the first value.
            let (_, v) = rest.split_once('=')?;
            return literal_size(v.split([',', '}']).next()?);
        }
        let t = t.replace(" signed", "").replace(" unsigned", "");
        let base_len = t.find(|c: char| !(c.is_ascii_alphanumeric() || c == '_')).unwrap_or(t.len());
        let (base, dims) = t.split_at(base_len);
        let w = match base {
            "logic" | "bit" | "reg" | "wire" | "tri" | "wand" | "wor" | "uwire" | "supply0" | "supply1" => 1,
            "byte" => 8,
            "shortint" => 16,
            "int" | "integer" => 32,
            "longint" | "time" => 64,
            _ => {
                // A typedef printed by name, `pkg::name[3:0]`.
                let ident = t.find(|c: char| !(c.is_ascii_alphanumeric() || c == '_' || c == ':')).unwrap_or(t.len());
                let (full, dims) = t.split_at(ident);
                let short = full.rsplit("::").next().unwrap_or(full);
                let target = *self.aliases.get(short)?;
                if target.trim() == t.trim() {
                    return None;
                }
                return Some(self.type_width(target)? * dims_product(dims.trim())?);
            }
        };
        Some(w * dims_product(dims.trim())?)
    }

    /// Whether a type string is signed: `logic signed[7:0]`, `int`, `byte`.
    fn signed_type(&self, t: &str) -> bool {
        let t = self.resolve_type(t);
        let first = t.split(|c: char| !c.is_ascii_alphanumeric() && c != '_').next().unwrap_or("");
        let words: Vec<&str> = t.split(|c: char| !c.is_ascii_alphanumeric() && c != '_').collect();
        if words.contains(&"unsigned") {
            return false;
        }
        words.contains(&"signed") || matches!(first, "int" | "integer" | "shortint" | "longint" | "byte")
    }

    /// `[msb, lsb]` of a packed struct member within the whole struct.
    fn member_bits(&self, struct_type: &str, member: &str) -> Option<[u32; 2]> {
        let t = self.resolve_type(struct_type);
        let rest = t.strip_prefix("struct packed")?;
        let (fields, _) = struct_fields(rest)?;
        let widths: Option<Vec<u32>> = fields.iter().map(|(ft, _)| self.type_width(ft)).collect();
        let widths = widths?;
        let total: u32 = widths.iter().sum();
        let mut hi = total;
        for ((_, n), w) in fields.iter().zip(widths) {
            if n == member {
                return Some([hi - 1, hi - w]);
            }
            hi -= w;
        }
        None
    }

    // ----- instances and modules

    /// Converts the body of a module instance, once per definition.
    fn instance_body(&mut self, inst: &'a J, iface_conns: &HashMap<String, IfaceConn>) -> Result<(), Error> {
        let body = self.body_of(inst).ok_or_else(|| Error::Ast(format!("instance `{}` has no body", name(inst))))?;
        let def = self.module_key(inst, body);
        if self.modules.contains_key(&def) {
            return Ok(());
        }
        let declared = self.definition_name(body);
        // Reserve the name so recursive instances stop here.
        self.modules.insert(def.clone(), empty_module(None));
        let mut module = empty_module(self.symbol_source(body));
        module.definition = (declared != def).then(|| declared.to_string());
        let mut scope = Scope::default();
        let members = arr(body, "members");
        self.process.set(0);
        self.declare(members, "", false, iface_conns, &mut scope, &mut module);
        let mut children = Vec::new();
        self.behave(members, "", &scope, &mut module, &mut children);
        for (i, a) in module.assignments.iter_mut().enumerate() {
            a.id = format!("{def}#{}", i + 1);
        }
        self.modules.insert(def, module);
        for (child, conns) in children {
            self.instance_body(child, &conns)?;
        }
        Ok(())
    }

    fn signal(&self, scope: &mut Scope, module: &mut Module, local: String, sym: &J) {
        let t = s(sym, "type").unwrap_or("");
        if let Some(a) = sym.get("addr").and_then(J::as_u64) {
            scope.names.insert(a, local.clone());
        }
        if scope.locals.insert(local.clone()) {
            scope.types.insert(local.clone(), t.to_string());
            module.signals.push(Signal {
                name: local,
                width: self.type_width(t).unwrap_or(0),
                signed: self.signed_type(t),
                source: self.symbol_source(sym),
            });
        }
    }

    /// First pass: names, ports and signals.
    fn declare(
        &self,
        members: &'a [J],
        prefix: &str,
        in_iface: bool,
        iface_conns: &HashMap<String, IfaceConn>,
        scope: &mut Scope,
        module: &mut Module,
    ) {
        // A port's internal variable is the port, wherever slang lists it.
        let port_internal: HashSet<u64> =
            members.iter().filter(|p| kind(p) == "Port").filter_map(|p| s(p, "internalSymbol").and_then(sym_ref).map(|(a, _)| a)).collect();
        for m in members {
            match kind(m) {
                "Port" if !in_iface && prefix.is_empty() => {
                    let local = name(m).to_string();
                    let t = s(m, "type").unwrap_or("");
                    if let Some((a, _)) = s(m, "internalSymbol").and_then(sym_ref) {
                        scope.names.insert(a, local.clone());
                    }
                    scope.locals.insert(local.clone());
                    scope.types.insert(local.clone(), t.to_string());
                    module.ports.push(Port {
                        name: local,
                        dir: direction(s(m, "direction")),
                        width: self.type_width(t).unwrap_or(0),
                        signed: self.signed_type(t),
                        source: self.symbol_source(m),
                    });
                }
                "Net" | "Variable" => {
                    let a = m.get("addr").and_then(J::as_u64);
                    if a.is_some_and(|a| port_internal.contains(&a) || scope.names.contains_key(&a)) {
                        continue; // a port's internal symbol
                    }
                    self.signal(scope, module, format!("{prefix}{}", name(m)), m);
                }
                "InterfacePort" if prefix.is_empty() => {
                    let port = name(m);
                    let Some(conn) = iface_conns.get(port) else {
                        // Not expanded: no connection to read the interface from.
                        module.ports.push(Port {
                            name: port.to_string(),
                            dir: Direction::Inout,
                            width: 0,
                            signed: false,
                            source: self.symbol_source(m),
                        });
                        continue;
                    };
                    scope.ifaces.insert(conn.instance, port.to_string());
                    for (sig, dir, t, addrs) in self.iface_members(*conn) {
                        let local = format!("{port}.{sig}");
                        for a in addrs {
                            scope.names.entry(a).or_insert_with(|| local.clone());
                        }
                        scope.locals.insert(local.clone());
                        scope.types.insert(local.clone(), t.to_string());
                        module.ports.push(Port {
                            name: local,
                            dir,
                            width: self.type_width(t).unwrap_or(0),
                            signed: self.signed_type(t),
                            source: self.symbol_source(m),
                        });
                    }
                }
                "Instance" => {
                    let Some(body) = self.body_of(m) else { continue };
                    if !self.is_interface(m, body) {
                        continue;
                    }
                    let inner = format!("{prefix}{}.", name(m));
                    if let Some(a) = m.get("addr").and_then(J::as_u64) {
                        scope.ifaces.insert(a, inner.trim_end_matches('.').to_string());
                    }
                    let im = arr(body, "members");
                    // Interface ports become signals of the instantiating module.
                    for p in im.iter().filter(|p| kind(p) == "Port") {
                        let local = format!("{inner}{}", name(p));
                        if let Some(internal) = s(p, "internalSymbol").and_then(|r| self.lookup(r)) {
                            self.signal(scope, module, local, internal);
                        }
                    }
                    self.declare(im, &inner, true, iface_conns, scope, module);
                    for mp in im.iter().filter(|p| kind(p) == "Modport") {
                        for mm in arr(mp, "members") {
                            if let (Some(a), Some(internal)) =
                                (mm.get("addr").and_then(J::as_u64), s(mm, "internalSymbol").and_then(sym_ref))
                            {
                                if let Some(n) = scope.names.get(&internal.0).cloned() {
                                    scope.names.insert(a, n);
                                }
                            }
                        }
                    }
                }
                "GenerateBlock" => {
                    if m.get("isUninstantiated").and_then(J::as_bool) == Some(true) {
                        continue;
                    }
                    let inner = if name(m).is_empty() { prefix.to_string() } else { format!("{prefix}{}.", name(m)) };
                    self.declare(arr(m, "members"), &inner, in_iface, iface_conns, scope, module);
                }
                "GenerateBlockArray" => {
                    for (blk, inner) in self.generate_array(m, prefix) {
                        self.declare(arr(blk, "members"), &inner, in_iface, iface_conns, scope, module);
                    }
                }
                _ => {}
            }
        }
    }

    /// The members of a generate loop with their name prefixes.
    fn generate_array(&self, m: &'a J, prefix: &str) -> Vec<(&'a J, String)> {
        let var = s(m, "loopVariable").and_then(sym_ref).map(|(_, n)| n).unwrap_or("");
        let mut out = Vec::new();
        for blk in arr(m, "members").iter().filter(|b| kind(b) == "GenerateBlock") {
            if blk.get("isUninstantiated").and_then(J::as_bool) == Some(true) {
                continue;
            }
            let idx = arr(blk, "members")
                .iter()
                .find(|p| kind(p) == "Parameter" && name(p) == var)
                .and_then(|p| s(p, "value"))
                .map(|v| parse_int(v).map(|i| i.to_string()).unwrap_or_else(|| v.to_string()))
                .or_else(|| blk.get("arrayIndex").or_else(|| blk.get("constructIndex")).map(|v| v.to_string()))
                .unwrap_or_default();
            out.push((blk, format!("{prefix}{}[{idx}].", name(m))));
        }
        out
    }

    /// Signals an interface connection exposes: name, direction, type and the
    /// symbol addresses that refer to it.
    fn iface_members(&self, conn: IfaceConn) -> Vec<(&'a str, Direction, &'a str, Vec<u64>)> {
        let mut out = Vec::new();
        if let Some(mp) = conn.modport.and_then(|a| self.index.get(&a).copied()) {
            for mm in arr(mp, "members").iter().filter(|x| kind(x) == "ModportPort") {
                let mut addrs: Vec<u64> = mm.get("addr").and_then(J::as_u64).into_iter().collect();
                addrs.extend(s(mm, "internalSymbol").and_then(sym_ref).map(|(a, _)| a));
                out.push((name(mm), direction(s(mm, "direction")), s(mm, "type").unwrap_or(""), addrs));
            }
            return out;
        }
        let Some(inst) = self.index.get(&conn.instance).copied() else {
            return out;
        };
        let Some(body) = self.body_of(inst) else { return out };
        let members = arr(body, "members");
        let port_internal: HashSet<u64> =
            members.iter().filter(|p| kind(p) == "Port").filter_map(|p| s(p, "internalSymbol").and_then(sym_ref).map(|(a, _)| a)).collect();
        for v in members.iter().filter(|v| matches!(kind(v), "Net" | "Variable")) {
            let a = v.get("addr").and_then(J::as_u64);
            if a.is_some_and(|a| port_internal.contains(&a)) {
                continue;
            }
            out.push((name(v), Direction::Inout, s(v, "type").unwrap_or(""), a.into_iter().collect()));
        }
        out
    }

    /// Second pass: assignments, registers and instances.
    #[allow(clippy::type_complexity)]
    fn behave(
        &self,
        members: &'a [J],
        prefix: &str,
        scope: &Scope,
        module: &mut Module,
        children: &mut Vec<(&'a J, HashMap<String, IfaceConn>)>,
    ) {
        for m in members {
            match kind(m) {
                "ContinuousAssign" => {
                    let Some(a) = m.get("assignment") else { continue };
                    self.next_process();
                    let text = self.text(a).map(|t| format!("{t};"));
                    let mut raws = Vec::new();
                    self.emit_assign(a, a, text, &[], false, scope, &mut raws);
                    self.push_raws(raws, AssignKind::Comb, module);
                }
                "Net" => {
                    let Some(init) = m.get("initializer") else { continue };
                    let Some(target) = m.get("addr").and_then(J::as_u64).and_then(|a| scope.names.get(&a)) else {
                        continue;
                    };
                    let source = self.symbol_source(m);
                    let text = source.as_ref().and_then(|s| self.line_text(&s.file, s.line));
                    self.next_process();
                    let raw = Raw {
                        target: target.clone(),
                        bits: None,
                        indexed: false,
                        rhs: self.expr(init, scope),
                        conditions: vec![],
                        reset: false,
                        at: init,
                        text,
                        blocking: false,
                        arm: None,
                    };
                    let mut a = self.finish(raw, AssignKind::Comb);
                    a.source = source;
                    module.assignments.push(a);
                }
                "ProceduralBlock" => {
                    self.next_process();
                    self.procedural(m, scope, module)
                }
                "Instance" => {
                    let Some(body) = self.body_of(m) else { continue };
                    if self.is_interface(m, body) {
                        self.iface_instance(m, body, prefix, scope, module, children);
                    } else {
                        let (inst, conns) = self.module_instance(m, body, prefix, scope);
                        module.instances.push(inst);
                        children.push((m, conns));
                    }
                }
                "GenerateBlock" => {
                    if m.get("isUninstantiated").and_then(J::as_bool) == Some(true) {
                        continue;
                    }
                    let inner = if name(m).is_empty() { prefix.to_string() } else { format!("{prefix}{}.", name(m)) };
                    self.behave(arr(m, "members"), &inner, scope, module, children);
                }
                "GenerateBlockArray" => {
                    for (blk, inner) in self.generate_array(m, prefix) {
                        self.behave(arr(blk, "members"), &inner, scope, module, children);
                    }
                }
                _ => {}
            }
        }
    }

    fn iface_instance(
        &self,
        m: &'a J,
        body: &'a J,
        prefix: &str,
        scope: &Scope,
        module: &mut Module,
        children: &mut Vec<(&'a J, HashMap<String, IfaceConn>)>,
    ) {
        let inner = format!("{prefix}{}.", name(m));
        let source = self.symbol_source(m);
        let text = source.as_ref().and_then(|s| self.line_text(&s.file, s.line));
        // slang shares one body between identical interface instances, so
        // rebind the body's symbols to this instance's names.
        let mut own = scope.clone();
        for v in arr(body, "members") {
            let local = match kind(v) {
                "Net" | "Variable" => format!("{inner}{}", name(v)),
                _ => continue,
            };
            if let Some(a) = v.get("addr").and_then(J::as_u64) {
                own.names.insert(a, local);
            }
        }
        let scope = &own;
        // Port connections of an interface instance drive its port signals.
        for c in arr(m, "connections") {
            let (Some((port_name, _)), Some(e)) = (self.port_of(c), c.get("expr")) else { continue };
            let e = if kind(e) == "Assignment" { e.get("left").unwrap_or(e) } else { e };
            self.next_process();
            let raw = Raw {
                target: format!("{inner}{port_name}"),
                bits: None,
                indexed: false,
                rhs: self.expr(e, scope),
                conditions: vec![],
                reset: false,
                at: e,
                text: text.clone(),
                blocking: false,
                arm: None,
            };
            let mut a = self.finish(raw, AssignKind::Comb);
            a.source = source.clone();
            module.assignments.push(a);
        }
        self.behave(arr(body, "members"), &inner, scope, module, children);
    }

    fn module_instance(&self, m: &'a J, body: &'a J, prefix: &str, scope: &Scope) -> (Instance, HashMap<String, IfaceConn>) {
        let mut conns = HashMap::new();
        let mut connections = Vec::new();
        for c in arr(m, "connections") {
            let Some((port_name, port)) = self.port_of(c) else { continue };
            if c.get("ifaceInstance").is_some() || port.is_some_and(|p| kind(p) == "InterfacePort") {
                let Some((inst_addr, inst_name)) = s(c, "ifaceInstance").and_then(sym_ref) else {
                    continue;
                };
                let conn = IfaceConn { instance: inst_addr, modport: s(c, "modport").and_then(sym_ref).map(|(a, _)| a) };
                conns.insert(port_name.to_string(), conn);
                let local = scope.ifaces.get(&inst_addr).cloned().unwrap_or_else(|| inst_name.to_string());
                for (sig, _, _, _) in self.iface_members(conn) {
                    let parent = format!("{local}.{sig}");
                    connections.push(Connection {
                        port: format!("{port_name}.{sig}"),
                        expr: Some(Expr::Sig { sig: parent.clone(), bits: None }),
                        sources: vec![parent],
                        source: None,
                    });
                }
                continue;
            }
            let node = c.get("expr").map(|e| if kind(e) == "Assignment" { e.get("left").unwrap_or(e) } else { e });
            let expr = node.map(|e| self.expr(e, scope));
            let sources = expr.as_ref().map(|e| sources_of([e])).unwrap_or_default();
            connections.push(Connection { port: port_name.to_string(), expr, sources, source: node.and_then(|e| self.range_source(e)) });
        }
        let inst =
            Instance { name: format!("{prefix}{}", name(m)), module: self.module_key(m, body), connections, source: self.symbol_source(m) };
        (inst, conns)
    }

    // ----- procedural blocks and registers

    fn procedural(&self, pb: &'a J, scope: &Scope, module: &mut Module) {
        let pk = s(pb, "procedureKind").unwrap_or("");
        if matches!(pk, "Initial" | "Final") {
            return;
        }
        let Some(body) = pb.get("body") else { return };
        let (timing, stmt) = if kind(body) == "Timed" { (body.get("timing"), body.get("stmt")) } else { (None, Some(body)) };
        let Some(stmt) = stmt else { return };
        let events = if matches!(pk, "AlwaysComb" | "AlwaysLatch") { vec![] } else { self.events(timing, stmt, scope) };
        // A list of levels (`@(a or b)`, `@*`) is combinational; one edge makes the block clocked.
        if !events.iter().any(|e| e.is_edge) {
            let raws = self.walk_block(false, |out| self.walk(stmt, &[], false, scope, out));
            self.push_raws(raws, AssignKind::Comb, module);
            return;
        }

        // Look for a reset: every statement of the block an `if` that tests
        // the same one. The branch that holds the reset is the one that loads
        // only constants; when both or neither do, the one the test selects
        // at the reset's active level. An async reset is active at the level
        // its event reaches (`negedge rst_n`: low), whatever the branch
        // tests, so a mis-polarized `if (rst_n) q <= 0;` stays visible.
        let tops = statements(stmt);
        let tests: Vec<(String, Level, bool, bool)> = tops
            .iter()
            .filter(|top| kind(top) == "Conditional")
            .filter_map(|top| {
                let (sig, level) = self.reset_test(cond_expr(top)?, scope)?;
                Some((sig, level, self.loads_constants(top.get("ifTrue"), scope), self.loads_constants(top.get("ifFalse"), scope)))
            })
            .collect();
        let mut reset: Option<(String, Level, ResetKind)> = None;
        // For each statement, whether its reset branch is the `if` side.
        let mut reset_on_true: Vec<bool> = Vec::new();
        if let Some((sig, level, const_t, const_f)) =
            tests.first().filter(|f| tests.len() == tops.len() && tests.iter().all(|t| t.0 == f.0))
        {
            let event = events.iter().find(|e| e.event.signal.as_ref() == Some(sig) && e.event.bit.is_none());
            if let Some(edge) = event.and_then(|e| e.event.edge).filter(|_| events.len() > 1) {
                let active = if edge == Edge::Neg { Level::Low } else { Level::High };
                reset_on_true = tests.iter().map(|(_, level, t, f)| if t != f { *t } else { *level == active }).collect();
                reset = Some((sig.clone(), active, ResetKind::Async));
            } else if events.len() == 1 && tops.len() == 1 && (*const_t || *const_f) && self.sync_reset_like(sig, scope) {
                reset_on_true = vec![*const_t];
                let active = if *const_t { *level } else { flip(*level) };
                reset = Some((sig.clone(), active, ResetKind::Sync));
            }
        }
        let raws = self.walk_block(true, |out| {
            if reset.is_none() {
                return self.walk(stmt, &[], false, scope, out);
            }
            for (top, on_true) in tops.iter().zip(&reset_on_true) {
                let c = self.at_pos(self.expr(cond_expr(top).unwrap_or(&J::Null), scope), out.len());
                let at = cond_expr(top).and_then(|x| self.range_source(x));
                if let Some(t) = top.get("ifTrue") {
                    self.walk(t, &[cond(c.clone(), true, at.clone())], *on_true, scope, out);
                }
                if let Some(f) = top.get("ifFalse") {
                    self.walk(f, &[cond(c, false, at)], !*on_true, scope, out);
                }
            }
        });
        let is_reset = |e: &ClockEvent| {
            reset.as_ref().is_some_and(|(sig, _, k)| *k == ResetKind::Async && e.signal.as_ref() == Some(sig) && e.bit.is_none())
        };
        let events: Vec<Event> = events.into_iter().filter(|e| !is_reset(&e.event)).collect();
        // The clock a register names: `clocked` says when it is not the only event.
        let Some((clock, edge)) = events.first().map(|e| (e.name.clone(), e.event.edge.unwrap_or(Edge::Pos))) else { return };
        if raws.is_empty() {
            return; // Assertions and messages: it writes no signal.
        }
        module.clocked.push(ClockedProcess { process: self.process.get(), events: events.into_iter().map(|e| e.event).collect() });
        // One register per target, in first-assignment order.
        let mut order: Vec<String> = Vec::new();
        for r in &raws {
            if !order.contains(&r.target) {
                order.push(r.target.clone());
            }
        }
        for target in order {
            if module.registers.iter().any(|r| r.signal == target) {
                continue;
            }
            let reset_value = raws.iter().rfind(|r| r.reset && r.target == target && r.bits.is_none()).and_then(|r| match &r.rhs {
                Expr::Const { value } => Some(value.clone()),
                _ => None,
            });
            let in_reset = raws.iter().any(|r| r.reset && r.target == target);
            module.registers.push(Register {
                signal: target.clone(),
                clock: clock.clone(),
                edge,
                reset: reset.as_ref().filter(|_| in_reset).map(|(sig, level, k)| Reset {
                    signal: sig.clone(),
                    active: *level,
                    kind: *k,
                    value: reset_value,
                }),
                source: self.symbol_source(pb),
            });
        }
        self.push_raws(raws, AssignKind::Seq, module);
    }

    /// The events that run a procedural block: its event list, and any edge
    /// its statements wait for.
    fn events(&self, timing: Option<&'a J>, stmt: &'a J, scope: &Scope) -> Vec<Event> {
        fn list(t: &J) -> &[J] {
            if kind(t) == "EventList" {
                arr(t, "events")
            } else {
                std::slice::from_ref(t)
            }
        }
        // Only statements wait: an assertion's clocking does not run the block.
        let waits = nodes(stmt).filter(|n| kind(n) == "Timed").filter_map(|n| n.get("timing")).flat_map(list);
        let inner = waits.filter(|e| s(e, "edge").is_some_and(|e| e != "None"));
        timing
            .into_iter()
            .flat_map(list)
            .map(|ev| (ev, true))
            .chain(inner.map(|ev| (ev, false)))
            .filter(|(ev, _)| kind(ev) == "SignalEvent")
            .filter_map(|(ev, in_list)| {
                let e = ev.get("expr")?;
                let (edge, word, is_edge) = match s(ev, "edge") {
                    Some("PosEdge") => (Some(Edge::Pos), "posedge ", true),
                    Some("NegEdge") => (Some(Edge::Neg), "negedge ", true),
                    Some("BothEdges") => (None, "edge ", true),
                    _ => (None, "", false),
                };
                let watched = match self.expr(e, scope) {
                    Expr::Sig { sig, bits: None } => Some((sig, None)),
                    Expr::Sig { sig, bits: Some([m, l]) } if m == l => Some((sig, Some(m))),
                    _ => None,
                };
                let iff = ev.get("iff");
                let mut text = format!("{word}{}", self.text(e).unwrap_or_default());
                if let Some(c) = iff {
                    text.push_str(&format!(" iff {}", self.text(c).unwrap_or_default()));
                }
                let name = watched.as_ref().map(|(sig, _)| sig.clone()).or_else(|| self.base_signal(e, scope));
                let (signal, bit) = watched.filter(|_| in_list && iff.is_none()).unzip();
                let source = self.range_source(e);
                let name = name.unwrap_or_else(|| text.clone());
                Some(Event { event: ClockEvent { text, signal, bit: bit.flatten(), edge, source }, name, is_edge })
            })
            .collect()
    }

    fn local_sig(&self, e: &J, scope: &Scope) -> Option<String> {
        match self.expr(e, scope) {
            Expr::Sig { sig, bits: None } => Some(sig),
            _ => None,
        }
    }

    /// `rst` → high, `!rst_n` / `~rst_n` / `rst_n == 0` → low.
    fn reset_test(&self, c: &J, scope: &Scope) -> Option<(String, Level)> {
        let c = strip_conv(c);
        match kind(c) {
            "NamedValue" | "HierarchicalValue" => Some((self.local_sig(c, scope)?, Level::High)),
            "UnaryOp" if matches!(s(c, "op"), Some("LogicalNot" | "BitwiseNot")) => {
                let (sig, l) = self.reset_test(c.get("operand")?, scope)?;
                Some((sig, flip(l)))
            }
            "BinaryOp" if matches!(s(c, "op"), Some("Equality" | "Inequality" | "CaseEquality" | "CaseInequality")) => {
                let (l, r) = (c.get("left")?, c.get("right")?);
                let (sig_side, val) = match (self.local_sig(strip_conv(l), scope), self.local_sig(strip_conv(r), scope)) {
                    (Some(sig), None) => (sig, r),
                    (None, Some(sig)) => (sig, l),
                    _ => return None,
                };
                let v = parse_int(&self.const_text(val)?)?;
                let level = match v {
                    0 => Level::Low,
                    1 => Level::High,
                    _ => return None,
                };
                let eq = matches!(s(c, "op"), Some("Equality" | "CaseEquality"));
                Some((sig_side, if eq { level } else { flip(level) }))
            }
            _ => None,
        }
    }

    /// A one-bit signal whose name contains `rst` or `reset`.
    fn sync_reset_like(&self, sig: &str, scope: &Scope) -> bool {
        let lower = sig.rsplit('.').next().unwrap_or(sig).to_ascii_lowercase();
        if !(lower.contains("rst") || lower.contains("reset")) {
            return false;
        }
        scope.types.get(sig).and_then(|t| self.type_width(t)) == Some(1)
    }

    /// Whether a branch assigns, and assigns only constants.
    fn loads_constants(&self, branch: Option<&'a J>, scope: &Scope) -> bool {
        let Some(b) = branch else { return false };
        let mut raws = Vec::new();
        self.walk(b, &[], true, scope, &mut raws);
        !raws.is_empty() && raws.iter().all(|r| matches!(r.rhs, Expr::Const { .. }))
    }

    // ----- statements

    fn walk(&self, st: &'a J, conds: &[Condition], reset: bool, scope: &Scope, out: &mut Vec<Raw<'a>>) {
        stacker::maybe_grow(STACK_RED_ZONE, STACK_GROW, || self.walk_now(st, conds, reset, scope, out));
    }

    fn walk_now(&self, st: &'a J, conds: &[Condition], reset: bool, scope: &Scope, out: &mut Vec<Raw<'a>>) {
        match kind(st) {
            "Block" => {
                if let Some(b) = st.get("body") {
                    self.walk(b, conds, reset, scope, out);
                }
            }
            "List" => arr(st, "list").iter().for_each(|x| self.walk(x, conds, reset, scope, out)),
            "Timed" => {
                if let Some(b) = st.get("stmt") {
                    self.walk(b, conds, reset, scope, out);
                }
            }
            "ExpressionStatement" => {
                if let Some(e) = st.get("expr").filter(|e| kind(e) == "Assignment") {
                    self.emit_assign(e, st, self.text(st), conds, reset, scope, out);
                }
            }
            "Conditional" => {
                let c = self.at_pos(self.expr(cond_expr(st).unwrap_or(&J::Null), scope), out.len());
                let at = cond_expr(st).and_then(|x| self.range_source(x));
                if let Some(t) = st.get("ifTrue") {
                    self.walk(t, &with(conds, cond(c.clone(), true, at.clone())), reset, scope, out);
                }
                if let Some(f) = st.get("ifFalse") {
                    self.walk(f, &with(conds, cond(c, false, at)), reset, scope, out);
                }
            }
            "Case" => {
                // An item matches with case equality (`===`), and the first
                // matching item wins: each item also requires that no
                // earlier item matched.
                let wildcard = s(st, "condition").unwrap_or("Normal") != "Normal";
                let pos = out.len();
                let sel = st.get("expr").unwrap_or(&J::Null);
                let sel_e = self.at_pos(self.expr(sel, scope), pos);
                let sel_at = self.range_source(sel);
                let mut all = Vec::new();
                for item in arr(st, "items") {
                    let exprs = arr(item, "expressions");
                    let item_at = match (exprs.first(), exprs.last()) {
                        (Some(a), Some(b)) => self.range_between(a, b),
                        _ => None,
                    };
                    let matches: Vec<Expr> = exprs
                        .iter()
                        .map(|x| {
                            let item_e = self.at_pos(self.expr(x, scope), pos);
                            if wildcard {
                                let text = format!("{} matches {}", self.text(sel).unwrap_or_default(), self.text(x).unwrap_or_default());
                                opaque(text, sources_of([&sel_e, &item_e]))
                            } else {
                                bin(Op::Ceq, sel_e.clone(), item_e)
                            }
                        })
                        .collect();
                    if matches.is_empty() {
                        continue;
                    }
                    let mut guard = conds.to_vec();
                    if !all.is_empty() {
                        guard.push(cond(any_of(all.clone()), false, sel_at.clone()));
                    }
                    guard.push(cond(any_of(matches.clone()), true, item_at));
                    all.extend(matches);
                    if let Some(b) = item.get("stmt") {
                        self.walk(b, &guard, reset, scope, out);
                    }
                }
                if let Some(d) = st.get("defaultCase") {
                    if all.is_empty() {
                        self.walk(d, conds, reset, scope, out);
                    } else {
                        self.walk(d, &with(conds, cond(any_of(all), false, sel_at)), reset, scope, out);
                    }
                }
            }
            "Empty" | "VariableDeclaration" | "Return" | "Break" | "Continue" => {}
            other => {
                // Loops and anything else: keep the assignments inside, under
                // an opaque condition naming the statement.
                let head = match (self.text(st), st.get("body").and_then(|b| self.text(b))) {
                    (Some(t), Some(b)) => t.split(&b).next().unwrap_or(&t).trim().to_string(),
                    (Some(t), None) => t.lines().next().unwrap_or("").trim().to_string(),
                    _ => other.to_string(),
                };
                let mut reads = BTreeSet::new();
                for key in ["stopExpr", "count", "cond", "expr", "loopVariable"] {
                    if let Some(x) = st.get(key) {
                        expr_sources(&self.expr(x, scope), &mut reads);
                    }
                }
                let at = self.range_source(st).map(|r| Source { end_line: None, column: None, end_column: None, ..r });
                let c = cond(opaque(head, reads.into_iter().collect()), true, at);
                let inner = with(conds, c);
                if let Some(b) = st.get("body") {
                    self.walk(b, &inner, reset, scope, out);
                } else {
                    let mut found = Vec::new();
                    find_assignments(st, &mut found);
                    for e in found {
                        self.emit_assign(e, e, self.text(e).map(|t| format!("{t};")), &inner, reset, scope, out);
                    }
                }
            }
        }
    }

    /// One assignment expression, split on a top-level `?:` and on a
    /// concatenated left-hand side.
    #[allow(clippy::too_many_arguments)]
    fn emit_assign(
        &self,
        a: &'a J,
        at: &'a J,
        text: Option<String>,
        conds: &[Condition],
        reset: bool,
        scope: &Scope,
        out: &mut Vec<Raw<'a>>,
    ) {
        let (Some(lhs), Some(rhs)) = (a.get("left"), a.get("right")) else { return };
        let stmt = Stmt { at, text, reset, blocking: !a.get("isNonBlocking").and_then(J::as_bool).unwrap_or(false) };
        self.emit_split(lhs, rhs, None, &stmt, conds.to_vec(), scope, out);
    }

    #[allow(clippy::too_many_arguments)]
    fn emit_split(
        &self,
        lhs: &'a J,
        rhs: &'a J,
        arm: Option<&'a J>,
        stmt: &Stmt<'a>,
        conds: Vec<Condition>,
        scope: &Scope,
        out: &mut Vec<Raw<'a>>,
    ) {
        stacker::maybe_grow(STACK_RED_ZONE, STACK_GROW, || self.emit_split_now(lhs, rhs, arm, stmt, conds, scope, out));
    }

    #[allow(clippy::too_many_arguments)]
    fn emit_split_now(
        &self,
        lhs: &'a J,
        rhs: &'a J,
        arm: Option<&'a J>,
        stmt: &Stmt<'a>,
        conds: Vec<Condition>,
        scope: &Scope,
        out: &mut Vec<Raw<'a>>,
    ) {
        let pos = out.len();
        let r = strip_conv(rhs);
        if kind(r) == "ConditionalOp" && r.get("constant").is_none() && arr(r, "conditions").len() == 1 {
            if let (Some(c), Some(t), Some(f)) = (cond_expr(r), r.get("left"), r.get("right")) {
                let at = self.range_source(c);
                let c = self.at_pos(self.expr(c, scope), pos);
                self.emit_split(lhs, t, Some(t), stmt, with(&conds, cond(c.clone(), true, at.clone())), scope, out);
                self.emit_split(lhs, f, Some(f), stmt, with(&conds, cond(c, false, at)), scope, out);
                return;
            }
        }
        let text = &stmt.text;
        let lhs_s = strip_conv(lhs);
        // A conversion to the target's own width changes nothing the
        // assignment's truncation does not: leave it out so the right-hand
        // side stays evaluable.
        let lhs_width = s(lhs_s, "type").and_then(|t| self.type_width(t));
        let mut rhs_n = rhs;
        while kind(rhs_n) == "Conversion" && lhs_width.is_some() && s(rhs_n, "type").and_then(|t| self.type_width(t)) == lhs_width {
            match rhs_n.get("operand") {
                Some(o) => rhs_n = o,
                None => break,
            }
        }
        let rhs_e = self.at_pos(self.expr(rhs_n, scope), pos);
        let raw = |target: String, bits: Option<[u32; 2]>, indexed: bool, rhs: Expr| Raw {
            target,
            bits,
            indexed,
            rhs,
            conditions: conds.clone(),
            reset: stmt.reset,
            at: stmt.at,
            text: text.clone(),
            blocking: stmt.blocking,
            arm,
        };
        if kind(lhs_s) == "Concatenation" {
            // `{a, b} = x`: each target gets the whole right-hand side, opaque.
            let whole = text.clone().unwrap_or_default();
            for op in arr(lhs_s, "operands") {
                if let Some((target, bits, extra)) = self.target(op, scope) {
                    let mut srcs = sources_of([&rhs_e]);
                    let indexed = extra.is_some();
                    srcs.extend(extra.unwrap_or_default());
                    srcs.sort();
                    srcs.dedup();
                    out.push(raw(target, bits, indexed, opaque(whole.clone(), srcs)));
                }
            }
            return;
        }
        let Some((target, bits, extra)) = self.target(lhs_s, scope) else { return };
        let indexed = extra.is_some();
        let rhs_e = match extra {
            None => rhs_e,
            Some(extra) => {
                let mut srcs = sources_of([&rhs_e]);
                srcs.extend(extra);
                srcs.sort();
                srcs.dedup();
                opaque(text.clone().unwrap_or_default(), srcs)
            }
        };
        out.push(raw(target, bits, indexed, rhs_e));
    }

    /// The written signal, its bits and, for a target selected by a variable
    /// index (`rf[rd]`), the signals that select it: the bits written are
    /// then unknown and the whole signal is the target.
    #[allow(clippy::type_complexity)]
    fn target(&self, lhs: &J, scope: &Scope) -> Option<(String, Option<[u32; 2]>, Option<Vec<String>>)> {
        if let Expr::Sig { sig, bits } = self.expr(lhs, scope) {
            return Some((sig, bits, None));
        }
        if let Some(sig) = self.only_element(lhs, scope) {
            return Some((sig, None, None));
        }
        let by: Vec<Expr> = selectors(lhs).into_iter().map(|x| self.expr(x, scope)).collect();
        Some((self.base_signal(lhs, scope)?, None, Some(sources_of(&by))))
    }

    /// The array `e` selects the one element of (`stages[0]` of
    /// `work_t stages [1]`): the element is all of it.
    fn only_element(&self, e: &J, scope: &Scope) -> Option<String> {
        let e = strip_conv(e);
        let (v, sel) = (strip_conv(e.get("value")?), e.get("selector")?);
        if kind(e) != "ElementSelect" || !matches!(kind(v), "NamedValue" | "HierarchicalValue") {
            return None;
        }
        // The dimension follows the element type's name, which resolving drops.
        let dims = |t: &str| t.rfind("$[").map(|i| t[i + 1..].to_string());
        let ty = s(v, "type")?;
        let dim = &dims(ty).or_else(|| dims(&self.resolve_type(ty)))?;
        let only = first_dim(dim).filter(|(a, b)| a == b && dims_product(dim) == Some(1))?.0;
        (self.const_text(sel).and_then(|c| parse_int(&c)) == Some(only)).then(|| self.local_sig(v, scope)).flatten()
    }

    fn base_signal(&self, e: &J, scope: &Scope) -> Option<String> {
        let e = strip_conv(e);
        match kind(e) {
            "NamedValue" | "HierarchicalValue" => self.local_sig(e, scope),
            "RangeSelect" | "ElementSelect" | "MemberAccess" => self.base_signal(e.get("value")?, scope),
            _ => None,
        }
    }

    fn push_raws(&self, raws: Vec<Raw<'a>>, k: AssignKind, module: &mut Module) {
        for r in raws {
            module.assignments.push(self.finish(r, k));
        }
    }

    fn finish(&self, r: Raw<'a>, kind: AssignKind) -> Assignment {
        let sources = sources_of(std::iter::once(&r.rhs).chain(r.conditions.iter().map(|c| &c.expr)));
        let text = r.text.or_else(|| self.text(r.at)).unwrap_or_default();
        Assignment {
            id: String::new(),
            target: r.target,
            bits: r.bits,
            indexed: r.indexed,
            kind,
            reset: r.reset,
            sources,
            conditions: r.conditions,
            rhs: r.rhs,
            source: self.range_source(r.at),
            text,
            process: Some(self.process.get()),
            arm: r.arm.and_then(|a| self.range_source(a)),
        }
    }

    // ----- expressions

    /// Literal text for a constant node: the source text when it is a sized
    /// literal of the same size, otherwise slang's constant value.
    fn const_text(&self, n: &J) -> Option<String> {
        let c = s(n, "constant").or_else(|| {
            let inner = strip_conv(n);
            match kind(inner) {
                "IntegerLiteral" | "UnbasedUnsizedIntegerLiteral" => s(inner, "value"),
                _ => None,
            }
        })?;
        if let Some(src) = self.text(n) {
            let src = src.trim();
            if is_sized_literal(src) && literal_size(src) == literal_size(c) {
                return Some(src.to_string());
            }
        }
        Some(c.to_string())
    }

    fn opaque_of(&self, n: &J, scope: &Scope) -> Expr {
        let mut srcs = BTreeSet::new();
        self.reads(n, scope, &mut srcs);
        opaque(self.text(n).unwrap_or_else(|| kind(n).to_string()), srcs.into_iter().collect())
    }

    /// Signals read anywhere under a node, including the module signals a
    /// called function reads in its body.
    fn reads(&self, n: &J, scope: &Scope, out: &mut BTreeSet<String>) {
        let mut stack = vec![n];
        let mut called = BTreeSet::new();
        while let Some(n) = stack.pop() {
            match n {
                J::Object(o) => {
                    if kind(n) == "Call" {
                        let sub = s(n, "subroutine").and_then(sym_ref).map(|(a, _)| a);
                        if let Some(body) = sub.filter(|a| called.insert(*a)).and_then(|a| self.index.get(&a)) {
                            stack.push(body);
                        }
                    }
                    if kind(n) == "Assignment" && n.get("op").is_none() {
                        // A plain assignment (in a called function) writes
                        // its left side: only what selects the target is read.
                        if let Some(l) = n.get("left") {
                            stack.extend(selectors(l));
                        }
                        stack.extend(n.get("right"));
                        continue;
                    }
                    if matches!(kind(n), "NamedValue" | "HierarchicalValue") {
                        // Resolve the name directly: going through `expr`
                        // would come back here for a name that is not a
                        // signal (a procedural loop variable) and never end.
                        if n.get("constant").is_none() {
                            out.extend(self.named(n, scope));
                        }
                        continue;
                    }
                    stack.extend(o.values());
                }
                J::Array(a) => stack.extend(a),
                _ => {}
            }
        }
    }

    /// The module-local signal a `NamedValue` or `HierarchicalValue` names,
    /// if it names one. A hierarchical reference (`out.valid`) is resolved by
    /// its text first: slang shares symbols between identical bodies.
    fn named(&self, n: &J, scope: &Scope) -> Option<String> {
        if kind(n) == "HierarchicalValue" {
            if let Some(t) = self.text(n).map(|t| t.split_whitespace().collect::<String>()) {
                if scope.locals.contains(&t) {
                    return Some(t);
                }
            }
        }
        let (a, _) = s(n, "symbol").and_then(sym_ref)?;
        scope.names.get(&a).cloned()
    }

    fn expr(&self, n: &J, scope: &Scope) -> Expr {
        self.expr_at(n, scope, 0)
    }

    /// `expr` for a node `depth` operators below the expression's root.
    /// Past `MAX_EXPR_DEPTH` the rest of the tree is one opaque expression.
    fn expr_at(&self, n: &J, scope: &Scope, depth: usize) -> Expr {
        if n.get("constant").is_some() {
            if let Some(c) = self.const_text(n) {
                return konst(c);
            }
        }
        let leaf = matches!(kind(n), "NamedValue" | "HierarchicalValue" | "IntegerLiteral" | "UnbasedUnsizedIntegerLiteral");
        if !leaf && depth >= MAX_EXPR_DEPTH {
            return self.opaque_of(n, scope);
        }
        let depth = depth + 1;
        let arg = |k: &str| n.get(k).map(|x| self.expr_at(x, scope, depth));
        match kind(n) {
            "Conversion" => {
                let Some(o) = n.get("operand") else { return self.opaque_of(n, scope) };
                let inner = self.expr_at(o, scope, depth);
                let width = |x: &J| s(x, "type").and_then(|t| self.type_width(t));
                match (width(n), width(o)) {
                    // A narrowing cast or conversion keeps the low bits: a
                    // select of a signal, otherwise not evaluated.
                    (Some(to), Some(from)) if to < from && to > 0 => match inner {
                        Expr::Sig { sig, bits: None } => Expr::Sig { sig, bits: Some([to - 1, 0]) },
                        Expr::Sig { sig, bits: Some([m, l]) } if m >= l => Expr::Sig { sig, bits: Some([l + to - 1, l]) },
                        Expr::Const { .. } | Expr::Opaque { .. } => inner,
                        _ => self.opaque_of(n, scope),
                    },
                    _ => inner,
                }
            }
            "IntegerLiteral" | "UnbasedUnsizedIntegerLiteral" => match self.const_text(n) {
                Some(c) => konst(c),
                None => self.opaque_of(n, scope),
            },
            "NamedValue" | "HierarchicalValue" => {
                if let Some(sig) = self.named(n, scope) {
                    return Expr::Sig { sig, bits: None };
                }
                let sym = s(n, "symbol").and_then(sym_ref).and_then(|(a, _)| self.index.get(&a));
                if let Some(v) = sym.filter(|s| matches!(kind(s), "EnumValue" | "Parameter")).and_then(|s| s.get("value")) {
                    if let Some(v) = v.as_str() {
                        return konst(v);
                    }
                }
                self.opaque_of(n, scope)
            }
            "UnaryOp" => {
                let Some(a) = arg("operand") else { return self.opaque_of(n, scope) };
                match s(n, "op").unwrap_or("") {
                    "LogicalNot" => un(Op::Not, a),
                    "BitwiseNot" => un(Op::Bnot, a),
                    "Minus" => un(Op::Neg, a),
                    "Plus" => a,
                    "BitwiseAnd" => un(Op::Redand, a),
                    "BitwiseOr" => un(Op::Redor, a),
                    "BitwiseXor" => un(Op::Redxor, a),
                    "BitwiseNand" => un(Op::Not, un(Op::Redand, a)),
                    "BitwiseNor" => un(Op::Not, un(Op::Redor, a)),
                    "BitwiseXnor" => un(Op::Not, un(Op::Redxor, a)),
                    _ => self.opaque_of(n, scope),
                }
            }
            "BinaryOp" => {
                let (Some(l), Some(r)) = (arg("left"), arg("right")) else {
                    return self.opaque_of(n, scope);
                };
                let op = match s(n, "op").unwrap_or("") {
                    "Add" => Op::Add,
                    "Subtract" => Op::Sub,
                    "Multiply" => Op::Mul,
                    "BinaryAnd" => Op::Band,
                    "BinaryOr" => Op::Bor,
                    "BinaryXor" => Op::Bxor,
                    "BinaryXnor" => return un(Op::Bnot, bin(Op::Bxor, l, r)),
                    "Equality" => Op::Eq,
                    "Inequality" => Op::Ne,
                    "CaseEquality" => Op::Ceq,
                    "CaseInequality" => Op::Cne,
                    "LessThan" => Op::Lt,
                    "LessThanEqual" => Op::Le,
                    "GreaterThan" => Op::Gt,
                    "GreaterThanEqual" => Op::Ge,
                    "LogicalAnd" => Op::And,
                    "LogicalOr" => Op::Or,
                    "LogicalShiftLeft" | "ArithmeticShiftLeft" => Op::Shl,
                    "LogicalShiftRight" => Op::Shr,
                    "ArithmeticShiftRight" => Op::Ashr,
                    _ => return self.opaque_of(n, scope),
                };
                bin(op, l, r)
            }
            "ConditionalOp" => {
                let c = cond_expr(n).map(|c| self.expr_at(c, scope, depth));
                match (c, arg("left"), arg("right")) {
                    (Some(c), Some(l), Some(r)) if arr(n, "conditions").len() == 1 => Expr::Op { op: Op::Cond, args: vec![c, l, r] },
                    _ => self.opaque_of(n, scope),
                }
            }
            "Concatenation" => {
                Expr::Op { op: Op::Concat, args: arr(n, "operands").iter().map(|x| self.expr_at(x, scope, depth)).collect() }
            }
            "Replication" => match (arg("count"), arg("concat")) {
                (Some(c), Some(v)) => bin(Op::Repl, c, v),
                _ => self.opaque_of(n, scope),
            },
            "ElementSelect" => self.element_select(n, scope, depth),
            "RangeSelect" => self.range_select(n, scope, depth),
            "MemberAccess" => {
                let (Some(v), Some(m)) = (n.get("value"), s(n, "member").and_then(sym_ref)) else {
                    return self.opaque_of(n, scope);
                };
                if let Expr::Sig { sig, bits: None } = self.expr_at(v, scope, depth) {
                    let t = s(v, "type").unwrap_or("");
                    if let Some(bits) = self.member_bits(t, m.1) {
                        return Expr::Sig { sig, bits: Some(bits) };
                    }
                }
                self.opaque_of(n, scope)
            }
            _ => self.opaque_of(n, scope),
        }
    }

    fn element_select(&self, n: &J, scope: &Scope, depth: usize) -> Expr {
        let (Some(v), Some(sel)) = (n.get("value"), n.get("selector")) else {
            return self.opaque_of(n, scope);
        };
        let base = self.expr_at(v, scope, depth);
        let unpacked = s(v, "type").is_some_and(|t| self.resolve_type(t).contains("$["));
        let idx = self.expr_at(sel, scope, depth);
        if let (Expr::Sig { sig, bits }, false) = (&base, unpacked) {
            return self.packed_element(n, v, sig, *bits, &idx).unwrap_or_else(|| self.opaque_of(n, scope));
        }
        if unpacked {
            return bin(Op::Index, base, idx);
        }
        self.opaque_of(n, scope)
    }

    /// The outermost packed dimension `[a:b]` of `v`'s type and the width of
    /// one element. None when they do not fit the type's width, or the bits
    /// `base_bits` that `v` already selects.
    fn packed_dim(&self, v: &J, base_bits: Option<[u32; 2]>) -> Option<(i64, i64, u32)> {
        let t = s(v, "type")?;
        let total = self.type_width(t)?;
        // A type without dimensions (`int`, a packed struct) selects as [width-1:0].
        let (a, b) = first_dim(&self.resolve_type(t)).unwrap_or((i64::from(total) - 1, 0));
        let count = u32::try_from((a - b).unsigned_abs() + 1).ok()?;
        let whole = base_bits.is_none_or(|[m, l]| m >= l && m - l + 1 == total);
        (whole && total > 0 && total % count == 0).then_some((a, b, total / count))
    }

    /// One element of a packed array (`grid[1]`, `grid[1][2]`, `d[3]`),
    /// read from `sig` or from its bits `base_bits`: a bit range for a
    /// constant index, an `index` per element bit for a variable one. None
    /// when the selected dimension or the element width is unknown.
    fn packed_element(&self, n: &J, v: &J, sig: &str, base_bits: Option<[u32; 2]>, idx: &Expr) -> Option<Expr> {
        let (a, b, w) = self.packed_dim(v, base_bits)?;
        if s(n, "type").and_then(|t| self.type_width(t)) != Some(w) {
            return None;
        }
        if let Expr::Const { value } = idx {
            let i = parse_int(value)?;
            return Some(Expr::Sig { sig: sig.to_string(), bits: Some(packed_bits((a, b, w), base_bits, i, i)?) });
        }
        let base = Expr::Sig { sig: sig.to_string(), bits: base_bits };
        // Position of the element counted from the least significant one.
        let pos = match (a >= b, b) {
            // A narrow signed index is widened first: -1 selects nothing.
            (true, 0) if n.get("selector").and_then(|x| s(x, "type")).is_some_and(|t| self.signed_type(t)) => {
                bin(Op::Sub, idx.clone(), konst("0"))
            }
            (true, 0) => idx.clone(),
            (true, b) => bin(Op::Sub, idx.clone(), konst(b.to_string())),
            (false, b) => bin(Op::Sub, konst(b.to_string()), idx.clone()),
        };
        if w == 1 {
            return Some(bin(Op::Index, base, pos));
        }
        // Bit k of the element is bit pos * w + k of the base, most significant
        // first. Widened first: an index out of range must stay out of range
        // (it reads x), not wrap round to another element.
        let wide = Expr::Op { op: Op::Concat, args: vec![konst("32'd0"), pos] };
        let scaled = bin(Op::Mul, wide, konst(w.to_string()));
        let bits = (0..w).rev().map(|k| bin(Op::Index, base.clone(), bin(Op::Add, scaled.clone(), konst(k.to_string())))).collect();
        Some(Expr::Op { op: Op::Concat, args: bits })
    }

    fn range_select(&self, n: &J, scope: &Scope, depth: usize) -> Expr {
        let (Some(v), Some(l), Some(r)) = (n.get("value"), n.get("left"), n.get("right")) else {
            return self.opaque_of(n, scope);
        };
        let unpacked = s(v, "type").is_some_and(|t| self.resolve_type(t).contains("$["));
        let (Expr::Sig { sig, bits: base_bits }, false) = (self.expr_at(v, scope, depth), unpacked) else {
            return self.opaque_of(n, scope);
        };
        let ci = |x: &J| self.const_text(x).and_then(|c| parse_int(&c));
        let (Some(i), Some(j), Some(dim)) = (ci(l), ci(r), self.packed_dim(v, base_bits)) else {
            return self.opaque_of(n, scope);
        };
        let (i, j) = match s(n, "selectionKind").unwrap_or("Simple") {
            "Simple" => (i, j),
            "IndexedUp" => (i, i + j - 1),
            "IndexedDown" => (i, i - j + 1),
            _ => return self.opaque_of(n, scope),
        };
        match packed_bits(dim, base_bits, i, j) {
            Some(bits) => Expr::Sig { sig, bits: Some(bits) },
            None => self.opaque_of(n, scope),
        }
    }
}

/// The bits of elements `i` to `j` (either order) of a packed dimension
/// `[a:b]` whose elements are `w` bits wide, counted from the signal's least
/// significant bit. None when an index is outside the dimension.
fn packed_bits((a, b, w): (i64, i64, u32), base_bits: Option<[u32; 2]>, i: i64, j: i64) -> Option<[u32; 2]> {
    let pos = |i: i64| {
        let inside = (a.min(b)..=a.max(b)).contains(&i);
        inside.then(|| (i - b).unsigned_abs() as u32)
    };
    let (p, q) = (pos(i)?, pos(j)?);
    let lo = base_bits.map_or(0, |[_, l]| l);
    Some([lo + p.max(q) * w + w - 1, lo + p.min(q) * w])
}

fn empty_module(source: Option<Source>) -> Module {
    Module {
        definition: None,
        source,
        ports: vec![],
        signals: vec![],
        registers: vec![],
        clocked: vec![],
        assignments: vec![],
        instances: vec![],
    }
}

fn direction(d: Option<&str>) -> Direction {
    match d {
        Some("In") => Direction::In,
        Some("Out") => Direction::Out,
        _ => Direction::Inout,
    }
}

fn flip(l: Level) -> Level {
    match l {
        Level::Low => Level::High,
        Level::High => Level::Low,
    }
}

fn cond(expr: Expr, taken: bool, source: Option<Source>) -> Condition {
    Condition { expr, taken, source }
}

fn with(conds: &[Condition], c: Condition) -> Vec<Condition> {
    let mut v = conds.to_vec();
    v.push(c);
    v
}

/// `a || b || c` as nested binary `or`s, as the contract's operators take two arguments.
fn any_of(v: Vec<Expr>) -> Expr {
    v.into_iter().reduce(|a, b| Expr::Op { op: Op::Or, args: vec![a, b] }).expect("any_of needs an operand")
}

/// The index and range expressions inside an assignment target
/// (`m[i].f[j +: 2]` gives `i` and `j`).
fn selectors(mut n: &J) -> Vec<&J> {
    let mut out = Vec::new();
    loop {
        match kind(n) {
            "ElementSelect" => out.extend(n.get("selector")),
            "RangeSelect" => out.extend([n.get("left"), n.get("right")].into_iter().flatten()),
            "MemberAccess" | "Conversion" => {}
            _ => return out,
        }
        match n.get("value").or_else(|| n.get("operand")) {
            Some(v) => n = v,
            None => return out,
        }
    }
}

/// The guard of an `if` or `?:`; several (`&&&`) are not split.
fn cond_expr(n: &J) -> Option<&J> {
    arr(n, "conditions").first()?.get("expr")
}

fn strip_conv(mut n: &J) -> &J {
    while kind(n) == "Conversion" {
        match n.get("operand") {
            Some(o) => n = o,
            None => break,
        }
    }
    n
}

/// The statements of a block, without `begin`/`end` around them.
fn statements(mut n: &J) -> Vec<&J> {
    loop {
        match kind(n) {
            "Block" | "Timed" => match n.get("body").or_else(|| n.get("stmt")) {
                Some(b) => n = b,
                None => return vec![n],
            },
            "List" => {
                let real: Vec<&J> = arr(n, "list").iter().filter(|x| !matches!(kind(x), "Empty" | "VariableDeclaration")).collect();
                match real.as_slice() {
                    [one] => n = one,
                    _ => return real,
                }
            }
            _ => return vec![n],
        }
    }
}

/// The outermost `Assignment` nodes under `v`, in document order.
fn find_assignments<'a>(v: &'a J, out: &mut Vec<&'a J>) {
    let mut stack = vec![v];
    while let Some(v) = stack.pop() {
        match v {
            J::Object(_) if kind(v) == "Assignment" => out.push(v),
            J::Object(o) => stack.extend(o.values().rev()),
            J::Array(a) => stack.extend(a.iter().rev()),
            _ => {}
        }
    }
}

/// Splits `{logic[3:0] tag;logic ok;}name` into `(type, name)` fields and the
/// text after the closing brace.
fn struct_fields(t: &str) -> Option<(Vec<(String, String)>, &str)> {
    let t = t.trim_start();
    let t = t.strip_prefix("signed").or_else(|| t.strip_prefix("unsigned")).unwrap_or(t).trim_start();
    let body = t.strip_prefix('{')?;
    let mut depth = 0usize;
    let mut fields = Vec::new();
    let mut cur = String::new();
    for (i, c) in body.char_indices() {
        match c {
            '{' => {
                depth += 1;
                cur.push(c);
            }
            '}' if depth == 0 => return Some((fields, &body[i + 1..])),
            '}' => {
                depth -= 1;
                cur.push(c);
            }
            ';' if depth == 0 => {
                let f = cur.trim();
                let (ty, n) = f.rsplit_once(' ')?;
                fields.push((ty.trim().to_string(), n.trim().to_string()));
                cur.clear();
            }
            _ => cur.push(c),
        }
    }
    None
}

fn after_braces(t: &str) -> Option<&str> {
    let (_, rest) = struct_fields(t)?;
    // `name[3:0]`: packed dimensions of a struct array follow its name.
    Some(rest.find('[').map(|i| &rest[i..]).unwrap_or(""))
}

/// The first (outermost) packed dimension of a type string:
/// `logic[1:0][2:0]` gives (1, 0), `pkg::t[3:0]` gives (3, 0). None for a
/// type without dimensions after its name.
fn first_dim(t: &str) -> Option<(i64, i64)> {
    let named = t.rfind('}').map_or(t, |i| &t[i + 1..]);
    let dims = &named[named.find('[')?..];
    let (a, b) = dims[1..].split_once(']')?.0.split_once(':')?;
    Some((a.trim().parse().ok()?, b.trim().parse().ok()?))
}

/// The product of packed dimensions `[7:0][3:0]`; 1 for none.
fn dims_product(d: &str) -> Option<u32> {
    let mut d = d.trim();
    let mut w = 1u32;
    while let Some(rest) = d.strip_prefix('[') {
        let (inner, after) = rest.split_once(']')?;
        let (a, b) = inner.split_once(':')?;
        let (a, b): (i64, i64) = (a.trim().parse().ok()?, b.trim().parse().ok()?);
        w = w.checked_mul(((a - b).unsigned_abs() + 1) as u32)?;
        d = after.trim_start();
    }
    d.is_empty().then_some(w)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn widths_from_type_strings() {
        assert_eq!(dims_product(""), Some(1));
        assert_eq!(dims_product("[7:0]"), Some(8));
        assert_eq!(dims_product("[3:0][7:0]"), Some(32));
        assert_eq!(dims_product("[0:3]"), Some(4));
        assert_eq!(first_dim("logic[1:0][2:0]"), Some((1, 0)));
        assert_eq!(first_dim("logic signed[0:3]"), Some((0, 3)));
        assert_eq!(first_dim("logic"), None);
        assert_eq!(first_dim("pkg::t[3:0]"), Some((3, 0)));
        assert_eq!(first_dim("int"), None);
        assert_eq!(first_dim("struct packed{logic[3:0] tag;logic ok;}s$1"), None);
        // [7:4]: bit 5 is the second from the bottom; [0:3]: bit 0 is the top one.
        assert_eq!(packed_bits((7, 4, 1), None, 5, 5), Some([1, 1]));
        assert_eq!(packed_bits((0, 3, 1), None, 0, 1), Some([3, 2]));
        assert_eq!(packed_bits((1, 0, 3), None, 1, 1), Some([5, 3]));
        assert_eq!(packed_bits((2, 0, 1), Some([5, 3]), 2, 2), Some([5, 5]));
        assert_eq!(packed_bits((3, 0, 1), None, 4, 4), None);
        let (f, rest) = struct_fields("{logic[3:0] tag;logic ok;}misc_pkg::s$1").unwrap();
        assert_eq!(f, vec![("logic[3:0]".into(), "tag".into()), ("logic".into(), "ok".into())]);
        assert_eq!(rest, "misc_pkg::s$1");
    }

    #[test]
    fn literals() {
        assert!(is_sized_literal("8'hA5"));
        assert!(is_sized_literal("4'b1??0"));
        assert!(!is_sized_literal("'0"));
        assert!(!is_sized_literal("`LEAF_RESET"));
        assert_eq!(parse_int("8'd165"), Some(165));
        assert_eq!(parse_int("32'sd5"), Some(5));
        assert_eq!(parse_int("7"), Some(7));
        assert_eq!(literal_size("8'd3"), Some(8));
    }
}
