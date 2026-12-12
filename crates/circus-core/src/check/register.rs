//! Register level: blocks bind signals, registers and instances; an edge
//! holds when its source signal reaches its destination within one clock
//! cycle (combinational logic, optionally ending at a register's D input).

use super::crossing::{crossing as compare_clocks, nothing_to_compare, Crossing};
use super::{BlockBinding, Ctx, EdgeBinding, Rule, Sink};
use crate::bind::clocks::{bits_text, clocks_text, full};
use crate::bind::net::{glob_match, suggest, Hop, ModNet};
use crate::diagram::{Block, Kind, Page};
use crate::graph::{Direction, Module};
use std::collections::{BTreeMap, BTreeSet, VecDeque};

/// What one block binds.
#[derive(Debug, Default, Clone)]
pub(crate) struct Bound {
    pub signals: BTreeSet<String>,
    /// Nets feeding bound instances' inputs.
    pub inputs: BTreeSet<String>,
    pub instances: BTreeSet<String>,
}

/// Resolves one `rtl` name. Ports only for `port` blocks.
fn resolve(m: &Module, net: &ModNet, module: &str, name: &str, ports_only: bool) -> Result<(Vec<String>, Vec<String>), String> {
    let ports: BTreeSet<&String> = m.ports.iter().map(|p| &p.name).collect();
    if name.contains('*') {
        let sigs: Vec<String> = if ports_only {
            ports.iter().filter(|p| glob_match(name, p)).map(|p| p.to_string()).collect()
        } else {
            net.names.iter().filter(|s| glob_match(name, s)).cloned().collect()
        };
        let insts: Vec<String> =
            if ports_only { Vec::new() } else { net.instances.iter().filter(|i| glob_match(name, i)).cloned().collect() };
        if sigs.is_empty() && insts.is_empty() {
            return Err(format!("pattern {name} matches no {} of {module}", if ports_only { "port" } else { "signal or instance" }));
        }
        return Ok((sigs, insts));
    }
    if ports_only {
        if ports.contains(&name.to_string()) {
            return Ok((vec![name.to_string()], Vec::new()));
        }
        if net.names.contains(name) {
            return Err(format!("{name} is a signal of {module}, not a port; a port block binds ports of the page module"));
        }
        let hint = suggest(name, ports.iter().copied());
        return Err(format!("{module} has no port {name}{}", similar(&hint)));
    }
    if net.names.contains(name) {
        return Ok((vec![name.to_string()], Vec::new()));
    }
    if net.instances.contains(name) {
        return Ok((Vec::new(), vec![name.to_string()]));
    }
    let hint = suggest(name, net.names.iter().chain(net.instances.iter()));
    Err(format!("{module} has no signal, register or instance named {name}{}", similar(&hint)))
}

pub(crate) fn similar(hint: &[String]) -> String {
    if hint.is_empty() {
        String::new()
    } else {
        format!("; similar: {}", hint.join(", "))
    }
}

pub(crate) fn instance_nets(ctx: &Ctx, m: &Module, inst: &str) -> (BTreeSet<String>, BTreeSet<String>) {
    let mut outs = BTreeSet::new();
    let mut ins = BTreeSet::new();
    let Some(i) = m.instance(inst) else { return (outs, ins) };
    let child = ctx.graph.modules.get(&i.module);
    for c in &i.connections {
        let dir = child.and_then(|cm| cm.ports.iter().find(|p| p.name == c.port)).map(|p| p.dir);
        match dir {
            Some(Direction::Out) => outs.extend(c.sources.iter().cloned()),
            Some(Direction::In) => ins.extend(c.sources.iter().cloned()),
            _ => {
                outs.extend(c.sources.iter().cloned());
            }
        }
    }
    (outs, ins)
}

/// The blocks of one page, which block owns each signal, and what is omitted.
#[derive(Debug, Default)]
pub(crate) struct PageState {
    pub blocks: BTreeMap<String, Bound>,
    pub owner: BTreeMap<String, String>,
    pub input_owner: BTreeMap<String, String>,
    pub omitted: BTreeSet<String>,
    pub omitted_patterns: Vec<String>,
}

impl PageState {
    fn is_omitted(&self, s: &str) -> bool {
        self.omitted.contains(s) || self.omitted_patterns.iter().any(|p| glob_match(p, s))
    }

    /// Fills the owner maps: the first block (by id) that binds a signal owns it.
    pub fn assign_owners(&mut self) {
        for (id, b) in &self.blocks {
            for s in &b.signals {
                self.owner.entry(s.clone()).or_insert_with(|| id.clone());
            }
        }
        for (id, b) in &self.blocks {
            for s in &b.inputs {
                if !self.owner.contains_key(s) {
                    self.input_owner.entry(s.clone()).or_insert_with(|| id.clone());
                }
            }
        }
    }
}

fn bind_blocks(ctx: &Ctx, m: &Module, net: &ModNet, module: &str, sink: &mut Sink) -> PageState {
    let page = sink.page;
    let mut st = PageState::default();
    for b in &page.blocks {
        if b.rtl.is_empty() {
            sink.finding(
                &b.id,
                Rule::Unbound,
                format!("{} has no rtl data; name the signals it stands for", sink.name(&b.id)),
                vec![],
                None,
            );
            continue;
        }
        let ports_only = b.kind == Kind::Port;
        let mut bound = Bound::default();
        let mut ok = true;
        for name in &b.rtl {
            match resolve(m, net, module, name, ports_only) {
                Ok((sigs, insts)) => {
                    bound.signals.extend(sigs);
                    for i in insts {
                        let (outs, ins) = instance_nets(ctx, m, &i);
                        bound.signals.extend(outs);
                        bound.inputs.extend(ins);
                        bound.instances.insert(i);
                    }
                }
                Err(e) => {
                    ok = false;
                    sink.finding(&b.id, Rule::Unbound, format!("{}: {e}", sink.name(&b.id)), vec![name.clone()], None);
                }
            }
        }
        if !ok {
            continue;
        }
        let binding = BlockBinding {
            signals: if ports_only { vec![] } else { bound.signals.iter().cloned().collect() },
            ports: if ports_only { bound.signals.iter().cloned().collect() } else { vec![] },
            instances: bound.instances.iter().cloned().collect(),
            ..Default::default()
        };
        sink.bindings.blocks.insert(b.id.clone(), binding);
        st.blocks.insert(b.id.clone(), bound);
    }
    st.assign_owners();
    for o in &page.omissions {
        let mut names = Vec::new();
        for name in &o.rtl {
            match resolve(m, net, module, name, false) {
                Ok((sigs, insts)) => {
                    if name.contains('*') {
                        st.omitted_patterns.push(name.clone());
                    }
                    st.omitted.extend(sigs.iter().cloned());
                    names.extend(sigs);
                    for i in insts {
                        let (outs, _) = instance_nets(ctx, m, &i);
                        st.omitted.extend(outs);
                        names.push(i);
                    }
                }
                Err(e) => sink.finding(&o.id, Rule::Unbound, format!("omission {name}: {e}"), vec![name.clone()], None),
            }
        }
        names.sort();
        names.dedup();
        sink.bindings.omissions.insert(o.id.clone(), names);
    }
    st
}

struct BoundEdge<'p> {
    id: &'p str,
    src: &'p Block,
    dst: &'p Block,
    from: String,
    to: String,
    hop: Option<Hop>,
}

fn bind_edges<'p>(net: &ModNet, page: &'p Page, st: &PageState, sink: &mut Sink) -> Vec<BoundEdge<'p>> {
    let mut out = Vec::new();
    for e in &page.edges {
        let (Some(src), Some(dst)) = (page.block(&e.source), page.block(&e.target)) else { continue };
        let (Some(sb), Some(db)) = (st.blocks.get(&src.id), st.blocks.get(&dst.id)) else {
            sink.not_checked(&e.id, Rule::Unconnected, "an end block is unbound".into());
            continue;
        };
        let dst_all: BTreeSet<&String> = db.signals.iter().chain(db.inputs.iter()).collect();
        let (from, to, derived) = if e.rtl.is_empty() {
            if sb.signals.len() == 1 && dst_all.len() == 1 {
                (
                    sb.signals.iter().next().cloned().unwrap_or_default(),
                    dst_all.iter().next().map(|s| s.to_string()).unwrap_or_default(),
                    true,
                )
            } else {
                let mut cands = Vec::new();
                for s in &sb.signals {
                    for t in &dst_all {
                        if net.reach(s, t).is_some() {
                            cands.push((s.clone(), t.to_string()));
                        }
                    }
                }
                if cands.len() == 1 {
                    let (s, t) = cands.remove(0);
                    (s, t, true)
                } else {
                    let list: Vec<String> = cands.iter().take(8).map(|(s, t)| format!("{s} {t}")).collect();
                    let msg = if cands.is_empty() {
                        format!(
                            "edge has no rtl data and no signal of {} reaches a signal of {} within one cycle; set rtl to the source and destination signals",
                            sink.name(&src.id),
                            sink.name(&dst.id)
                        )
                    } else {
                        format!(
                            "edge has no rtl data and {} signal pairs connect {} to {}; set rtl to one of: {}{}",
                            cands.len(),
                            sink.name(&src.id),
                            sink.name(&dst.id),
                            list.join("; "),
                            if cands.len() > 8 { "; ..." } else { "" }
                        )
                    };
                    sink.finding(&e.id, Rule::Unbound, msg, vec![], None);
                    continue;
                }
            }
        } else if e.rtl.len() != 2 {
            sink.finding(
                &e.id,
                Rule::Unbound,
                format!("edge rtl names {} signals; it names two, source first (pc_q imem_addr)", e.rtl.len()),
                e.rtl.clone(),
                None,
            );
            continue;
        } else {
            let (f, t) = (&e.rtl[0], &e.rtl[1]);
            let mut bad = false;
            if !sb.signals.contains(f) {
                bad = true;
                let why = if net.names.contains(f) { "is not bound by the source block" } else { "is not a signal of the page module" };
                sink.finding(&e.id, Rule::Unbound, format!("edge source {f} {why} {}", sink.name(&src.id)), vec![f.clone()], None);
            }
            if !dst_all.contains(t) {
                bad = true;
                let why = if net.names.contains(t) { "is not bound by the target block" } else { "is not a signal of the page module" };
                sink.finding(&e.id, Rule::Unbound, format!("edge destination {t} {why} {}", sink.name(&dst.id)), vec![t.clone()], None);
            }
            if bad {
                continue;
            }
            (f.clone(), t.clone(), false)
        };
        let hop = net.reach(&from, &to);
        if hop.is_none() {
            sink.finding(
                &e.id,
                Rule::Unconnected,
                format!("{from} does not reach {to} within one clock cycle"),
                vec![from.clone(), to.clone()],
                net.driver.get(&to),
            );
        }
        sink.bindings.edges.insert(e.id.clone(), EdgeBinding { from: from.clone(), to: to.clone(), pairs: vec![], derived });
        out.push(BoundEdge { id: &e.id, src, dst, from, to, hop });
    }
    out
}

/// Direct paths between blocks, through unbound, unomitted signals only:
/// (source block, target block) to the first (source signal, target signal) found.
pub(crate) fn direct_paths(net: &ModNet, st: &PageState) -> BTreeMap<(String, String), (String, String)> {
    let owner = |s: &str| st.owner.get(s).or_else(|| st.input_owner.get(s)).map(String::as_str);
    let mut found: BTreeMap<(String, String), (String, String)> = BTreeMap::new();
    for (a, bound) in &st.blocks {
        for s in &bound.signals {
            if st.is_omitted(s) {
                continue;
            }
            let mut seen: BTreeSet<String> = BTreeSet::new();
            let mut queue = VecDeque::new();
            seen.insert(s.clone());
            queue.push_back(s.clone());
            let record = |b: &str, t: &str, found: &mut BTreeMap<(String, String), (String, String)>| {
                if b != a {
                    found.entry((a.clone(), b.to_string())).or_insert_with(|| (s.clone(), t.to_string()));
                }
            };
            while let Some(v) = queue.pop_front() {
                if let Some(regs) = net.seq.get(&v) {
                    for r in regs {
                        if st.is_omitted(r) {
                            continue;
                        }
                        if let Some(b) = owner(r) {
                            record(b, r, &mut found);
                        }
                    }
                }
                let Some(next) = net.comb.get(&v) else { continue };
                for t in next {
                    if !seen.insert(t.clone()) || st.is_omitted(t) {
                        continue;
                    }
                    match owner(t) {
                        Some(b) => record(b, t, &mut found),
                        None => queue.push_back(t.clone()),
                    }
                }
            }
        }
    }
    found
}

fn undrawn_paths(net: &ModNet, page: &Page, st: &PageState, sink: &mut Sink) {
    let drawn: BTreeSet<(&str, &str)> = page.edges.iter().map(|e| (e.source.as_str(), e.target.as_str())).collect();
    for ((a, b), (s, t)) in direct_paths(net, st) {
        if drawn.contains(&(a.as_str(), b.as_str())) {
            continue;
        }
        sink.finding(
            &a,
            Rule::Undrawn,
            format!("{s} reaches {t} within one cycle, but no edge is drawn from {} to {}", sink.name(&a), sink.name(&b)),
            vec![s, t.clone()],
            net.driver.get(&t),
        );
    }
}

/// Counts where a polyline crosses the bar's centre line: (forward, backward).
/// A crossing goes from one side to the other and meets the centre line
/// within the bar, at a point or along a stretch; a line that touches the
/// centre and turns back, or ends there, does not cross.
fn crossings(points: &[[f64; 2]], bar: &Block) -> (usize, usize) {
    let vertical = bar.h >= bar.w;
    let (lo, hi, centre) = if vertical { (bar.y, bar.y + bar.h, bar.x + bar.w / 2.0) } else { (bar.x, bar.x + bar.w, bar.y + bar.h / 2.0) };
    let (mut fwd, mut back) = (0, 0);
    // The last point off the centre, and where the line has met the centre since.
    let mut last: Option<[f64; 2]> = None;
    let mut contact: Option<[f64; 2]> = None;
    for p in points {
        // (distance past the centre, position along the bar)
        let q = if vertical { [p[0] - centre, p[1]] } else { [p[1] - centre, p[0]] };
        if q[0].abs() < 1e-6 {
            contact = Some(contact.map_or([q[1], q[1]], |c| [c[0].min(q[1]), c[1].max(q[1])]));
            continue;
        }
        if let Some(l) = last.filter(|l| l[0] * q[0] < 0.0) {
            let met = contact.unwrap_or_else(|| {
                let at = l[1] - (q[1] - l[1]) * l[0] / (q[0] - l[0]);
                [at, at]
            });
            if met[1] >= lo && met[0] <= hi {
                if q[0] > 0.0 {
                    fwd += 1;
                } else {
                    back += 1;
                }
            }
        }
        (last, contact) = (Some(q), None);
    }
    (fwd, back)
}

/// A block of kind `reg` stands for a register: a `stage` finding when no
/// register (here or in a child) holds any signal it binds. A `mem` may be
/// read combinationally (a ROM table), so it is not compared.
fn storage(net: &ModNet, page: &Page, st: &PageState, sink: &mut Sink) {
    for b in page.blocks.iter().filter(|b| b.kind == Kind::Reg) {
        let Some(bound) = st.blocks.get(&b.id) else { continue };
        if !bound.instances.is_empty() || bound.signals.is_empty() {
            continue;
        }
        if bound.signals.iter().any(|s| net.clocks.holds(s)) {
            continue;
        }
        let names: Vec<String> = bound.signals.iter().cloned().collect();
        sink.finding(
            &b.id,
            Rule::Stage,
            format!(
                "{} is drawn as a block of kind reg, but no register holds {}: the RTL assigns {} combinationally",
                sink.name(&b.id),
                names.join(", "),
                if names.len() == 1 { "it" } else { "them" }
            ),
            names.clone(),
            names.first().and_then(|n| net.driver.get(n)),
        );
    }
}

fn stage(net: &ModNet, page: &Page, edges: &[BoundEdge], sink: &mut Sink) {
    let bars: Vec<&Block> = page.blocks.iter().filter(|b| b.kind == Kind::Bar).collect();
    if bars.is_empty() {
        sink.not_checked("", Rule::Stage, "no blocks of kind bar on this page".into());
        return;
    }
    for e in edges {
        let Some(hop) = e.hop else {
            sink.not_checked(e.id, Rule::Stage, unconnected_reason(e));
            continue;
        };
        let Some(de) = page.edges.iter().find(|x| x.id == e.id) else { continue };
        let mut crossed = Vec::new();
        let mut backward = false;
        for bar in &bars {
            if bar.id == e.src.id || bar.id == e.dst.id {
                continue;
            }
            let (f, b) = crossings(&de.points, bar);
            backward |= b > 0;
            for _ in 0..f {
                crossed.push(sink.name(&bar.id));
            }
        }
        // Bypass and feedback edges cross a bar backwards: not compared.
        if backward {
            continue;
        }
        let into_bar = e.dst.kind == Kind::Bar;
        let boundaries = crossed.len() + usize::from(into_bar);
        // The register that loads the destination lies inside the child
        // instance driving it (`to` is a child output, not a register of
        // this module): the destination block contains that boundary, so a
        // bar before it is optional and marks where the register sits.
        let in_child = hop == Hop::Seq && !net.is_register(&e.to);
        let rtl = vec![e.from.clone(), e.to.clone()];
        if boundaries >= 2 {
            sink.finding(
                e.id,
                Rule::Stage,
                format!(
                    "edge is drawn across {boundaries} register boundaries ({}), but one cycle holds at most one register",
                    crossed.iter().cloned().chain(into_bar.then(|| sink.name(&e.dst.id))).collect::<Vec<_>>().join(", ")
                ),
                rtl,
                None,
            );
        } else if boundaries == 1 && hop == Hop::Comb {
            let at = crossed.first().cloned().unwrap_or_else(|| sink.name(&e.dst.id));
            sink.finding(
                e.id,
                Rule::Stage,
                format!(
                    "edge is drawn through pipeline bar {at}, but {} reaches {} combinationally: the RTL does not register it",
                    e.from, e.to
                ),
                rtl,
                None,
            );
        } else if boundaries == 0 && hop == Hop::Seq && !in_child && !matches!(e.dst.kind, Kind::Reg | Kind::Mem) {
            sink.finding(
                e.id,
                Rule::Stage,
                format!(
                    "the RTL registers {} from {}, but the edge crosses no pipeline bar and ends at a block of kind {}",
                    e.to, e.from, e.dst.kind
                ),
                rtl,
                None,
            );
        }
    }
}

/// Why `stage` and `crossing` did not run on an edge whose source does not
/// reach its destination.
fn unconnected_reason(e: &BoundEdge) -> String {
    format!("{} does not reach {}, so there is no path to compare; see the unconnected finding on this edge", e.from, e.to)
}

/// Compares the clocks that launch the edge's source (the registers in its
/// fan-in) with the clocks that capture its destination (the register it
/// ends at, or the registers that load from it within one cycle, except
/// registers drawn as sync blocks), over the bits that join the two.
fn crossing(ctx: &Ctx, module: &str, net: &ModNet, edges: &[BoundEdge], st: &PageState, sink: &mut Sink) {
    let m = &ctx.graph.modules[module];
    // A path that ends at a register drawn as a sync block crosses there:
    // edges before that block do not capture on its clock.
    let mut synced: BTreeSet<String> = edges
        .iter()
        .flat_map(|e| [(e.src.kind, &e.from), (e.dst.kind, &e.to)])
        .filter(|(k, _)| *k == Kind::Sync)
        .map(|(_, s)| s.clone())
        .collect();
    for b in sink.page.blocks.iter().filter(|b| b.kind == Kind::Sync).filter_map(|b| st.blocks.get(&b.id)) {
        synced.extend(b.signals.iter().cloned());
    }
    for e in edges {
        if e.src.kind == Kind::Sync || e.dst.kind == Kind::Sync {
            continue;
        }
        let Some(hop) = e.hop else {
            sink.not_checked(e.id, Rule::Crossing, unconnected_reason(e));
            continue;
        };
        let width = m.signal_width(&e.from);
        let every = full(width);
        let launch = net.clocks.launch_of(&e.from, every);
        let capture = match hop {
            Hop::Comb => net.clocks.capture_via(&e.from, every, &e.to, &synced),
            Hop::Seq => {
                let mut s = net.clocks.capture_of(&e.from, every, &BTreeSet::new());
                if net.is_register(&e.to) {
                    s.ends.retain(|x| x.at == e.to);
                } else {
                    // A register in the child that drives the destination.
                    let held = net.clocks.held(&e.to);
                    s.ends.retain(|x| x.at.contains(':') && held.contains(&x.clock));
                }
                s
            }
        };
        match compare_clocks(ctx, module, &launch, &capture) {
            Crossing::Same => {}
            Crossing::Unknown(why) => sink.not_checked(e.id, Rule::Crossing, why),
            Crossing::Nothing => sink.not_applicable(e.id, Rule::Crossing, nothing_to_compare(ctx, module)),
            Crossing::Crosses { bits, launch, capture } => sink.finding(
                e.id,
                Rule::Crossing,
                format!(
                    "{} (clock {}) reaches {} (clock {}) with no block of kind sync on the edge",
                    bits_text(&e.from, width, &bits),
                    clocks_text(&launch),
                    e.to,
                    clocks_text(&capture)
                ),
                vec![e.from.clone(), e.to.clone()],
                None,
            ),
        }
    }
}

pub(crate) fn check(ctx: &Ctx, module: &str, sinks: &mut [Sink]) {
    let m = &ctx.graph.modules[module];
    let Some(net) = ctx.nets.get(module) else {
        for s in sinks.iter_mut() {
            s.not_checked("", Rule::Unconnected, format!("module {module} instantiates itself; it was not analysed"));
        }
        return;
    };
    let mut states = Vec::new();
    for sink in sinks.iter_mut() {
        let st = bind_blocks(ctx, m, net, module, sink);
        let page = sink.page;
        let edges = bind_edges(net, page, &st, sink);
        undrawn_paths(net, page, &st, sink);
        stage(net, page, &edges, sink);
        storage(net, page, &st, sink);
        crossing(ctx, module, net, &edges, &st, sink);
        states.push(st);
    }
    // Registers: drawn or omitted on some register page of the module.
    if let Some(first) = sinks.first_mut() {
        for r in &m.registers {
            let covered = states.iter().any(|st| st.owner.contains_key(&r.signal) || st.is_omitted(&r.signal));
            if !covered {
                first.finding(
                    "",
                    Rule::Undrawn,
                    format!("register {} is neither drawn nor omitted on any register page of {module}", r.signal),
                    vec![r.signal.clone()],
                    r.source.as_ref(),
                );
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_line_crosses_a_bar_from_one_side_to_the_other() {
        // Centre x = 110, y from 0 to 400.
        let bar = crate::check::fixture::block("bar", Kind::Bar, "q", 100.0, 0.0);
        let count = |pts: &[[f64; 2]]| crossings(pts, &bar);
        assert_eq!(count(&[[0.0, 20.0], [200.0, 20.0]]), (1, 0));
        assert_eq!(count(&[[200.0, 20.0], [0.0, 20.0]]), (0, 1));
        // Along the centre for a stretch, or through a waypoint on it.
        assert_eq!(count(&[[0.0, 20.0], [110.0, 20.0], [110.0, 60.0], [200.0, 60.0]]), (1, 0));
        assert_eq!(count(&[[0.0, 20.0], [110.0, 20.0], [200.0, 20.0]]), (1, 0));
        assert_eq!(count(&[[200.0, 20.0], [110.0, 20.0], [110.0, 60.0], [0.0, 60.0]]), (0, 1));
        // Touched and left on the same side, or ended on.
        assert_eq!(count(&[[0.0, 20.0], [110.0, 20.0], [110.0, 60.0], [0.0, 60.0]]), (0, 0));
        assert_eq!(count(&[[0.0, 20.0], [110.0, 20.0]]), (0, 0));
        // Round the end of the bar, also along its centre line.
        assert_eq!(count(&[[0.0, 450.0], [200.0, 450.0]]), (0, 0));
        assert_eq!(count(&[[0.0, 450.0], [110.0, 450.0], [110.0, 500.0], [200.0, 500.0]]), (0, 0));
    }
}
