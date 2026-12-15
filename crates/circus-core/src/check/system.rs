//! System level: blocks bind instances of the page module, `port` blocks
//! bind its ports and bundles, and an edge binds two port bundles that
//! connect through wiring in the page module.
//!
//! A bundle name resolves, in order, to a bundle declared in an interface
//! type file, a single port of that name, or the ports named `<name>_*`
//! (signals matched by the part after the prefix).

use super::crossing::{crossing, nothing_to_compare, unmapped, Crossing};
use super::register::similar;
use super::{BlockBinding, Ctx, EdgeBinding, Rule, Sink};
use crate::bind::clocks::{bits_text, clocks_text, full, node, Search};
use crate::bind::iface::{BundleDecl, Side, SignalDir};
use crate::bind::net::{suggest, ModNet};
use crate::diagram::Kind;
use crate::graph::{AssignKind, Direction, Expr, Module, Op};
use std::collections::{BTreeMap, BTreeSet};

#[derive(Debug, Clone, PartialEq, Eq)]
pub(crate) enum Owner {
    /// An instance in the page module and its module.
    Inst(String, String),
    /// The page module itself (a `port` block).
    Page,
}

#[derive(Debug, Clone)]
pub(crate) struct UPort {
    /// Signal name inside the bundle (the part after the prefix).
    pub key: String,
    pub port: String,
    pub dir: Direction,
    pub width: u32,
    /// Alias roots of the page-module nets on this port.
    pub nets: BTreeSet<String>,
    /// The page-module net bit on each port bit, least significant first,
    /// when the port is wired to signals, slices and concatenations of
    /// known width.
    pub bits: Option<Vec<(String, u32)>>,
    /// A clock or reset input of its module, derived from the RTL. A
    /// plain-port bundle may hold one that the other side lacks.
    pub clock_or_reset: bool,
    /// Interface type's expectation for declared bundles: (driven by this side, width).
    expect: Option<(bool, u32)>,
}

#[derive(Debug, Clone)]
pub(crate) struct Unit {
    pub display: String,
    pub owner: Owner,
    pub decl: Option<BundleDecl>,
    pub single: bool,
    pub ports: Vec<UPort>,
}

impl Unit {
    /// Whether this port drives the page-module net it is on.
    pub fn drives(&self, p: &UPort) -> Option<bool> {
        match (p.dir, &self.owner) {
            (Direction::Inout, _) => None,
            (Direction::Out, Owner::Inst(..)) | (Direction::In, Owner::Page) => Some(true),
            _ => Some(false),
        }
    }

    /// Initiator or target, as seen from inside the page module.
    pub fn role(&self) -> Option<Side> {
        if let Some(d) = &self.decl {
            return Some(match self.owner {
                Owner::Inst(..) => d.side,
                Owner::Page => d.side.other(),
            });
        }
        let valid = self.ports.iter().find(|p| p.key == "valid")?;
        self.drives(valid).map(|d| if d { Side::Initiator } else { Side::Target })
    }

    fn full(&self, p: &UPort) -> String {
        match &self.owner {
            Owner::Inst(i, _) => format!("{i}.{}", p.port),
            Owner::Page => p.port.clone(),
        }
    }
}

pub(crate) struct SysCtx<'a> {
    pub ctx: &'a Ctx<'a>,
    pub module: &'a str,
    pub m: &'a Module,
    pub net: &'a ModNet,
}

impl SysCtx<'_> {
    fn module_def<'s>(&'s self, owner: &'s Owner) -> Result<(&'s str, &'s Module), String> {
        match owner {
            Owner::Page => Ok((self.module, self.m)),
            Owner::Inst(_, mname) => self
                .ctx
                .graph
                .modules
                .get(mname)
                .map(|md| (mname.as_str(), md))
                .ok_or_else(|| format!("module {mname} is not in this elaboration")),
        }
    }

    fn nets_of(&self, owner: &Owner, port: &str) -> BTreeSet<String> {
        match owner {
            Owner::Page => [self.net.root(port).to_string()].into_iter().collect(),
            Owner::Inst(i, _) => {
                let Some(c) = self.m.instance(i).and_then(|inst| inst.connections.iter().find(|c| c.port == port)) else {
                    return BTreeSet::new();
                };
                // A port is on a net only when wired to signals (or their
                // slices and concatenations); `!d` or `a + b` is a value of its own.
                fn plain(e: &Expr) -> bool {
                    match e {
                        Expr::Sig { .. } => true,
                        Expr::Op { op: Op::Concat, args } => args.iter().all(plain),
                        _ => false,
                    }
                }
                match &c.expr {
                    Some(e) if !plain(e) => [format!("({})", crate::eval::expr_text(e))].into_iter().collect(),
                    _ => c.sources.iter().map(|s| self.net.root(s).to_string()).collect(),
                }
            }
        }
    }

    /// The page-module net bit on each bit of `port`, least significant
    /// first. None when the connection is not signals, slices and
    /// concatenations of known width.
    fn bits_of(&self, owner: &Owner, port: &str) -> Option<Vec<(String, u32)>> {
        let expr = match owner {
            Owner::Page => Expr::Sig { sig: port.to_string(), bits: None },
            Owner::Inst(i, _) => {
                let c = self.m.instance(i)?.connections.iter().find(|c| c.port == port)?;
                match (&c.expr, c.sources.as_slice()) {
                    (Some(e), _) => e.clone(),
                    (None, [s]) => Expr::Sig { sig: s.clone(), bits: None },
                    _ => return None,
                }
            }
        };
        let mut out = Vec::new();
        self.expr_bits(&expr, &mut out)?;
        Some(out)
    }

    fn expr_bits(&self, e: &Expr, out: &mut Vec<(String, u32)>) -> Option<()> {
        match e {
            Expr::Sig { sig, bits } => {
                let width = self.m.signal_width(sig)?;
                let [hi, lo] = bits.unwrap_or([width.checked_sub(1)?, 0]);
                if hi < lo || hi >= width {
                    return None;
                }
                let root = self.net.root(sig);
                out.extend((lo..=hi).map(|b| (root.to_string(), b)));
            }
            // A concatenation lists its most significant part first.
            Expr::Op { op: Op::Concat, args } => {
                for a in args.iter().rev() {
                    self.expr_bits(a, out)?;
                }
            }
            _ => return None,
        }
        Some(())
    }

    /// Resolves a bundle or port name on `owner`.
    pub fn unit(&self, owner: &Owner, name: &str) -> Result<Unit, String> {
        let (mname, md) = self.module_def(owner)?;
        let display = match owner {
            Owner::Inst(i, _) => format!("{i}.{name}"),
            Owner::Page => name.to_string(),
        };
        let mk = |key: &str, pname: &str, expect: Option<(bool, u32)>| -> Option<UPort> {
            let p = md.ports.iter().find(|p| p.name == pname)?;
            let net = self.ctx.nets.get(mname);
            let clock_or_reset = net.is_some_and(|n| n.clock_ports.contains(pname) || n.reset_ports.contains(pname));
            Some(UPort {
                key: key.to_string(),
                port: pname.to_string(),
                dir: p.dir,
                width: p.width,
                nets: self.nets_of(owner, pname),
                bits: self.bits_of(owner, pname),
                clock_or_reset,
                expect,
            })
        };
        // Interface declarations name the declared module, not a
        // parameterization's key.
        if let Some(decl) = self.ctx.ifaces.bundle(md.definition.as_deref().unwrap_or(mname), name) {
            let iface = self.ctx.ifaces.interface_of(decl);
            // An interface port elaborates to one port per member (`out.valid`).
            let member = format!("{name}.");
            let prefix = match &decl.prefix {
                Some(p) => p,
                None if md.ports.iter().any(|p| p.name.starts_with(&member)) => &member,
                None => {
                    let port = mk(name, name, None)
                        .ok_or_else(|| format!("bundle {mname}.{name} is an interface port, but {mname} has no port {name}"))?;
                    return Ok(Unit { display, owner: owner.clone(), decl: Some(decl.clone()), single: true, ports: vec![port] });
                }
            };
            let mut ports = Vec::new();
            let mut missing = Vec::new();
            for s in &iface.signals {
                let driven_by_initiator = s.dir == SignalDir::Out;
                let drives = driven_by_initiator == (decl.side == Side::Initiator);
                match mk(&s.name, &format!("{prefix}{}", s.name), Some((drives, s.width))) {
                    Some(p) => ports.push(p),
                    None => missing.push(format!("{prefix}{}", s.name)),
                }
            }
            if !missing.is_empty() {
                return Err(format!(
                    "bundle {mname}.{name} (interface {}) needs port{} {} that {mname} does not have",
                    decl.interface,
                    if missing.len() == 1 { "" } else { "s" },
                    missing.join(", ")
                ));
            }
            return Ok(Unit { display, owner: owner.clone(), decl: Some(decl.clone()), single: false, ports });
        }
        // A text page states a wire's direction and width.
        let expect = self.ctx.ifaces.wire(md.definition.as_deref().unwrap_or(mname), name).map(|(d, w)| (d == Direction::Out, w));
        if let Some(p) = mk(name, name, expect) {
            return Ok(Unit { display, owner: owner.clone(), decl: None, single: true, ports: vec![p] });
        }
        // Plain ports sharing a prefix (`dmem_addr`), or an interface port's members (`out.valid`).
        for prefix in [format!("{name}_"), format!("{name}.")] {
            let ports: Vec<UPort> =
                md.ports.iter().filter_map(|p| p.name.strip_prefix(&prefix).and_then(|k| mk(k, &p.name, None))).collect();
            if !ports.is_empty() {
                return Ok(Unit { display, owner: owner.clone(), decl: None, single: false, ports });
            }
        }
        let names = unit_names(self.ctx, mname, md);
        let hint = suggest(name, names.iter());
        Err(format!(
            "{mname} has no bundle or port {name}{}",
            if hint.is_empty() { format!("; its bundles and ports: {}", names.join(", ")) } else { similar(&hint) }
        ))
    }
}

/// The bundle and port names of a module, for candidates and drafts: declared
/// bundles, then `<prefix>_*` groups of two or more ports, then single ports.
pub(crate) fn unit_names(ctx: &Ctx, mname: &str, md: &Module) -> Vec<String> {
    unit_groups(ctx.ifaces, mname, md).into_iter().map(|(n, _)| n).collect()
}

/// Each bundle or single port of a module with the ports it holds.
pub(crate) fn unit_groups(ifaces: &crate::bind::iface::InterfaceSet, mname: &str, md: &Module) -> Vec<(String, Vec<String>)> {
    let mut out = Vec::new();
    let mut taken: BTreeSet<String> = BTreeSet::new();
    for b in ifaces.bundles_of(md.definition.as_deref().unwrap_or(mname)) {
        let ports: Vec<String> = match &b.prefix {
            Some(p) => ifaces
                .interface_of(b)
                .signals
                .iter()
                .map(|s| format!("{p}{}", s.name))
                .filter(|n| md.ports.iter().any(|q| &q.name == n))
                .collect(),
            None => md.ports.iter().filter(|q| q.name == b.name).map(|q| q.name.clone()).collect(),
        };
        taken.extend(ports.iter().cloned());
        out.push((b.name.clone(), ports));
    }
    let mut groups: BTreeMap<String, Vec<String>> = BTreeMap::new();
    for p in &md.ports {
        if taken.contains(&p.name) {
            continue;
        }
        if let Some((prefix, _)) = p.name.split_once('_') {
            groups.entry(prefix.to_string()).or_default().push(p.name.clone());
        }
    }
    let mut prefixed: BTreeSet<String> = BTreeSet::new();
    for (prefix, ports) in groups {
        // A group needs two ports, and the prefix must not itself be a port.
        if ports.len() >= 2 && !md.ports.iter().any(|q| q.name == prefix) {
            prefixed.extend(ports.iter().cloned());
            out.push((prefix, ports));
        }
    }
    for p in &md.ports {
        if !taken.contains(&p.name) && !prefixed.contains(&p.name) {
            out.push((p.name.clone(), vec![p.name.clone()]));
        }
    }
    out
}

pub(crate) type Pairs<'u> = Vec<(&'u UPort, &'u UPort)>;

/// Pairs the ports of two units by signal name. Errors when the shapes differ.
pub(crate) fn pair<'u>(a: &'u Unit, b: &'u Unit) -> Result<(Pairs<'u>, Vec<String>), String> {
    // The data ports: a bundle's clock and reset inputs need no partner.
    let data = |u: &'u Unit| -> Vec<&'u UPort> {
        if u.ports.len() == 1 {
            u.ports.iter().collect()
        } else {
            u.ports.iter().filter(|p| !p.clock_or_reset).collect()
        }
    };
    let (da, db) = (data(a), data(b));
    if a.single || b.single || (da.len() == 1 && db.len() == 1) {
        if da.len() == 1 && db.len() == 1 {
            let mut pairs = vec![(da[0], db[0])];
            // Clock and reset ports both sides have still pair by name.
            for x in a.ports.iter().filter(|x| x.clock_or_reset && !std::ptr::eq(*x, da[0])) {
                if let Some(y) = b.ports.iter().find(|y| y.clock_or_reset && y.key == x.key && !std::ptr::eq(*y, db[0])) {
                    pairs.push((x, y));
                }
            }
            return Ok((pairs, vec![]));
        }
        let (bundle, one) = if da.len() > 1 { (a, b) } else { (b, a) };
        return Err(format!("{} is a bundle of {} signals, but {} is one port", bundle.display, bundle.ports.len(), one.display));
    }
    let mut pairs = Vec::new();
    let mut missing = Vec::new();
    let keys: BTreeSet<&str> = a.ports.iter().chain(b.ports.iter()).map(|p| p.key.as_str()).collect();
    for k in keys {
        match (a.ports.iter().find(|p| p.key == k), b.ports.iter().find(|p| p.key == k)) {
            (Some(x), Some(y)) => pairs.push((x, y)),
            (Some(x), None) if x.clock_or_reset => {}
            (None, Some(y)) if y.clock_or_reset => {}
            (Some(x), None) => missing.push(format!("{} has no signal matching {}", b.display, a.full(x))),
            (None, Some(y)) => missing.push(format!("{} has no signal matching {}", a.display, b.full(y))),
            (None, None) => {}
        }
    }
    Ok((pairs, missing))
}

/// Whether two ports are on the same bits: each bit of the narrower port is
/// the same net bit as the wider port's bit in that position. A width
/// difference is the width rule's. Without a bit mapping, whether they
/// share a net.
pub(crate) fn wired(a: &UPort, b: &UPort) -> bool {
    match (&a.bits, &b.bits) {
        (Some(x), Some(y)) => {
            let n = x.len().min(y.len());
            n > 0 && x[..n] == y[..n]
        }
        _ => !a.nets.is_disjoint(&b.nets),
    }
}

/// True when the edge is drawn against the flow its ports declare.
pub(crate) fn reversed(src: &Unit, dst: &Unit, pairs: &Pairs) -> bool {
    if let (Some(rs), Some(rd)) = (src.role(), dst.role()) {
        return rs == Side::Target && rd == Side::Initiator;
    }
    // Without roles: every data pair flows from dst to src. A clock or
    // reset both ends receive is shared, not data.
    let data: Vec<_> = pairs.iter().filter(|(a, b)| !shared_input(src, a, dst, b)).collect();
    !data.is_empty() && data.iter().all(|(a, b)| src.drives(a) == Some(false) && dst.drives(b) == Some(true))
}

/// A clock or reset input on both ends: it is shared from elsewhere, so
/// neither end drives it.
fn shared_input(src: &Unit, a: &UPort, dst: &Unit, b: &UPort) -> bool {
    a.clock_or_reset && b.clock_or_reset && src.drives(a) == Some(false) && dst.drives(b) == Some(false)
}

/// Each (input port, output port) pair joined by combinational assignments
/// of `m` alone, sorted.
fn port_to_port(m: &Module) -> Vec<(String, String)> {
    let mut fwd: BTreeMap<&str, BTreeSet<&str>> = BTreeMap::new();
    for a in m.assignments.iter().filter(|a| a.kind == AssignKind::Comb) {
        for s in &a.sources {
            fwd.entry(s.as_str()).or_default().insert(a.target.as_str());
        }
    }
    let outputs: BTreeSet<&str> = m.ports.iter().filter(|p| p.dir == Direction::Out).map(|p| p.name.as_str()).collect();
    let mut out = Vec::new();
    for p in m.ports.iter().filter(|p| p.dir == Direction::In) {
        let mut seen: BTreeSet<&str> = [p.name.as_str()].into_iter().collect();
        let mut stack = vec![p.name.as_str()];
        while let Some(v) = stack.pop() {
            for t in fwd.get(v).into_iter().flatten() {
                if seen.insert(t) {
                    stack.push(t);
                }
            }
        }
        out.extend(seen.into_iter().filter(|s| outputs.contains(s)).map(|o| (p.name.clone(), o.to_string())));
    }
    out
}

/// The nets a port is on: its bits, most significant first, as `net` or
/// `net[hi:lo]` parts, or its net names without a bit mapping.
fn port_text(m: &Module, p: &UPort) -> String {
    let Some(bits) = &p.bits else { return nets_text(&p.nets) };
    let mut parts: Vec<(String, u32, u32)> = Vec::new();
    for (net, b) in bits {
        match parts.last_mut() {
            Some((n, _, hi)) if n == net && *hi + 1 == *b => *hi = *b,
            _ => parts.push((net.clone(), *b, *b)),
        }
    }
    let text: Vec<String> = parts
        .iter()
        .rev()
        .map(|(n, lo, hi)| match m.signal_width(n) {
            Some(w) if *lo == 0 && *hi + 1 == w => n.clone(),
            _ if lo == hi => format!("{n}[{lo}]"),
            _ => format!("{n}[{hi}:{lo}]"),
        })
        .collect();
    if text.len() == 1 {
        text[0].clone()
    } else {
        format!("{{{}}}", text.join(", "))
    }
}

fn nets_text(n: &BTreeSet<String>) -> String {
    if n.is_empty() {
        "nothing".into()
    } else {
        n.iter().cloned().collect::<Vec<_>>().join(", ")
    }
}

struct EndPoint {
    owner: Owner,
    /// Units a port block stands for; empty for instance blocks.
    units: Vec<Unit>,
    kind: Kind,
}

#[derive(Default)]
struct Coverage {
    /// Instance to the block that draws it, per page index.
    drawn: BTreeMap<String, (usize, String)>,
    edge_ports: BTreeSet<(String, String)>,
    omitted_instances: BTreeSet<String>,
    omitted_ports: BTreeSet<(String, String)>,
    omitted_nets: BTreeSet<String>,
    /// Page-port pairs an edge joins, both orders.
    port_edges: BTreeSet<(String, String)>,
}

pub(crate) fn check(ctx: &Ctx, module: &str, sinks: &mut [Sink]) {
    let m = &ctx.graph.modules[module];
    let Some(net) = ctx.nets.get(module) else {
        for s in sinks.iter_mut() {
            s.not_checked("", Rule::Unconnected, format!("module {module} instantiates itself; it was not analysed"));
        }
        return;
    };
    let sc = SysCtx { ctx, module, m, net };
    let mut cov = Coverage::default();
    for (pi, sink) in sinks.iter_mut().enumerate() {
        check_page(&sc, pi, sink, &mut cov);
    }
    undrawn(&sc, sinks, &cov);
}

fn check_page(sc: &SysCtx, pi: usize, sink: &mut Sink, cov: &mut Coverage) {
    let page = sink.page;
    let mut ends: BTreeMap<String, EndPoint> = BTreeMap::new();
    for b in &page.blocks {
        match b.kind {
            Kind::Module | Kind::Sync => {
                let insts: Vec<&String> = sc.m.instances.iter().map(|i| &i.name).collect();
                let cands = |module: Option<&String>| -> String {
                    let list: Vec<&str> =
                        sc.m.instances
                            .iter()
                            .filter(|i| module.is_none_or(|mm| sc.ctx.graph.definition(&i.module) == mm))
                            .map(|i| i.name.as_str())
                            .collect();
                    if list.is_empty() {
                        String::new()
                    } else {
                        format!("; instances{}: {}", module.map(|mm| format!(" of {mm}")).unwrap_or_default(), list.join(", "))
                    }
                };
                if b.rtl.len() != 1 {
                    let what = if b.rtl.is_empty() { "has no rtl data".to_string() } else { format!("names {} instances", b.rtl.len()) };
                    sink.finding(
                        &b.id,
                        Rule::Unbound,
                        format!(
                            "{} {what}; a system block binds one instance of {}{}",
                            sink.name(&b.id),
                            sc.module,
                            cands(b.module.as_ref())
                        ),
                        b.rtl.clone(),
                        None,
                    );
                    continue;
                }
                let name = &b.rtl[0];
                let Some(inst) = sc.m.instance(name) else {
                    let hint = suggest(name, insts.iter().copied());
                    let rest = if hint.is_empty() { cands(None) } else { similar(&hint) };
                    sink.finding(
                        &b.id,
                        Rule::Unbound,
                        format!("{}: {} has no instance {name}{rest}", sink.name(&b.id), sc.module),
                        vec![name.clone()],
                        None,
                    );
                    continue;
                };
                let declared = sc.ctx.graph.definition(&inst.module);
                if let Some(mm) = &b.module {
                    if mm != declared {
                        sink.finding(
                            &b.id,
                            Rule::Module,
                            format!("{} has module {mm}, but {name} is an instance of {declared}", sink.name(&b.id)),
                            vec![name.clone()],
                            inst.source.as_ref(),
                        );
                    }
                } else {
                    sink.not_checked(
                        &b.id,
                        Rule::Module,
                        format!(
                            "{} has no module data, so nothing says which module {name} should be; the RTL has {declared}",
                            sink.name(&b.id)
                        ),
                    );
                }
                cov.drawn.entry(name.clone()).or_insert((pi, b.id.clone()));
                sink.bindings.blocks.insert(
                    b.id.clone(),
                    BlockBinding { instance: Some(name.clone()), module: Some(declared.to_string()), ..Default::default() },
                );
                ends.insert(b.id.clone(), EndPoint { owner: Owner::Inst(name.clone(), inst.module.clone()), units: vec![], kind: b.kind });
            }
            Kind::Port => {
                if b.rtl.is_empty() {
                    sink.finding(
                        &b.id,
                        Rule::Unbound,
                        format!("{} has no rtl data; name the ports or bundles of {} it stands for", sink.name(&b.id), sc.module),
                        vec![],
                        None,
                    );
                    continue;
                }
                let mut units = Vec::new();
                let mut ok = true;
                for name in &b.rtl {
                    match sc.unit(&Owner::Page, name) {
                        Ok(u) => units.push(u),
                        Err(e) => {
                            ok = false;
                            sink.finding(&b.id, Rule::Unbound, format!("{}: {e}", sink.name(&b.id)), vec![name.clone()], None);
                        }
                    }
                }
                if !ok {
                    continue;
                }
                let ports: BTreeSet<String> = units.iter().flat_map(|u| u.ports.iter().map(|p| p.port.clone())).collect();
                sink.bindings.blocks.insert(b.id.clone(), BlockBinding { ports: ports.into_iter().collect(), ..Default::default() });
                ends.insert(b.id.clone(), EndPoint { owner: Owner::Page, units, kind: b.kind });
            }
            _ => {}
        }
    }
    // Omissions.
    for o in &page.omissions {
        let mut names = Vec::new();
        for name in &o.rtl {
            // An instance name may hold dots itself (`g.u`, in a generate
            // block): the whole name first, then the longest instance in front.
            let inst = name.match_indices('.').rev().find_map(|(at, _)| Some((sc.m.instance(&name[..at])?, &name[at + 1..])));
            let res: Result<(), String> = if sc.m.instance(name).is_some() {
                cov.omitted_instances.insert(name.clone());
                Ok(())
            } else if let Some((inst, rest)) = inst {
                sc.unit(&Owner::Inst(inst.name.clone(), inst.module.clone()), rest).map(|u| {
                    for p in &u.ports {
                        cov.omitted_ports.insert((inst.name.clone(), p.port.clone()));
                    }
                })
            } else {
                // A port or bundle of the page module; an interface port's
                // members hold a dot too (`bus.valid`).
                let found = sc.unit(&Owner::Page, name).map(|u| {
                    for p in &u.ports {
                        cov.omitted_nets.extend(p.nets.iter().cloned());
                    }
                });
                match name.split_once('.') {
                    Some((i, _)) => found.map_err(|_| format!("{} has no instance {i}", sc.module)),
                    None => found,
                }
            };
            match res {
                Ok(()) => names.push(name.clone()),
                Err(e) => sink.finding(&o.id, Rule::Unbound, format!("omission {name}: {e}"), vec![name.clone()], None),
            }
        }
        sink.bindings.omissions.insert(o.id.clone(), names);
    }
    // Edges.
    for e in &page.edges {
        let (Some(se), Some(de)) = (ends.get(&e.source), ends.get(&e.target)) else {
            let both_blocks = page.block(&e.source).is_some() && page.block(&e.target).is_some();
            if both_blocks {
                sink.not_checked(&e.id, Rule::Unconnected, "an end block is unbound or not of kind module, sync or port".into());
            }
            continue;
        };
        let resolve_end = |end: &EndPoint, name: &str, which: &str, block: &str| -> Result<Unit, String> {
            match &end.owner {
                Owner::Inst(i, _) => {
                    let rest = name.strip_prefix(&format!("{i}.")).ok_or_else(|| {
                        format!("edge {which} {name} must name a bundle or port of {i}, the instance of {block}: {i}.<bundle>")
                    })?;
                    sc.unit(&end.owner, rest)
                }
                Owner::Page => {
                    let u = sc.unit(&Owner::Page, name)?;
                    let mine: BTreeSet<&str> = end.units.iter().flat_map(|u| u.ports.iter().map(|p| p.port.as_str())).collect();
                    if u.ports.iter().all(|p| mine.contains(p.port.as_str())) {
                        Ok(u)
                    } else {
                        Err(format!("edge {which} {name} is not one of the ports of {block}"))
                    }
                }
            }
        };
        let units_of_end = |end: &EndPoint| -> Vec<Unit> {
            match &end.owner {
                Owner::Page => end.units.clone(),
                Owner::Inst(_, mname) => match sc.ctx.graph.modules.get(mname) {
                    Some(md) => unit_names(sc.ctx, mname, md).iter().filter_map(|n| sc.unit(&end.owner, n).ok()).collect(),
                    None => vec![],
                },
            }
        };
        let (src, dst, derived) = if e.rtl.is_empty() {
            let mut cands = Vec::new();
            for a in units_of_end(se) {
                for b in units_of_end(de) {
                    let ok = match pair(&a, &b) {
                        Ok((pairs, missing)) => {
                            missing.is_empty()
                                && pairs.iter().all(|(x, y)| wired(x, y))
                                && pairs.iter().any(|(x, _)| a.drives(x) == Some(true))
                                && !reversed(&a, &b, &pairs)
                        }
                        Err(_) => false,
                    };
                    if ok {
                        cands.push((a.clone(), b));
                    }
                }
            }
            if cands.len() == 1 {
                let (a, b) = cands.remove(0);
                (a, b, true)
            } else {
                let list: Vec<String> = cands.iter().map(|(a, b)| format!("{} {}", a.display, b.display)).collect();
                let msg = if cands.is_empty() {
                    format!(
                        "edge has no rtl data and no bundle of {} is wired to a bundle of {}; set rtl to the two bundles, source first",
                        sink.name(&e.source),
                        sink.name(&e.target)
                    )
                } else {
                    format!(
                        "edge has no rtl data and {} bundle pairs connect its ends; set rtl to one of: {}",
                        cands.len(),
                        list.join("; ")
                    )
                };
                sink.finding(&e.id, Rule::Unbound, msg, vec![], None);
                continue;
            }
        } else if e.rtl.len() != 2 {
            sink.finding(
                &e.id,
                Rule::Unbound,
                format!("edge rtl names {} endpoints; it names two, source first (u_core.dmem u_xbar.m)", e.rtl.len()),
                e.rtl.clone(),
                None,
            );
            continue;
        } else {
            let a = resolve_end(se, &e.rtl[0], "source", &sink.name(&e.source));
            let b = resolve_end(de, &e.rtl[1], "destination", &sink.name(&e.target));
            match (a, b) {
                (Ok(a), Ok(b)) => (a, b, false),
                (a, b) => {
                    for (r, n) in [(a.err(), &e.rtl[0]), (b.err(), &e.rtl[1])] {
                        if let Some(msg) = r {
                            sink.finding(&e.id, Rule::Unbound, msg, vec![n.clone()], None);
                        }
                    }
                    continue;
                }
            }
        };
        let (pairs, missing) = match pair(&src, &dst) {
            Ok(p) => p,
            Err(msg) => {
                sink.finding(&e.id, Rule::Unconnected, msg, vec![src.display.clone(), dst.display.clone()], None);
                if se.kind != Kind::Sync && de.kind != Kind::Sync {
                    sink.not_checked(&e.id, Rule::Crossing, unconnected_reason(&src, &dst));
                }
                continue;
            }
        };
        for u in [&src, &dst] {
            if let Owner::Inst(i, _) = &u.owner {
                for p in &u.ports {
                    cov.edge_ports.insert((i.clone(), p.port.clone()));
                }
            }
            if let Some(decl) = &u.decl {
                if decl.prefix.is_none() {
                    let iface = sc.ctx.ifaces.interface_of(decl);
                    for name in [&iface.clock, &iface.reset] {
                        if let Owner::Inst(i, _) = &u.owner {
                            let member = format!("{}.{name}", decl.name);
                            cov.edge_ports.insert((i.clone(), member.clone()));
                            cov.omitted_nets.extend(sc.nets_of(&u.owner, &member));
                        }
                        if sc.m.signal_width(name).is_some() {
                            cov.omitted_nets.insert(sc.net.root(name).to_string());
                        }
                    }
                }
            }
        }
        if src.owner == Owner::Page && dst.owner == Owner::Page {
            for (a, b) in &pairs {
                cov.port_edges.insert((a.port.clone(), b.port.clone()));
                cov.port_edges.insert((b.port.clone(), a.port.clone()));
            }
        }
        sink.bindings.edges.insert(
            e.id.clone(),
            EdgeBinding {
                from: src.display.clone(),
                to: dst.display.clone(),
                // Only the pairs that connect: a mismatch is a finding, not a pair.
                pairs: pairs.iter().filter(|(a, b)| wired(a, b)).map(|(a, b)| [src.full(a), dst.full(b)]).collect(),
                derived,
            },
        );
        let rtl = vec![src.display.clone(), dst.display.clone()];
        let inst_source = |u: &Unit| match &u.owner {
            Owner::Inst(i, _) => sc.m.instance(i).and_then(|x| x.source.as_ref()),
            Owner::Page => None,
        };
        // unconnected
        let mut problems: Vec<String> = missing;
        for (a, b) in &pairs {
            if !wired(a, b) {
                problems.push(format!("{} is on {}, {} on {}", src.full(a), port_text(sc.m, a), dst.full(b), port_text(sc.m, b)));
            }
        }
        if !problems.is_empty() {
            sink.finding(
                &e.id,
                Rule::Unconnected,
                format!("{} does not connect to {}: {}", src.display, dst.display, problems.join("; ")),
                rtl.clone(),
                inst_source(&dst).or(inst_source(&src)),
            );
        }
        // direction
        let mut dirs = Vec::new();
        for (a, b) in &pairs {
            match (src.drives(a), dst.drives(b)) {
                (Some(true), Some(true)) => dirs.push(format!("{} and {} both drive the connection", src.full(a), dst.full(b))),
                (Some(false), Some(false)) if !shared_input(&src, a, &dst, b) => {
                    dirs.push(format!("neither {} nor {} drives the connection", src.full(a), dst.full(b)))
                }
                _ => {}
            }
        }
        if reversed(&src, &dst, &pairs) {
            dirs.push(format!("the edge is drawn from {} to {}, but values flow the other way", src.display, dst.display));
        } else if let (Some(rs), Some(rd)) = (src.role(), dst.role()) {
            if rs == rd {
                dirs.push(format!("both {} and {} are {} sides", src.display, dst.display, rs.name()));
            }
        }
        for u in [&src, &dst] {
            for p in &u.ports {
                if let (Some((drives, _)), Some(d)) = (p.expect, u.drives(p)) {
                    let expected = match u.owner {
                        Owner::Inst(..) => drives,
                        Owner::Page => !drives,
                    };
                    if d != expected {
                        let decl = match &u.decl {
                            Some(d) => format!("{} side of interface {}", d.side.name(), d.interface),
                            None => "diagram".into(),
                        };
                        dirs.push(format!(
                            "{} is {}, but the {decl} makes {} {}",
                            u.full(p),
                            dir_word(p.dir),
                            p.key,
                            match p.dir {
                                Direction::In => "an output",
                                _ => "an input",
                            }
                        ));
                    }
                }
            }
        }
        if !dirs.is_empty() {
            sink.finding(&e.id, Rule::Direction, dirs.join("; "), rtl.clone(), inst_source(&src).or(inst_source(&dst)));
        }
        // width
        let mut widths = Vec::new();
        for (a, b) in &pairs {
            if a.width != b.width {
                widths.push(format!("{} is {} bits, {} is {}", src.full(a), a.width, dst.full(b), b.width));
            }
        }
        for u in [&src, &dst] {
            for p in &u.ports {
                if let Some((_, w)) = p.expect {
                    if w != p.width {
                        let by = u.decl.as_ref().map_or("the diagram".into(), |d| format!("interface {}", d.interface));
                        widths.push(format!("{} is {} bits, but {by} declares {} as {w}", u.full(p), p.width, p.key));
                    }
                }
            }
        }
        if !widths.is_empty() {
            sink.finding(&e.id, Rule::Width, widths.join("; "), rtl.clone(), inst_source(&src).or(inst_source(&dst)));
        }
        // crossing
        if se.kind == Kind::Sync || de.kind == Kind::Sync {
            continue;
        }
        // Each connected pair: the clocks launching the driving port against
        // the clocks capturing the receiving port, along combinational paths
        // through the instances. What a page port sends out of the page
        // module is compared on the parent's page.
        let search = |u: &Unit, p: &UPort, width: u32, launch: bool| -> Search {
            let bits = full(Some(width));
            match &u.owner {
                Owner::Inst(i, _) if launch => sc.net.clocks.launch_of(&node(i, &p.port), bits),
                Owner::Inst(i, _) => sc.net.clocks.capture_of(&node(i, &p.port), bits, &BTreeSet::new()),
                Owner::Page if launch => sc.net.clocks.launch_of(&p.port, bits),
                Owner::Page => Search::default(),
            }
        };
        let (mut crossings, mut compared, mut unknown) = (Vec::new(), false, None);
        let (mut src_k, mut dst_k) = (BTreeSet::new(), BTreeSet::new());
        for (a, b) in pairs.iter().filter(|(a, b)| wired(a, b)) {
            let (from, fp, to, tp, forward) = match (src.drives(a), dst.drives(b)) {
                (Some(true), _) => (&src, *a, &dst, *b, true),
                (_, Some(true)) => (&dst, *b, &src, *a, false),
                _ => continue,
            };
            let width = fp.width.min(tp.width);
            let (mut l, mut c) = (search(from, fp, width, true), search(to, tp, width, false));
            if fp.bits.is_none() || tp.bits.is_none() {
                (l, c) = (unmapped(l), unmapped(c));
            }
            match crossing(sc.ctx, sc.module, &l, &c) {
                Crossing::Nothing => {}
                Crossing::Same => compared = true,
                Crossing::Unknown(why) => {
                    unknown.get_or_insert(why);
                }
                Crossing::Crosses { bits, launch, capture } => {
                    crossings.push(format!(
                        "{} is launched on {} and captured by {} on {}",
                        bits_text(&from.full(fp), Some(width), &bits),
                        clocks_text(&launch),
                        bits_text(&to.full(tp), Some(width), &bits),
                        clocks_text(&capture)
                    ));
                    let (fk, tk) = if forward { (&mut src_k, &mut dst_k) } else { (&mut dst_k, &mut src_k) };
                    fk.extend(launch);
                    tk.extend(capture);
                }
            }
        }
        let crosses = !crossings.is_empty();
        if crosses {
            sink.finding(
                &e.id,
                Rule::Crossing,
                format!(
                    "{} is clocked by {} and {} by {}, with no block of kind sync on the edge: {}",
                    src.display,
                    clocks_text(&src_k),
                    dst.display,
                    clocks_text(&dst_k),
                    crossings.join("; ")
                ),
                rtl,
                None,
            );
        }
        // What does not connect has no path to compare, whatever the rest shows.
        if !problems.is_empty() {
            sink.not_checked(&e.id, Rule::Crossing, unconnected_reason(&src, &dst));
        } else if let Some(why) = unknown.filter(|_| !crosses) {
            sink.not_checked(&e.id, Rule::Crossing, why);
        } else if !compared && !crosses {
            sink.not_applicable(&e.id, Rule::Crossing, nothing_to_compare(sc.ctx, sc.module));
        }
    }
}

/// Why `crossing` did not run on the disconnected ports of an edge.
fn unconnected_reason(src: &Unit, dst: &Unit) -> String {
    format!("{} does not connect to {}, so there is no path to compare; see the unconnected finding on this edge", src.display, dst.display)
}

fn dir_word(d: Direction) -> &'static str {
    match d {
        Direction::In => "an input",
        Direction::Out => "an output",
        Direction::Inout => "an inout",
    }
}

fn undrawn(sc: &SysCtx, sinks: &mut [Sink], cov: &Coverage) {
    if sinks.is_empty() {
        return;
    }
    // Paths from an input port to an output port through this module's own
    // logic, no instance between: drawn as an edge between their port
    // blocks, or omitted.
    for (input, output) in port_to_port(sc.m) {
        let omitted = [&input, &output].iter().any(|p| cov.omitted_nets.contains(sc.net.root(p)));
        if !omitted && !cov.port_edges.contains(&(input.clone(), output.clone())) {
            sinks[0].finding(
                "",
                Rule::Undrawn,
                format!(
                    "{input} reaches {output} through {} without an instance, but no edge joins them and neither is omitted",
                    sc.module
                ),
                vec![input.clone(), output.clone()],
                sc.m.assignments_to(&output).next().and_then(|a| a.source.as_ref()).or(sc.m.source.as_ref()),
            );
        }
    }
    for inst in &sc.m.instances {
        if cov.omitted_instances.contains(&inst.name) {
            continue;
        }
        let Some((pi, block)) = cov.drawn.get(&inst.name) else {
            sinks[0].finding(
                "",
                Rule::Undrawn,
                format!(
                    "instance {} (module {}) is neither drawn nor omitted on any system page of {}",
                    inst.name,
                    sc.ctx.graph.definition(&inst.module),
                    sc.module
                ),
                vec![inst.name.clone()],
                inst.source.as_ref(),
            );
            continue;
        };
        let mut open: BTreeSet<String> = BTreeSet::new();
        for c in &inst.connections {
            if c.sources.is_empty() {
                continue;
            }
            let key = (inst.name.clone(), c.port.clone());
            if cov.edge_ports.contains(&key) || cov.omitted_ports.contains(&key) {
                continue;
            }
            if c.sources.iter().any(|s| cov.omitted_nets.contains(sc.net.root(s))) {
                continue;
            }
            open.insert(c.port.clone());
        }
        if open.is_empty() {
            continue;
        }
        let groups = match sc.ctx.graph.modules.get(&inst.module) {
            Some(md) => unit_groups(sc.ctx.ifaces, &inst.module, md),
            None => open.iter().map(|p| (p.clone(), vec![p.clone()])).collect(),
        };
        let mut reported: BTreeSet<String> = BTreeSet::new();
        for (name, ports) in groups {
            let mut hit: Vec<String> = ports.iter().filter(|p| open.contains(*p)).cloned().collect();
            hit.sort();
            if hit.is_empty() {
                continue;
            }
            reported.extend(hit.iter().cloned());
            let what = if ports.len() == 1 && ports[0] == name {
                format!("port connection {}.{name}", inst.name)
            } else {
                format!("bundle {}.{name} ({})", inst.name, hit.join(", "))
            };
            sinks[*pi].finding(
                block,
                Rule::Undrawn,
                format!("{what} is connected in the RTL but neither drawn nor omitted"),
                hit.iter().map(|p| format!("{}.{p}", inst.name)).collect(),
                inst.source.as_ref(),
            );
        }
        for p in open.difference(&reported) {
            sinks[*pi].finding(
                block,
                Rule::Undrawn,
                format!("port connection {}.{p} is connected in the RTL but neither drawn nor omitted", inst.name),
                vec![format!("{}.{p}", inst.name)],
                inst.source.as_ref(),
            );
        }
    }
}

#[cfg(test)]
mod pair_tests {
    use super::*;

    fn port(key: &str, clock_or_reset: bool) -> UPort {
        UPort {
            key: key.into(),
            port: key.into(),
            dir: Direction::In,
            width: 1,
            nets: BTreeSet::new(),
            bits: None,
            clock_or_reset,
            expect: None,
        }
    }

    fn unit(single: bool, ports: Vec<UPort>) -> Unit {
        Unit { display: "u".into(), owner: Owner::Page, decl: None, single, ports }
    }

    #[test]
    fn a_bundle_clock_needs_no_partner_beside_one_data_signal() {
        let one = unit(true, vec![port("data", false)]);
        let bus = unit(false, vec![port("data", false), port("clk", true)]);
        let (pairs, missing) = pair(&one, &bus).unwrap();
        assert_eq!(pairs.iter().map(|(a, b)| (a.key.as_str(), b.key.as_str())).collect::<Vec<_>>(), [("data", "data")]);
        assert!(missing.is_empty());
        // Two data signals against one port is still a mismatch.
        let wide = unit(false, vec![port("data", false), port("valid", false), port("clk", true)]);
        assert!(pair(&one, &wide).is_err());
    }
}
