//! Which clock launches and which captures each bit of a signal, derived from
//! the implementation graph. Paths are followed by bit range, so a vector
//! whose lanes belong to different clocks keeps them apart.

use crate::eval::{expr_text, is_signed, self_width, Env, Value};
use crate::graph::{AssignKind, Assignment, ClockEvent, Connection, Direction, Expr, ImplGraph, Instance, Module, Op};
use std::collections::{BTreeMap, BTreeSet};

/// `[msb, lsb]`.
pub type Range = [u32; 2];

/// The clock of a register, named in one module.
#[derive(Debug, Clone, PartialEq, Eq, PartialOrd, Ord)]
pub enum Clock {
    /// One bit of a net, at its driver: wiring (`assign ck = clks[0];`) is
    /// followed, so two names of one bit are one clock. The last field is
    /// false for a net of one bit, whose name needs no select.
    Net(String, u32, bool),
    /// Made inside a child instance: `u_div.ck`.
    Made(String),
    /// An expression on a clock port (`.clk(ck & en)`). The same text is the
    /// same clock; whether it is another clock is not known.
    Expr(String),
    /// Why no single clock is known.
    Unknown(String),
}

impl Clock {
    pub fn text(&self) -> String {
        match self {
            Clock::Net(n, b, true) => format!("{n}[{b}]"),
            Clock::Net(n, _, false) => n.clone(),
            Clock::Made(n) => format!("@{n}"),
            Clock::Expr(t) => format!("({t})"),
            Clock::Unknown(_) => "unknown".into(),
        }
    }

    /// Whether `self` and `other` are one clock, or why that is not known.
    fn same(&self, other: &Clock) -> Result<bool, String> {
        match (self, other) {
            (Clock::Unknown(why), _) | (_, Clock::Unknown(why)) => Err(why.clone()),
            (Clock::Expr(a), b) | (b, Clock::Expr(a)) if *b != Clock::Expr(a.clone()) => {
                Err(format!("the clock expression `{a}` is not compared with the clock {}", b.text()))
            }
            (a, b) => Ok(a == b),
        }
    }
}

/// Bits that one clock launches (a register, a child's output) or captures.
#[derive(Debug, Clone, PartialEq, Eq, PartialOrd, Ord)]
pub struct Lane {
    pub bits: Range,
    pub clock: Clock,
}

/// Bits of a signal that a register loads.
#[derive(Debug, Clone, PartialEq, Eq, PartialOrd, Ord)]
struct Load {
    bits: Range,
    /// The register, or the node of the child input it lies behind.
    at: String,
    clock: Clock,
}

/// A combinational path between two bit ranges. `mapped`: bit for bit, the
/// ranges being equally wide; otherwise every bit depends on every bit.
#[derive(Debug, Clone, PartialEq, Eq, PartialOrd, Ord)]
struct Arc {
    src: String,
    src_bits: Range,
    dst: String,
    dst_bits: Range,
    mapped: bool,
}

/// One end of a path: a register that launches or captures the bits `bits`
/// of the signal the search began at.
#[derive(Debug, Clone, PartialEq, Eq, PartialOrd, Ord)]
pub struct End {
    pub bits: Range,
    pub clock: Clock,
    /// The register, or the node (see [`node`]) of the child port it is behind.
    pub at: String,
}

/// A place a search has reached.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Reached {
    at: String,
    at_bits: Range,
    /// The bits of the signal the search began at, bit for bit when `mapped`.
    pub bits: Range,
    mapped: bool,
}

#[derive(Debug, Default)]
pub struct Search {
    pub ends: Vec<End>,
    reached: Vec<Reached>,
}

impl Search {
    /// The bits of the starting signal that reach `at`.
    pub fn bits_at<'a>(&'a self, at: &'a str) -> impl Iterator<Item = Range> + 'a {
        self.reached.iter().filter(move |r| r.at == at).map(|r| r.bits)
    }
}

/// What comparing the launching with the capturing registers of a path gives.
#[derive(Debug, Default)]
pub struct Compared {
    /// The bits launched by one clock and captured by another.
    pub crossing: Vec<Range>,
    /// The clocks at either end of those bits.
    pub launch: BTreeSet<Clock>,
    pub capture: BTreeSet<Clock>,
    /// Why some pair of registers could not be compared.
    pub unknown: Option<String>,
    /// Whether any bit has a register at both ends.
    pub any: bool,
}

/// Compares the registers at both ends, bit range by bit range.
pub fn compare(launch: &[End], capture: &[End]) -> Compared {
    let mut out = Compared::default();
    let mut bits: BTreeSet<Range> = BTreeSet::new();
    for l in launch {
        for c in capture {
            let Some(shared) = overlap(l.bits, c.bits) else { continue };
            out.any = true;
            match l.clock.same(&c.clock) {
                Ok(true) => {}
                Ok(false) => {
                    bits.insert(shared);
                }
                Err(why) => {
                    out.unknown.get_or_insert(why);
                }
            }
        }
    }
    out.crossing = union(bits);
    let on = |ends: &[End]| -> BTreeSet<Clock> {
        ends.iter().filter(|e| out.crossing.iter().any(|b| overlap(*b, e.bits).is_some())).map(|e| e.clock.clone()).collect()
    };
    (out.launch, out.capture) = (on(launch), on(capture));
    out
}

/// The name of child port `inst.port` as a place on a path.
pub fn node(inst: &str, port: &str) -> String {
    format!("{inst}:{port}")
}

pub fn overlap(a: Range, b: Range) -> Option<Range> {
    let r = [a[0].min(b[0]), a[1].max(b[1])];
    (r[0] >= r[1]).then_some(r)
}

/// Joins touching ranges, most significant first.
fn union(bits: impl IntoIterator<Item = Range>) -> Vec<Range> {
    let mut all: Vec<Range> = bits.into_iter().collect();
    all.sort_by_key(|r| r[1]);
    let mut out: Vec<Range> = Vec::new();
    for r in all {
        match out.last_mut() {
            Some(last) if r[1] <= last[0].saturating_add(1) => last[0] = last[0].max(r[0]),
            _ => out.push(r),
        }
    }
    out.reverse();
    out
}

/// `name`, or its parts `name[7:4], name[0]` when `bits` is not all of it.
pub fn bits_text(name: &str, width: Option<u32>, bits: &[Range]) -> String {
    if bits.is_empty() || bits == [full(width)] {
        return name.to_string();
    }
    let part = |[m, l]: &Range| if m == l { format!("{name}[{m}]") } else { format!("{name}[{m}:{l}]") };
    bits.iter().map(part).collect::<Vec<_>>().join(", ")
}

/// Clock names, sorted, for a message.
pub fn clocks_text(clocks: &BTreeSet<Clock>) -> String {
    let names: BTreeSet<String> = clocks.iter().map(Clock::text).collect();
    names.into_iter().collect::<Vec<_>>().join(", ")
}

/// Every bit of a signal; an unknown width is as wide as any.
pub fn full(width: Option<u32>) -> Range {
    [width.and_then(|w| w.checked_sub(1)).unwrap_or(u32::MAX), 0]
}

/// Where a net's value comes from when it is plain wiring: target bits,
/// source signal and its bits. `None`: driven by logic.
type Wire = (Range, Option<(String, Range)>);

/// The clocked paths of one module.
#[derive(Debug, Clone, Default)]
pub struct ModClocks {
    arcs: Vec<Arc>,
    /// Arcs by source and by destination.
    from: BTreeMap<String, Vec<usize>>,
    to: BTreeMap<String, Vec<usize>>,
    /// Register bits, and child outputs launched inside the child.
    lanes: BTreeMap<String, Vec<Lane>>,
    /// What registers load, here and behind child inputs.
    loads: BTreeMap<String, Vec<Load>>,
    /// For parents: the bits of each output that a register launches, and of
    /// each input that one captures.
    launch: BTreeMap<String, Vec<Lane>>,
    capture: BTreeMap<String, Vec<Lane>>,
    /// For parents: combinational paths from inputs to outputs.
    paths: Vec<Arc>,
}

struct Widths<'a>(&'a Module);

impl Env for Widths<'_> {
    fn value(&mut self, _: &str) -> Result<Value, String> {
        Err("no waveform".into())
    }
    fn width(&self, name: &str) -> Option<u32> {
        self.0.signal_width(name)
    }
    fn signed(&self, name: &str) -> bool {
        self.0.signal_signed(name)
    }
}

/// One signal range read by an expression and the result bits it decides.
#[derive(Debug, Clone)]
struct Read {
    sig: String,
    bits: Range,
    out: Range,
    mapped: bool,
}

fn len(r: Range) -> u32 {
    (r[0] - r[1]).saturating_add(1)
}

/// The lowest `n` bits of `r`.
fn low(r: Range, n: u32) -> Range {
    [r[0].min(r[1].saturating_add(n - 1)), r[1]]
}

/// Lists what decides the bits `out` of a value assigned from `e`.
fn reads(m: &Module, e: &Expr, out: Range, acc: &mut Vec<Read>) {
    let env = Widths(m);
    let every = |e: &Expr, out: Range, acc: &mut Vec<Read>| {
        each_signal(e, &mut |sig, bits| {
            let bits = bits.map(|[a, b]| [a.max(b), a.min(b)]).unwrap_or_else(|| full(m.signal_width(sig)));
            acc.push(Read { sig: sig.to_string(), bits, out, mapped: false });
        });
    };
    let width = self_width(e, &env).ok().filter(|w| *w > 0);
    let Some(width) = width else { return every(e, out, acc) };
    if width < len(out) && is_signed(e, &env) {
        // Sign extension: the top bit decides every bit above.
        every(e, [out[0], out[1] + width], acc);
    }
    let out = low(out, width);
    match e {
        Expr::Const { .. } => {}
        Expr::Sig { sig, bits } => {
            let bits = bits.map(|[a, b]| [a.max(b), a.min(b)]).unwrap_or([width - 1, 0]);
            acc.push(Read { sig: sig.clone(), bits: low(bits, len(out)), out, mapped: true });
        }
        Expr::Op { op: Op::Concat, args } => join(m, args, out, acc),
        Expr::Op { op: Op::Repl, args } if args.len() > 1 => {
            let each = args[1..].iter().filter_map(|a| self_width(a, &env).ok()).sum::<u32>().max(1);
            let mut at = out[1];
            while at <= out[0] {
                join(m, &args[1..], [out[0], at], acc);
                at += each;
            }
        }
        Expr::Op { op: Op::Cond, args } if args.len() == 3 => {
            every(&args[0], out, acc);
            reads(m, &args[1], out, acc);
            reads(m, &args[2], out, acc);
        }
        Expr::Op { op: Op::Bnot | Op::Band | Op::Bor | Op::Bxor, args } => args.iter().for_each(|a| reads(m, a, out, acc)),
        _ => every(e, out, acc),
    }
}

/// `args` side by side in `out`, the last one lowest.
fn join(m: &Module, args: &[Expr], out: Range, acc: &mut Vec<Read>) {
    let mut at = out[1];
    for a in args.iter().rev() {
        let w = self_width(a, &Widths(m)).unwrap_or(0);
        if w > 0 && at <= out[0] {
            reads(m, a, low([out[0], at], w), acc);
        }
        at = at.saturating_add(w);
    }
}

fn each_signal(e: &Expr, f: &mut impl FnMut(&str, Option<Range>)) {
    match e {
        Expr::Sig { sig, bits } => f(sig, *bits),
        Expr::Const { .. } => {}
        Expr::Opaque { sources, .. } => sources.iter().for_each(|s| f(s, None)),
        Expr::Op { args, .. } => args.iter().for_each(|a| each_signal(a, f)),
    }
}

/// Everything that decides the bits `a` writes, guards included.
fn assignment_reads(m: &Module, a: &Assignment) -> Vec<Read> {
    let out = a.bits.map(|[x, y]| [x.max(y), x.min(y)]).unwrap_or_else(|| full(m.signal_width(&a.target)));
    let mut acc = Vec::new();
    if !a.indexed {
        reads(m, &a.rhs, out, &mut acc);
    }
    let mut named: BTreeSet<String> = BTreeSet::new();
    if !a.indexed {
        each_signal(&a.rhs, &mut |s, _| {
            named.insert(s.to_string());
        });
    }
    for c in &a.conditions {
        each_signal(&c.expr, &mut |s, bits| {
            named.insert(s.to_string());
            let bits = bits.map(|[x, y]| [x.max(y), x.min(y)]).unwrap_or_else(|| full(m.signal_width(s)));
            acc.push(Read { sig: s.to_string(), bits, out, mapped: false });
        });
    }
    // Reads the expressions do not show, such as those of a called function.
    for s in a.sources.iter().filter(|s| !named.contains(*s)) {
        acc.push(Read { sig: s.clone(), bits: full(m.signal_width(s)), out, mapped: false });
    }
    acc
}

/// What is on the bits of a child port: an expression, or the one signal of a
/// graph that gives only `sources`.
fn connection_expr(c: &Connection) -> Option<Expr> {
    match (&c.expr, c.sources.as_slice()) {
        (Some(e), _) => Some(e.clone()),
        (None, [s]) => Some(Expr::Sig { sig: s.clone(), bits: None }),
        _ => None,
    }
}

/// Signals, slices and concatenations (constants included) only.
fn is_wiring(e: &Expr) -> bool {
    match e {
        Expr::Sig { .. } | Expr::Const { .. } => true,
        Expr::Op { op: Op::Concat, args } => args.iter().all(is_wiring),
        _ => false,
    }
}

struct Names<'a> {
    m: &'a Module,
    wires: BTreeMap<String, Vec<Wire>>,
}

impl<'a> Names<'a> {
    fn new(m: &'a Module) -> Names<'a> {
        let mut wires: BTreeMap<String, Vec<Wire>> = BTreeMap::new();
        for a in m.assignments.iter().filter(|a| a.kind == AssignKind::Comb) {
            let out = a.bits.unwrap_or_else(|| full(m.signal_width(&a.target)));
            let list = wires.entry(a.target.clone()).or_default();
            if a.conditions.is_empty() && !a.indexed && is_wiring(&a.rhs) {
                let mut acc = Vec::new();
                reads(m, &a.rhs, out, &mut acc);
                list.extend(acc.into_iter().map(|r| (r.out, r.mapped.then_some((r.sig, r.bits)))));
            } else {
                list.push((out, None));
            }
        }
        Names { m, wires }
    }

    /// The bit that drives bit `bit` of `sig` through plain wiring.
    fn net(&self, sig: &str, bit: u32) -> Clock {
        let mut seen = BTreeSet::new();
        let mut at = (sig.to_string(), bit);
        loop {
            if !seen.insert(at.clone()) {
                // A wiring loop has no driver: its smallest name stands for it.
                at = seen.into_iter().min().unwrap_or(at);
                break;
            }
            let Some(list) = self.wires.get(&at.0) else { break };
            let mut on = list.iter().filter(|(out, _)| overlap(*out, [at.1, at.1]).is_some());
            let (Some((out, Some((s, bits)))), None) = (on.next(), on.next()) else { break };
            at = (s.clone(), bits[1] + (at.1 - out[1]));
        }
        let wide = self.m.signal_width(&at.0) != Some(1);
        Clock::Net(at.0, at.1, wide)
    }

    /// The clock of the block that makes `a`.
    fn of(&self, a: &Assignment) -> Clock {
        match self.m.events_of(a) {
            Some([ClockEvent { signal: Some(s), bit, .. }]) => self.net(s, bit.unwrap_or(0)),
            Some(events) => {
                let list = events.iter().map(|e| format!("`{}`", e.text)).collect::<Vec<_>>().join(", ");
                Clock::Unknown(if events.len() == 1 {
                    format!("the block that writes {} runs at {list}, which Circus does not evaluate", a.target)
                } else {
                    format!("the block that writes {} runs at each of {list}", a.target)
                })
            }
            None => match self.m.register(&a.target) {
                Some(r) => self.net(&r.clock, 0),
                None => Clock::Unknown(format!("no clock is recorded for {}", a.target)),
            },
        }
    }

    /// Clock `c` of `inst`'s module, named in this module.
    fn lift(&self, inst: &Instance, c: &Clock) -> Clock {
        let name = &inst.name;
        match c {
            Clock::Net(port, bit, _) => {
                let expr = inst.connections.iter().find(|x| &x.port == port).and_then(connection_expr);
                let Some(expr) = expr else { return Clock::Made(format!("{name}.{}", c.text())) };
                if !is_wiring(&expr) {
                    return Clock::Expr(if *bit == 0 { expr_text(&expr) } else { format!("{} bit {bit}", expr_text(&expr)) });
                }
                let mut acc = Vec::new();
                reads(self.m, &expr, [u32::MAX, 0], &mut acc);
                match acc.iter().find(|r| r.mapped && overlap(r.out, [*bit, *bit]).is_some()) {
                    Some(r) => self.net(&r.sig, r.bits[1] + (bit - r.out[1])),
                    None => Clock::Made(format!("{name}.{}", c.text())),
                }
            }
            Clock::Made(n) => Clock::Made(format!("{name}.{n}")),
            Clock::Expr(t) => Clock::Expr(format!("{t} in {name}")),
            Clock::Unknown(why) => Clock::Unknown(format!("{why} (in {name})")),
        }
    }
}

impl ModClocks {
    pub fn new(graph: &ImplGraph, m: &Module, done: &BTreeMap<String, super::net::ModNet>) -> ModClocks {
        let mut out = ModClocks::default();
        let names = Names::new(m);
        for a in &m.assignments {
            let all = assignment_reads(m, a);
            if a.kind == AssignKind::Comb {
                for r in all {
                    out.arc(Arc { src: r.sig, src_bits: r.bits, dst: a.target.clone(), dst_bits: r.out, mapped: r.mapped });
                }
                continue;
            }
            let clock = names.of(a);
            let bits = a.bits.unwrap_or_else(|| full(m.signal_width(&a.target)));
            out.lanes.entry(a.target.clone()).or_default().push(Lane { bits, clock: clock.clone() });
            // The clock and the reset select no data.
            let reg = m.register(&a.target);
            let control: BTreeSet<&str> = reg
                .iter()
                .flat_map(|r| [Some(r.clock.as_str()), r.reset.as_ref().map(|x| x.signal.as_str())])
                .chain(m.events_of(a).unwrap_or_default().iter().map(|e| e.signal.as_deref()))
                .flatten()
                .collect();
            for r in all.into_iter().filter(|r| !control.contains(r.sig.as_str())) {
                out.loads.entry(r.sig).or_default().push(Load { bits: r.bits, at: a.target.clone(), clock: clock.clone() });
            }
        }
        for r in &m.registers {
            let clock = names.net(&r.clock, 0);
            let lanes = out.lanes.entry(r.signal.clone()).or_default();
            if lanes.is_empty() {
                lanes.push(Lane { bits: full(m.signal_width(&r.signal)), clock });
            }
        }
        for inst in &m.instances {
            out.instance(graph, m, &names, inst, done);
        }
        for list in out.lanes.values_mut() {
            list.sort();
            list.dedup();
        }
        for list in out.loads.values_mut() {
            list.sort();
            list.dedup();
        }
        out.export(m, &names);
        out
    }

    fn arc(&mut self, a: Arc) {
        self.from.entry(a.src.clone()).or_default().push(self.arcs.len());
        self.to.entry(a.dst.clone()).or_default().push(self.arcs.len());
        self.arcs.push(a);
    }

    /// Joins `inst` to the nets on its ports.
    fn instance(&mut self, graph: &ImplGraph, m: &Module, names: &Names, inst: &Instance, done: &BTreeMap<String, super::net::ModNet>) {
        let child = done.get(&inst.module).map(|n| &n.clocks);
        let ports = graph.modules.get(&inst.module).map(|c| c.ports.as_slice()).unwrap_or_default();
        for c in &inst.connections {
            let port = ports.iter().find(|p| p.name == c.port);
            let at = node(&inst.name, &c.port);
            let every = full(port.map(|p| p.width));
            let mut acc = Vec::new();
            match connection_expr(c) {
                Some(e) => reads(m, &e, every, &mut acc),
                None => {
                    acc.extend(c.sources.iter().map(|s| Read { sig: s.clone(), bits: full(m.signal_width(s)), out: every, mapped: false }));
                }
            }
            let dir = port.map(|p| p.dir);
            for r in &acc {
                if dir != Some(Direction::Out) {
                    self.arc(Arc { src: r.sig.clone(), src_bits: r.bits, dst: at.clone(), dst_bits: r.out, mapped: r.mapped });
                }
                if dir != Some(Direction::In) && (r.mapped || connection_expr(c).is_none_or(|e| !is_wiring(&e))) {
                    self.arc(Arc { src: at.clone(), src_bits: r.out, dst: r.sig.clone(), dst_bits: r.bits, mapped: r.mapped });
                }
            }
            let Some(child) = child else {
                // Not analysed: it instantiates itself.
                let clock = Clock::Unknown(format!("the clocks of {} are unknown: a child module instantiates itself", inst.name));
                self.lanes.entry(at.clone()).or_default().push(Lane { bits: every, clock: clock.clone() });
                self.loads.entry(at.clone()).or_default().push(Load { bits: every, at, clock });
                continue;
            };
            for l in child.launch.get(&c.port).into_iter().flatten() {
                self.lanes.entry(at.clone()).or_default().push(Lane { bits: l.bits, clock: names.lift(inst, &l.clock) });
            }
            for l in child.capture.get(&c.port).into_iter().flatten() {
                let load = Load { bits: l.bits, at: at.clone(), clock: names.lift(inst, &l.clock) };
                self.loads.entry(at.clone()).or_default().push(load);
            }
        }
        for p in child.into_iter().flat_map(|c| &c.paths) {
            self.arc(Arc { src: node(&inst.name, &p.src), dst: node(&inst.name, &p.dst), ..p.clone() });
        }
    }

    /// Summarises the module for its parents.
    fn export(&mut self, m: &Module, names: &Names) {
        let dir = |n: &str| m.ports.iter().find(|p| p.name == n).map(|p| p.dir);
        // A clock made here and sent out is the parent's net on that output.
        let mut sent: BTreeMap<Clock, Clock> = BTreeMap::new();
        let clocks: BTreeSet<Clock> =
            self.lanes.values().flatten().map(|l| &l.clock).chain(self.loads.values().flatten().map(|l| &l.clock)).cloned().collect();
        for p in m.ports.iter().filter(|p| p.dir == Direction::Out) {
            // Only as many bits as could be clocks; a data bus is not searched.
            for bit in (0..p.width).take(64) {
                let net = names.net(&p.name, bit);
                if clocks.contains(&net) {
                    sent.entry(net).or_insert(Clock::Net(p.name.clone(), bit, p.width != 1));
                }
            }
        }
        let export = |c: &Clock| match c {
            Clock::Net(n, ..) if dir(n) == Some(Direction::In) => c.clone(),
            Clock::Net(n, b, wide) => {
                sent.get(c).cloned().unwrap_or_else(|| Clock::Made(if *wide { format!("{n}[{b}]") } else { n.clone() }))
            }
            _ => c.clone(),
        };
        let summary = |ends: Vec<End>| {
            let mut lanes: Vec<Lane> = ends.into_iter().map(|e| Lane { bits: e.bits, clock: export(&e.clock) }).collect();
            lanes.sort();
            lanes.dedup();
            lanes
        };
        let (mut launch, mut capture, mut paths) = (BTreeMap::new(), BTreeMap::new(), Vec::new());
        for p in &m.ports {
            let every = full(Some(p.width));
            if p.dir != Direction::In {
                let s = self.launch_of(&p.name, every);
                for r in &s.reached {
                    if r.at != p.name && matches!(dir(&r.at), Some(Direction::In | Direction::Inout)) {
                        let (src, dst) = (r.at.clone(), p.name.clone());
                        paths.push(Arc { src, src_bits: r.at_bits, dst, dst_bits: r.bits, mapped: r.mapped });
                    }
                }
                if p.dir == Direction::Out {
                    launch.insert(p.name.clone(), summary(s.ends));
                }
            }
            if p.dir == Direction::In {
                capture.insert(p.name.clone(), summary(self.capture_of(&p.name, every, &BTreeSet::new()).ends));
            }
        }
        paths.sort();
        paths.dedup();
        (self.launch, self.capture, self.paths) = (launch, capture, paths);
    }

    /// The registers that launch the bits `bits` of `at` (a signal or a
    /// [`node`]): those in its combinational fan-in, `at` included.
    pub fn launch_of(&self, at: &str, bits: Range) -> Search {
        self.search(vec![Reached { at: at.into(), at_bits: bits, bits, mapped: true }], false, &BTreeSet::new())
    }

    /// The registers that load from the bits `bits` of `at` within one
    /// cycle, except those in `skip`.
    pub fn capture_of(&self, at: &str, bits: Range, skip: &BTreeSet<String>) -> Search {
        self.search(vec![Reached { at: at.into(), at_bits: bits, bits, mapped: true }], true, skip)
    }

    /// [`Self::capture_of`], along the paths through signal `via` only.
    pub fn capture_via(&self, at: &str, bits: Range, via: &str, skip: &BTreeSet<String>) -> Search {
        let first = self.capture_of(at, bits, skip);
        self.search(first.reached.into_iter().filter(|r| r.at == via).collect(), true, skip)
    }

    fn search(&self, seeds: Vec<Reached>, forward: bool, skip: &BTreeSet<String>) -> Search {
        let mut seen: BTreeMap<String, Vec<Reached>> = BTreeMap::new();
        let mut out = Search::default();
        let mut stack = seeds;
        while let Some(r) = stack.pop() {
            let known = seen.entry(r.at.clone()).or_default();
            if known.iter().any(|k| covers(k, &r)) {
                continue;
            }
            known.push(r.clone());
            let mut end = |bits: Range, at: &str, clock: &Clock| {
                if let Some(near) = overlap(r.at_bits, bits) {
                    out.ends.push(End { bits: origin(&r, near), clock: clock.clone(), at: at.to_string() });
                }
            };
            if forward {
                let loads = self.loads.get(&r.at).into_iter().flatten();
                loads.filter(|l| !skip.contains(&l.at)).for_each(|l| end(l.bits, &l.at, &l.clock));
            } else {
                self.lanes.get(&r.at).into_iter().flatten().for_each(|l| end(l.bits, &r.at, &l.clock));
            }
            let next = if forward { self.from.get(&r.at) } else { self.to.get(&r.at) };
            for a in next.into_iter().flatten().map(|i| &self.arcs[*i]) {
                let (near, far, at) = if forward { (a.src_bits, a.dst_bits, &a.dst) } else { (a.dst_bits, a.src_bits, &a.src) };
                let Some(part) = overlap(r.at_bits, near) else { continue };
                let at_bits = if a.mapped { shift(part, near[1], far[1]) } else { far };
                stack.push(Reached { at: at.clone(), at_bits, bits: origin(&r, part), mapped: r.mapped && a.mapped });
            }
            out.reached.push(r);
        }
        out.ends.sort();
        out.ends.dedup();
        out
    }

    /// Whether a register, here or behind the child output that drives it,
    /// holds a bit of `s`.
    pub fn holds(&self, s: &str) -> bool {
        !self.held(s).is_empty()
    }

    /// The clocks of the register `s`, or of those behind the child output
    /// that drives it.
    pub fn held(&self, s: &str) -> BTreeSet<Clock> {
        let lanes = |n: &str| self.lanes.get(n).into_iter().flatten().map(|l| l.clock.clone()).collect::<BTreeSet<_>>();
        let own = lanes(s);
        if !own.is_empty() {
            return own;
        }
        self.to.get(s).into_iter().flatten().map(|i| &self.arcs[*i].src).filter(|n| n.contains(':')).flat_map(|n| lanes(n)).collect()
    }
}

/// `part` of a range with lowest bit `near`, as the same bits of one with
/// lowest bit `far`.
fn shift(part: Range, near: u32, far: u32) -> Range {
    [(part[0] - near).saturating_add(far), part[1] - near + far]
}

/// The starting bits behind the bits `part` of `r`.
fn origin(r: &Reached, part: Range) -> Range {
    if r.mapped {
        shift(part, r.at_bits[1], r.bits[1])
    } else {
        r.bits
    }
}

/// Whether a search from `a` finds everything one from `b` would.
fn covers(a: &Reached, b: &Reached) -> bool {
    let inside = |x: Range, y: Range| x[0] <= y[0] && x[1] >= y[1];
    inside(b.at_bits, a.at_bits)
        && inside(b.bits, a.bits)
        && (!a.mapped || (b.mapped && i64::from(a.at_bits[1]) - i64::from(a.bits[1]) == i64::from(b.at_bits[1]) - i64::from(b.bits[1])))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ranges_join_and_name_their_bits() {
        assert_eq!(union([[0, 0], [1, 1], [7, 4]]), [[7, 4], [1, 0]]);
        assert_eq!(bits_text("d", Some(8), &[[7, 4], [1, 1]]), "d[7:4], d[1]");
        assert_eq!(bits_text("d", Some(8), &[[7, 0]]), "d");
        assert_eq!(overlap([7, 4], [3, 0]), None);
        assert_eq!(overlap([7, 4], [5, 0]), Some([5, 4]));
    }
}
