//! `scaffold`: SystemVerilog interfaces, module skeletons, top wiring and a
//! testbench template from a system page. The output belongs to the user.
//!
//! Each edge names its two endpoints (`u_core.dmem u_xbar.m`, or a bundle
//! alone on a `port` block). An endpoint's signals come from, in order: a
//! bundle or wire declared in an interface type file or on a text page; the ports of a module already
//! in the design; or the other endpoint, mirrored. Two endpoints neither
//! side describes are one 1-bit wire. The plan is built first and checked
//! for consistency, then written as text.

use crate::bind::iface::{Active, InterfaceSet, Side, SignalDir};
use crate::diagram::{Kind, Level, Page};
use crate::graph::{Direction, ImplGraph};
use std::collections::{BTreeMap, BTreeSet};

/// One file to write, relative to the output directory.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct GeneratedFile {
    pub path: String,
    pub text: String,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Scaffolded {
    pub files: Vec<GeneratedFile>,
    /// Things the user should know, such as connections `check` will report.
    pub notes: Vec<String>,
}

/// A module port in the plan.
#[derive(Debug, Clone, PartialEq, Eq)]
pub(crate) enum PPort {
    Plain {
        dir: Direction,
        width: u32,
    },
    /// An interface port: `<iface>.<modport> name`.
    Iface {
        iface: String,
        side: Side,
    },
}

#[derive(Debug, Clone, Default)]
pub(crate) struct PModule {
    pub ports: BTreeMap<String, PPort>,
    /// Declaration order: clocks and resets first, then by first use.
    pub order: Vec<String>,
}

#[derive(Debug, Clone)]
pub(crate) struct PInst {
    pub name: String,
    pub module: String,
    /// Port to the net or top port it connects to.
    pub conns: BTreeMap<String, String>,
}

#[derive(Debug, Clone, Default)]
pub(crate) struct Plan {
    pub top: String,
    pub clocks: Vec<String>,
    pub resets: Vec<(String, Active)>,
    /// Modules to generate, the top excluded.
    pub modules: BTreeMap<String, PModule>,
    pub top_ports: PModule,
    /// Top ports grouped by the `port` block they came from: (label, ports).
    pub externals: Vec<(String, Vec<String>)>,
    pub nets: BTreeMap<String, u32>,
    /// Interface instances in the top: name to interface type.
    pub iface_insts: BTreeMap<String, String>,
    pub insts: Vec<PInst>,
    /// `assign lhs = rhs;` in the top.
    pub assigns: Vec<(String, String)>,
    pub ifaces_used: BTreeSet<String>,
    /// Ports made 1 bit wide because neither end states a width: `module.port`.
    pub assumed: BTreeSet<String>,
}

#[derive(Debug, Clone, PartialEq)]
enum End {
    Inst { inst: String, module: String },
    Page,
}

/// An endpoint's signals as far as known.
#[derive(Debug, Clone)]
enum Shape {
    /// (key, port name, direction seen from the owning module, width).
    Plain(Vec<(String, String, Direction, u32)>),
    Iface {
        iface: String,
        side: Side,
        port: String,
    },
    Unknown,
}

fn rev(d: Direction) -> Direction {
    match d {
        Direction::In => Direction::Out,
        Direction::Out => Direction::In,
        Direction::Inout => Direction::Inout,
    }
}

struct Builder<'a> {
    page: &'a Page,
    ifaces: &'a InterfaceSet,
    graph: Option<&'a ImplGraph>,
    plan: Plan,
    errors: Vec<String>,
    drv_net: BTreeMap<(String, String), String>,
}

impl Builder<'_> {
    fn err(&mut self, element: &str, msg: String) {
        self.errors.push(format!("{}#{}: {element}: {msg}", self.page.file, self.page.page));
    }

    fn existing(&self, module: &str) -> Option<&crate::graph::Module> {
        self.graph.and_then(|g| g.modules.get(module))
    }

    fn module_of(&self, end: &End) -> String {
        match end {
            End::Inst { module, .. } => module.clone(),
            End::Page => self.page.module.clone(),
        }
    }

    fn shape(&mut self, end: &End, unit: &str) -> Result<Shape, String> {
        let module = self.module_of(end);
        let ifaces = self.ifaces;
        if let Some(decl) = ifaces.bundle(&module, unit) {
            let iface = ifaces.interface_of(decl).clone();
            self.plan.ifaces_used.insert(iface.name.clone());
            return Ok(match &decl.prefix {
                None => Shape::Iface { iface: iface.name.clone(), side: decl.side, port: unit.to_string() },
                Some(prefix) => Shape::Plain(
                    iface
                        .signals
                        .iter()
                        .map(|s| {
                            let drives = (s.dir == SignalDir::Out) == (decl.side == Side::Initiator);
                            let dir = if drives { Direction::Out } else { Direction::In };
                            (s.name.clone(), format!("{prefix}{}", s.name), dir, s.width)
                        })
                        .collect(),
                ),
            });
        }
        if let Some((dir, width)) = ifaces.wire(&module, unit) {
            return Ok(Shape::Plain(vec![(unit.to_string(), unit.to_string(), dir, width)]));
        }
        if let Some(md) = self.existing(&module) {
            if let Some(p) = md.ports.iter().find(|p| p.name == unit) {
                return Ok(Shape::Plain(vec![(unit.to_string(), p.name.clone(), p.dir, p.width)]));
            }
            let prefix = format!("{unit}_");
            let ports: Vec<_> = md
                .ports
                .iter()
                .filter_map(|p| p.name.strip_prefix(&prefix).map(|k| (k.to_string(), p.name.clone(), p.dir, p.width)))
                .collect();
            if ports.is_empty() {
                return Err(format!("{module} exists in the design and has no port or bundle {unit}"));
            }
            return Ok(Shape::Plain(ports));
        }
        Ok(Shape::Unknown)
    }

    fn add_port(&mut self, end: &End, name: &str, port: PPort) -> Result<(), String> {
        let (label, m) = match end {
            End::Page => (self.plan.top.clone(), &mut self.plan.top_ports),
            End::Inst { module, .. } => {
                if self.graph.and_then(|g| g.modules.get(module)).is_some() {
                    return Ok(());
                }
                (module.clone(), self.plan.modules.entry(module.clone()).or_default())
            }
        };
        match m.ports.get(name) {
            Some(prev) if prev != &port => Err(format!("port {name} of {label} is used two ways: {prev:?} and {port:?}")),
            Some(_) => Ok(()),
            None => {
                m.ports.insert(name.to_string(), port);
                m.order.push(name.to_string());
                Ok(())
            }
        }
    }

    fn connect(&mut self, end: &End, port: &str, net: &str) -> Result<(), String> {
        let End::Inst { inst, .. } = end else { return Ok(()) };
        let pi = self.plan.insts.iter_mut().find(|i| &i.name == inst).expect("instances are planned first");
        match pi.conns.get(port) {
            Some(prev) if prev != net => Err(format!("{inst}.{port} is on two edges")),
            _ => {
                pi.conns.insert(port.to_string(), net.to_string());
                Ok(())
            }
        }
    }

    /// Wires one pair of plain ports. `a` and `b` are (end, port, dir as seen from its owner, width).
    fn wire(&mut self, a: (&End, &str, Direction, u32), b: (&End, &str, Direction, u32)) -> Result<(), String> {
        let drives = |e: &End, d: Direction| match e {
            End::Inst { .. } => d == Direction::Out,
            End::Page => d == Direction::In,
        };
        let (drv, rcv) = match (drives(a.0, a.2), drives(b.0, b.2)) {
            (true, false) => (a, b),
            (false, true) => (b, a),
            (true, true) => return Err(format!("{} and {} both drive the connection", show(a.0, a.1), show(b.0, b.1))),
            (false, false) => return Err(format!("neither {} nor {} drives the connection", show(a.0, a.1), show(b.0, b.1))),
        };
        if a.3 != b.3 {
            return Err(format!("{} is {} bits and {} is {}", show(a.0, a.1), a.3, show(b.0, b.1), b.3));
        }
        match (drv.0, rcv.0) {
            // An input port straight to an output port.
            (End::Page, End::Page) => {
                self.plan.assigns.push((rcv.1.to_string(), drv.1.to_string()));
                Ok(())
            }
            (End::Page, _) => self.connect(rcv.0, rcv.1, drv.1),
            (End::Inst { inst, .. }, End::Page) => {
                let key = (inst.clone(), drv.1.to_string());
                match self.drv_net.get(&key).cloned() {
                    Some(net) if net != rcv.1 => {
                        self.plan.assigns.push((rcv.1.to_string(), net));
                        Ok(())
                    }
                    _ => {
                        self.drv_net.insert(key, rcv.1.to_string());
                        self.connect(drv.0, drv.1, rcv.1)
                    }
                }
            }
            (End::Inst { inst, .. }, End::Inst { .. }) => {
                let key = (inst.clone(), drv.1.to_string());
                let net = self.drv_net.get(&key).cloned().unwrap_or_else(|| format!("{inst}_{}", drv.1));
                self.drv_net.insert(key, net.clone());
                self.plan.nets.insert(net.clone(), drv.3);
                self.connect(drv.0, drv.1, &net)?;
                self.connect(rcv.0, rcv.1, &net)
            }
        }
    }

    fn edge(&mut self, id: &str, src: (End, String), dst: (End, String)) -> Result<(), String> {
        let inst_inst = src.0 != End::Page && dst.0 != End::Page;
        let mirror = |d: Direction| if inst_inst { rev(d) } else { d };
        let a = self.shape(&src.0, &src.1)?;
        let b = self.shape(&dst.0, &dst.1)?;
        let name_for = |unit: &str, key: &str, single: bool| if single { unit.to_string() } else { format!("{unit}_{key}") };
        let (a, b) = match (a, b) {
            (Shape::Unknown, Shape::Unknown) => {
                for (end, name) in [(&src.0, &src.1), (&dst.0, &dst.1)] {
                    let m = self.module_of(end);
                    self.plan.assumed.insert(format!("{m}.{name}"));
                }
                let out = match src.0 {
                    End::Page => Direction::In,
                    _ => Direction::Out,
                };
                let inn = match dst.0 {
                    End::Page => Direction::Out,
                    _ => Direction::In,
                };
                (Shape::Plain(vec![(String::new(), src.1.clone(), out, 1)]), Shape::Plain(vec![(String::new(), dst.1.clone(), inn, 1)]))
            }
            (Shape::Plain(p), Shape::Unknown) => {
                let single = p.len() == 1;
                let q = p.iter().map(|(k, _, d, w)| (k.clone(), name_for(&dst.1, k, single), mirror(*d), *w)).collect();
                (Shape::Plain(p), Shape::Plain(q))
            }
            (Shape::Unknown, Shape::Plain(q)) => {
                let single = q.len() == 1;
                let p = q.iter().map(|(k, _, d, w)| (k.clone(), name_for(&src.1, k, single), mirror(*d), *w)).collect();
                (Shape::Plain(p), Shape::Plain(q))
            }
            (Shape::Iface { iface, side, port }, Shape::Unknown) => {
                let other = if inst_inst { side.other() } else { side };
                (Shape::Iface { iface: iface.clone(), side, port }, Shape::Iface { iface, side: other, port: dst.1.clone() })
            }
            (Shape::Unknown, Shape::Iface { iface, side, port }) => {
                let other = if inst_inst { side.other() } else { side };
                (Shape::Iface { iface: iface.clone(), side: other, port: src.1.clone() }, Shape::Iface { iface, side, port })
            }
            (a, b) => (a, b),
        };
        match (a, b) {
            (Shape::Plain(p), Shape::Plain(q)) => {
                let single = p.len() == 1 && q.len() == 1;
                let keys: BTreeSet<&String> = p.iter().chain(q.iter()).map(|x| &x.0).collect();
                for k in keys {
                    let (x, y) =
                        if single { (Some(&p[0]), Some(&q[0])) } else { (p.iter().find(|x| &x.0 == k), q.iter().find(|x| &x.0 == k)) };
                    let (Some(x), Some(y)) = (x, y) else {
                        return Err(format!("{id}: signal {k} is in only one of {} and {}", src.1, dst.1));
                    };
                    self.add_port(&src.0, &x.1, PPort::Plain { dir: x.2, width: x.3 })?;
                    self.add_port(&dst.0, &y.1, PPort::Plain { dir: y.2, width: y.3 })?;
                    self.wire((&src.0, &x.1, x.2, x.3), (&dst.0, &y.1, y.2, y.3))?;
                    if single {
                        break;
                    }
                }
                Ok(())
            }
            (Shape::Iface { iface: ia, side: sa, port: pa }, Shape::Iface { iface: ib, side: sb, port: pb }) => {
                if ia != ib {
                    return Err(format!("{id}: {} is interface {ia} but {} is {ib}", src.1, dst.1));
                }
                if inst_inst && sa == sb {
                    return Err(format!("{id}: both ends are {} sides of {ia}", sa.name()));
                }
                self.plan.ifaces_used.insert(ia.clone());
                self.add_port(&src.0, &pa, PPort::Iface { iface: ia.clone(), side: sa })?;
                self.add_port(&dst.0, &pb, PPort::Iface { iface: ib, side: sb })?;
                let net = match (&src.0, &dst.0) {
                    (End::Page, _) => pa.clone(),
                    (_, End::Page) => pb.clone(),
                    (End::Inst { inst, .. }, _) => {
                        let n = format!("{inst}_{pa}_if");
                        self.plan.iface_insts.insert(n.clone(), ia);
                        n
                    }
                };
                self.connect(&src.0, &pa, &net)?;
                self.connect(&dst.0, &pb, &net)
            }
            _ => Err(format!("{id}: an interface port connects only to an interface port ({} and {})", src.1, dst.1)),
        }
    }
}

fn show(e: &End, port: &str) -> String {
    match e {
        End::Inst { inst, .. } => format!("{inst}.{port}"),
        End::Page => port.to_string(),
    }
}

/// Builds the plan for `page`. `graph`, when given, is the elaborated design:
/// blocks whose module already exists get no skeleton and are wired by their real ports.
pub(crate) fn plan(page: &Page, ifaces: &InterfaceSet, graph: Option<&ImplGraph>) -> Result<Plan, Vec<String>> {
    let here = format!("{}#{}", page.file, page.page);
    if page.level != Level::System {
        return Err(vec![format!(
            "{here}: scaffold takes a system page; this page is a {} page, whose blocks carry no widths or functions",
            page.level
        )]);
    }
    let mut b = Builder {
        page,
        ifaces,
        graph,
        plan: Plan { top: page.module.clone(), ..Default::default() },
        errors: vec![],
        drv_net: BTreeMap::new(),
    };
    if graph.is_some_and(|g| g.modules.contains_key(&page.module)) {
        b.errors.push(format!("{here}: module {} already exists in the design sources; scaffold starts a new design", page.module));
    }
    // Instances.
    let mut inst_of: BTreeMap<String, End> = BTreeMap::new();
    for blk in &page.blocks {
        if !matches!(blk.kind, Kind::Module | Kind::Sync) {
            continue;
        }
        let (Some(module), [inst]) = (&blk.module, blk.rtl.as_slice()) else {
            b.err(&blk.id, "a block to scaffold needs module data and rtl naming one instance".into());
            continue;
        };
        if b.plan.insts.iter().any(|i| &i.name == inst) {
            b.err(&blk.id, format!("instance {inst} is drawn twice"));
            continue;
        }
        if module == &page.module {
            b.err(&blk.id, format!("{inst} would instantiate the page module {module} inside itself"));
            continue;
        }
        b.plan.insts.push(PInst { name: inst.clone(), module: module.clone(), conns: BTreeMap::new() });
        if b.existing(module).is_none() {
            b.plan.modules.entry(module.clone()).or_default();
        }
        inst_of.insert(blk.id.clone(), End::Inst { inst: inst.clone(), module: module.clone() });
    }
    // Clocks and resets: from the interface types on the page, else clk and rst_n.
    let mut used: BTreeSet<&str> = BTreeSet::new();
    for e in &page.edges {
        for (n, blk) in e.rtl.iter().zip([&e.source, &e.target]) {
            let module = match inst_of.get(blk) {
                Some(End::Inst { module, .. }) => module.as_str(),
                _ => page.module.as_str(),
            };
            let unit = n.split_once('.').map_or(n.as_str(), |(_, u)| u);
            if let Some(d) = ifaces.bundle(module, unit) {
                used.insert(d.interface.as_str());
            }
        }
    }
    for i in &used {
        let t = &ifaces.interfaces[*i];
        if !b.plan.clocks.contains(&t.clock) {
            b.plan.clocks.push(t.clock.clone());
        }
        if !b.plan.resets.iter().any(|(r, _)| r == &t.reset) {
            b.plan.resets.push((t.reset.clone(), t.reset_active));
        }
    }
    if b.plan.clocks.is_empty() {
        b.plan.clocks.push("clk".into());
        b.plan.resets.push(("rst_n".into(), Active::Low));
    }
    let cr: Vec<String> = b.plan.clocks.iter().cloned().chain(b.plan.resets.iter().map(|r| r.0.clone())).collect();
    for name in &cr {
        b.plan.top_ports.ports.insert(name.clone(), PPort::Plain { dir: Direction::In, width: 1 });
        b.plan.top_ports.order.push(name.clone());
        for m in b.plan.modules.values_mut() {
            m.ports.insert(name.clone(), PPort::Plain { dir: Direction::In, width: 1 });
            m.order.push(name.clone());
        }
    }
    let graph_ports: BTreeMap<String, BTreeSet<String>> = b
        .plan
        .insts
        .iter()
        .filter_map(|i| b.existing(&i.module).map(|md| (i.name.clone(), md.ports.iter().map(|p| p.name.clone()).collect())))
        .collect();
    for i in &mut b.plan.insts {
        for name in &cr {
            if graph_ports.get(&i.name).is_none_or(|ports| ports.contains(name)) {
                i.conns.insert(name.clone(), name.clone());
            }
        }
    }
    // Edges.
    let mut edges: Vec<&crate::diagram::DiagramEdge> = page.edges.iter().collect();
    edges.sort_by(|x, y| x.id.cmp(&y.id));
    let mut on_edges: BTreeMap<String, Vec<String>> = BTreeMap::new();
    for e in edges {
        if e.rtl.len() != 2 {
            b.err(&e.id, "scaffold needs edge rtl naming both endpoints, source first (u_core.dmem u_xbar.m)".into());
            continue;
        }
        let mut ends = Vec::new();
        for (n, blk) in e.rtl.iter().zip([&e.source, &e.target]) {
            match inst_of.get(blk) {
                Some(end @ End::Inst { inst, .. }) => match n.split_once('.') {
                    Some((i, unit)) if i == inst.as_str() => ends.push((end.clone(), unit.to_string())),
                    _ => b.err(&e.id, format!("{n} must name a bundle of {inst}: {inst}.<bundle>")),
                },
                None if page.block(blk).is_some_and(|x| x.kind == Kind::Port) => {
                    on_edges.entry(blk.clone()).or_default().push(n.clone());
                    ends.push((End::Page, n.clone()));
                }
                _ => b.err(&e.id, "an end block is not a module, sync or port block".into()),
            }
        }
        if ends.len() == 2 {
            let dst = ends.pop().expect("two ends");
            let src = ends.pop().expect("two ends");
            if let Err(msg) = b.edge(&e.id, src, dst) {
                b.err(&e.id, msg);
            }
        }
    }
    // External bundles, by port block.
    for blk in page.blocks.iter().filter(|x| x.kind == Kind::Port) {
        let mut ports = Vec::new();
        for n in &blk.rtl {
            if cr.contains(n) {
                continue;
            }
            if !on_edges.get(&blk.id).is_some_and(|v| v.contains(n)) {
                b.err(&blk.id, format!("{n} is on no edge, so scaffold cannot tell its direction or width"));
                continue;
            }
            let prefix = format!("{n}_");
            ports.extend(b.plan.top_ports.order.iter().filter(|p| *p == n || p.starts_with(&prefix)).cloned());
        }
        if !ports.is_empty() {
            let label = if blk.label.is_empty() { blk.id.clone() } else { crate::diagram::one_line(&blk.label) };
            b.plan.externals.push((label, ports));
        }
    }
    if b.errors.is_empty() {
        Ok(b.plan)
    } else {
        b.errors.sort();
        b.errors.dedup();
        Err(b.errors)
    }
}

/// Generates the files for `page` (a system page). `graph`, when given, is the
/// elaborated design: blocks whose module already exists get no skeleton.
pub fn scaffold(page: &Page, ifaces: &InterfaceSet, graph: Option<&ImplGraph>) -> Result<Scaffolded, Vec<String>> {
    let plan = plan(page, ifaces, graph)?;
    let origin = format!("{}#{}", page.file, page.page);
    let mut files = Vec::new();
    for name in &plan.ifaces_used {
        files.push(GeneratedFile { path: format!("{name}.sv"), text: write_iface(ifaces, name) });
    }
    for (name, m) in &plan.modules {
        files.push(GeneratedFile { path: format!("{name}.sv"), text: write_module(name, m, &origin) });
    }
    files.push(GeneratedFile { path: format!("{}.sv", plan.top), text: write_top(&plan, ifaces, &origin) });
    files.push(GeneratedFile { path: format!("tb_{}.sv", plan.top), text: write_tb(&plan, ifaces) });
    let mut seen = BTreeSet::new();
    let dup: Vec<String> = files.iter().filter(|f| !seen.insert(f.path.clone())).map(|f| f.path.clone()).collect();
    if !dup.is_empty() {
        return Err(vec![format!("{origin}: two generated files share a name: {}; rename the module or interface type", dup.join(", "))]);
    }
    let mut notes = Vec::new();
    let omitted: BTreeSet<&str> = page.omissions.iter().flat_map(|o| o.rtl.iter().map(String::as_str)).collect();
    let open: Vec<&str> =
        plan.clocks.iter().map(String::as_str).chain(plan.resets.iter().map(|r| r.0.as_str())).filter(|n| !omitted.contains(n)).collect();
    if !open.is_empty() && !plan.insts.is_empty() {
        notes.push(format!(
            "{origin} does not omit {}: the generated top connects them to every instance, so check reports those connections as undrawn until the page omits them",
            open.join(" ")
        ));
    }
    if !plan.assumed.is_empty() {
        let list: Vec<&str> = plan.assumed.iter().map(String::as_str).collect();
        notes.push(format!("no interface type states a width for {}, so each is 1 bit", list.join(", ")));
    }
    Ok(Scaffolded { files, notes })
}

fn ty(width: u32) -> String {
    if width <= 1 {
        "logic".into()
    } else {
        format!("logic [{}:0]", width - 1)
    }
}

fn dir_kw(d: Direction) -> &'static str {
    match d {
        Direction::In => "input ",
        Direction::Out => "output",
        Direction::Inout => "inout ",
    }
}

fn port_list(m: &PModule) -> String {
    let lines: Vec<String> = m
        .order
        .iter()
        .map(|name| match &m.ports[name] {
            PPort::Plain { dir, width } => format!("  {} {} {name}", dir_kw(*dir), ty(*width)),
            PPort::Iface { iface, side } => format!("  {iface}.{} {name}", side.name()),
        })
        .collect();
    lines.join(",\n")
}

fn write_iface(ifaces: &InterfaceSet, name: &str) -> String {
    let t = &ifaces.interfaces[name];
    let mut s = format!("`timescale 1ns/1ps\n// {name}: generated by circus scaffold from interface type {name}.\ninterface {name} (input logic {}, input logic {});\n", t.clock, t.reset);
    for sig in &t.signals {
        s.push_str(&format!("  {} {};\n", ty(sig.width), sig.name));
    }
    for side in [Side::Initiator, Side::Target] {
        let mut groups: Vec<String> = vec![format!("input {}, {}", t.clock, t.reset)];
        for sig in &t.signals {
            let drives = (sig.dir == SignalDir::Out) == (side == Side::Initiator);
            groups.push(format!("{} {}", if drives { "output" } else { "input" }, sig.name));
        }
        s.push_str(&format!("  modport {} ({});\n", side.name(), groups.join(", ")));
    }
    s.push_str("endinterface\n");
    s
}

fn write_module(name: &str, m: &PModule, origin: &str) -> String {
    format!(
        "`timescale 1ns/1ps\n// {name}: generated by circus scaffold from {origin}.\n// The ports come from the diagram's edges and interface types; the body is yours.\nmodule {name} (\n{}\n);\n\nendmodule\n",
        port_list(m)
    )
}

fn write_top(plan: &Plan, ifaces: &InterfaceSet, origin: &str) -> String {
    let mut s = format!(
        "`timescale 1ns/1ps\n// {}: generated by circus scaffold from {origin}.\n// Instances and wiring follow the diagram's blocks and edges.\nmodule {} (\n{}\n);\n",
        plan.top,
        plan.top,
        port_list(&plan.top_ports)
    );
    if !plan.nets.is_empty() {
        s.push('\n');
        for (n, w) in &plan.nets {
            s.push_str(&format!("  {} {n};\n", ty(*w)));
        }
    }
    if !plan.iface_insts.is_empty() {
        s.push('\n');
        for (n, i) in &plan.iface_insts {
            let t = iface_conns(ifaces, i);
            s.push_str(&format!("  {i} {n} ({t});\n"));
        }
    }
    let mut insts = plan.insts.clone();
    insts.sort_by(|a, b| a.name.cmp(&b.name));
    for i in &insts {
        let w = i.conns.keys().map(String::len).max().unwrap_or(0);
        let conns: Vec<String> = i.conns.iter().map(|(p, n)| format!("    .{p:<w$} ({n})")).collect();
        s.push_str(&format!("\n  {} {} (\n{}\n  );\n", i.module, i.name, conns.join(",\n")));
    }
    if !plan.assigns.is_empty() {
        s.push('\n');
        for (l, r) in &plan.assigns {
            s.push_str(&format!("  assign {l} = {r};\n"));
        }
    }
    s.push_str("endmodule\n");
    s
}

/// `.clk(clk), .rst_n(rst_n)` for an interface instance: the top has a clock
/// and reset input of the same names as the interface's.
fn iface_conns(ifaces: &InterfaceSet, iface: &str) -> String {
    let t = &ifaces.interfaces[iface];
    format!(".{c}({c}), .{r}({r})", c = t.clock, r = t.reset)
}

fn write_tb(plan: &Plan, ifaces: &InterfaceSet) -> String {
    let tb = format!("tb_{}", plan.top);
    let mut s = format!(
        "`timescale 1ns/1ps\n// {tb}: generated by circus scaffold. It drives clock and reset, holds valid low on\n// the bundles it drives, and dumps a waveform for circus view.\nmodule {tb};\n"
    );
    for c in &plan.clocks {
        s.push_str(&format!("  logic {c} = 1'b0;\n  always #5 {c} = ~{c};\n"));
    }
    for (r, active) in &plan.resets {
        let (on, off) = match active {
            Active::Low => ("1'b0", "1'b1"),
            Active::High => ("1'b1", "1'b0"),
        };
        s.push_str(&format!(
            "  logic {r} = {on}; // asserted\n  initial begin\n    repeat (4) @(posedge {});\n    {r} = {off};\n  end\n",
            plan.clocks[0]
        ));
    }
    let cr: BTreeSet<&str> = plan.clocks.iter().map(String::as_str).chain(plan.resets.iter().map(|r| r.0.as_str())).collect();
    s.push('\n');
    let mut conns = Vec::new();
    for name in &plan.top_ports.order {
        if cr.contains(name.as_str()) {
            conns.push(name.clone());
            continue;
        }
        match &plan.top_ports.ports[name] {
            PPort::Plain { width, .. } => s.push_str(&format!("  {} {name};\n", ty(*width))),
            PPort::Iface { iface, .. } => s.push_str(&format!("  {iface} {name} ({});\n", iface_conns(ifaces, iface))),
        }
        conns.push(name.clone());
    }
    let w = conns.iter().map(String::len).max().unwrap_or(0);
    let list: Vec<String> = conns.iter().map(|c| format!("    .{c:<w$} ({c})")).collect();
    s.push_str(&format!("\n  {} dut (\n{}\n  );\n", plan.top, list.join(",\n")));
    for (label, ports) in &plan.externals {
        let mut drive = Vec::new();
        let mut watch = Vec::new();
        for p in ports {
            match &plan.top_ports.ports[p] {
                PPort::Plain { dir: Direction::In, .. } => drive.push(format!("    {p} = '0;\n")),
                PPort::Plain { .. } => watch.push(p.clone()),
                PPort::Iface { iface, side } => {
                    // The testbench is the other side of the top's interface port.
                    let t = &ifaces.interfaces[iface];
                    for sig in &t.signals {
                        let top_drives = (sig.dir == SignalDir::Out) == (*side == Side::Initiator);
                        if top_drives {
                            watch.push(format!("{p}.{}", sig.name));
                        } else {
                            drive.push(format!("    {p}.{} = '0;\n", sig.name));
                        }
                    }
                }
            }
        }
        if !drive.is_empty() {
            s.push_str(&format!(
                "\n  // Driver for {label}: every input starts at zero, so valid is held low. Add stimulus here.\n  initial begin\n{}  end\n",
                drive.concat()
            ));
        }
        if !watch.is_empty() {
            s.push_str(&format!("\n  // Monitor for {label}: {}. Add checks here.\n", watch.join(", ")));
        }
    }
    s.push_str(&format!(
        "\n  initial begin\n    $dumpfile(\"{tb}.vcd\");\n    $dumpvars(0, {tb});\n  end\n\n  initial begin\n    #100000;\n    $finish;\n  end\nendmodule\n"
    ));
    s
}

#[cfg(test)]
mod tests;
