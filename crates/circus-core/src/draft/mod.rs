//! `draft`: a new one-page `.drawio` file laid out from the implementation
//! graph, for one module at one level. The output belongs to the user.
//!
//! System level: one `module` block per instance, one `port` block per
//! bundle or port of the module, an edge per wired bundle pair, and an
//! omission for the clock and reset connections. Register level: one block
//! per register, combinational target, port bundle and instance, and an edge
//! per direct path between blocks. Every edge names its RTL, so `check`
//! reports no findings on an unedited draft.
//!
//! Layout is layered left to right. Every edge leaves its source's right
//! side and enters its target's left side, with explicit orthogonal
//! waypoints in the channels between layers, so draw.io and the loader draw
//! the same route.

mod layout;

use crate::bind::iface::InterfaceSet;
use crate::bind::net::Nets;
use crate::check::register::{direct_paths, instance_nets, Bound, PageState};
use crate::check::system::{pair, reversed, unit_groups, wired, Owner, SysCtx, Unit};
use crate::check::Ctx;
use crate::diagram::styles::{shape, EDGE_STYLE};
use crate::diagram::xml::escape_attr;
use crate::diagram::{Kind, Level};
use crate::graph::{AssignKind, Direction, Expr, ImplGraph, Module, Op};
use std::collections::{BTreeMap, BTreeSet};

#[derive(Debug, Clone)]
struct DBlock {
    id: String,
    kind: Kind,
    label: String,
    rtl: Vec<String>,
    module: Option<String>,
    /// Ports of the page module: inputs go left, outputs right.
    side: Option<Direction>,
}

#[derive(Debug, Clone)]
struct DEdge {
    src: usize,
    dst: usize,
    rtl: String,
}

struct Model {
    blocks: Vec<DBlock>,
    edges: Vec<DEdge>,
    omission: Option<(Vec<String>, String)>,
}

/// Returns the `.drawio` XML text of a one-page draft of `module` at `level`.
/// `page` names the page. Errors name the missing module and the modules that exist.
pub fn draft(graph: &ImplGraph, module: &str, level: Level, ifaces: &InterfaceSet, page: &str) -> Result<String, String> {
    let Some(m) = graph.modules.get(module) else {
        let names: Vec<&str> = graph.modules.keys().map(String::as_str).collect();
        return Err(format!("module {module} is not in the elaboration; modules: {}", names.join(", ")));
    };
    let ctx = Ctx { graph, ifaces, nets: Nets::new(graph) };
    let Some(net) = ctx.nets.get(module) else {
        return Err(format!("module {module} instantiates itself; it cannot be drafted"));
    };
    let model = match level {
        Level::System => system_model(&SysCtx { ctx: &ctx, module, m, net }),
        Level::Register => register_model(&ctx, module, m),
    };
    Ok(write(&model, module, level, page))
}

fn ident(s: &str) -> String {
    s.chars().map(|c| if c.is_ascii_alphanumeric() || c == '_' { c } else { '_' }).collect()
}

struct Ids(BTreeSet<String>);

impl Ids {
    fn take(&mut self, base: &str) -> String {
        let base = ident(base);
        let mut id = base.clone();
        let mut n = 2;
        while !self.0.insert(id.clone()) {
            id = format!("{base}_{n}");
            n += 1;
        }
        id
    }
}

/// The direction shared by every port in `ports`, if they share one.
fn port_side(m: &Module, ports: &[String]) -> Option<Direction> {
    let mut dirs = ports.iter().filter_map(|p| m.ports.iter().find(|q| &q.name == p)).map(|p| p.dir);
    let first = dirs.next()?;
    dirs.all(|d| d == first).then_some(first)
}

// ---------------------------------------------------------------- system

fn system_model(sc: &SysCtx) -> Model {
    let m = sc.m;
    let mut ids = Ids(["0", "1"].iter().map(|s| s.to_string()).collect());
    let mut blocks: Vec<DBlock> = Vec::new();
    // Clock and reset nets are omitted, not drawn.
    let page_cr: BTreeSet<String> = sc.net.clock_ports.union(&sc.net.reset_ports).cloned().collect();
    let mut omit: BTreeSet<String> = page_cr.clone();
    let mut child_cr: BTreeMap<String, BTreeSet<String>> = BTreeMap::new();
    for inst in &m.instances {
        let Some(child) = sc.ctx.nets.get(&inst.module) else { continue };
        let cr: BTreeSet<String> = child.clock_ports.union(&child.reset_ports).cloned().collect();
        for c in &inst.connections {
            if cr.contains(&c.port) && !c.sources.iter().all(|s| page_cr.contains(sc.net.root(s)) || page_cr.contains(s)) {
                omit.insert(format!("{}.{}", inst.name, c.port));
            }
        }
        child_cr.insert(inst.name.clone(), cr);
    }

    // Endpoints: (block index, unit).
    let mut ends: Vec<(usize, Unit)> = Vec::new();
    let single_units = |owner: &Owner, md: &Module, mname: &str, skip: &BTreeSet<String>| -> Vec<Unit> {
        let mut out = Vec::new();
        for (name, ports) in unit_groups(sc.ctx.ifaces, mname, md) {
            if ports.iter().any(|p| skip.contains(p)) {
                for p in ports.iter().filter(|p| !skip.contains(*p)) {
                    out.extend(sc.unit(owner, p).ok());
                }
            } else if let Ok(u) = sc.unit(owner, &name) {
                out.push(u);
            }
        }
        out
    };
    for u in single_units(&Owner::Page, m, sc.module, &page_cr) {
        let ports: Vec<String> = u.ports.iter().map(|p| p.port.clone()).collect();
        let name = u.display.clone();
        let label = name.clone();
        blocks.push(DBlock {
            id: ids.take(&format!("port_{name}")),
            kind: Kind::Port,
            label,
            rtl: vec![name],
            module: None,
            side: port_side(m, &ports),
        });
        ends.push((blocks.len() - 1, u));
    }
    for inst in &m.instances {
        let kind = Kind::Module;
        blocks.push(DBlock {
            id: ids.take(&inst.name),
            kind,
            label: format!("{}<br>{}", sc.ctx.graph.definition(&inst.module), inst.name),
            rtl: vec![inst.name.clone()],
            module: Some(sc.ctx.graph.definition(&inst.module).to_string()),
            side: None,
        });
        let bi = blocks.len() - 1;
        let Some(md) = sc.ctx.graph.modules.get(&inst.module) else { continue };
        let owner = Owner::Inst(inst.name.clone(), inst.module.clone());
        let skip = child_cr.get(&inst.name).cloned().unwrap_or_default();
        for u in single_units(&owner, md, &inst.module, &skip) {
            ends.push((bi, u));
        }
    }

    // Unit-level edges: whole bundles wired to each other.
    let mut edges: Vec<DEdge> = Vec::new();
    let mut seen: BTreeSet<(usize, usize, String)> = BTreeSet::new();
    let mut covered: BTreeSet<(String, String)> = BTreeSet::new();
    let full = |u: &Unit, p: &str| match &u.owner {
        Owner::Inst(i, _) => format!("{i}.{p}"),
        Owner::Page => p.to_string(),
    };
    let mut add = |src: usize, dst: usize, rtl: String, edges: &mut Vec<DEdge>| {
        if src != dst && seen.insert((src, dst, rtl.clone())) {
            edges.push(DEdge { src, dst, rtl });
        }
    };
    for (ai, (ab, a)) in ends.iter().enumerate() {
        for (bi, (bb, b)) in ends.iter().enumerate() {
            if ai == bi || ab == bb || (a.owner == Owner::Page && b.owner == Owner::Page) {
                continue;
            }
            let Ok((pairs, missing)) = pair(a, b) else { continue };
            if !missing.is_empty() || pairs.is_empty() || !pairs.iter().all(|(x, y)| wired(x, y)) {
                continue;
            }
            let fwd = pairs.iter().filter(|(x, _)| a.drives(x) == Some(true)).count();
            let back = pairs.iter().filter(|(_, y)| b.drives(y) == Some(true)).count();
            if fwd == 0 || reversed(a, b, &pairs) {
                continue;
            }
            // Bundles driven both ways: keep the direction that drives more, or the earlier one.
            if a.role().is_none() && (back > fwd || (back == fwd && bi < ai)) {
                continue;
            }
            for u in [a, b] {
                if let Owner::Inst(i, _) = &u.owner {
                    for p in &u.ports {
                        covered.insert((i.clone(), p.port.clone()));
                    }
                }
            }
            add(*ab, *bb, format!("{} {}", a.display, b.display), &mut edges);
        }
    }
    // Port-level edges for connections no whole bundle covers.
    let mut by_port: Vec<(usize, Unit, String)> = Vec::new();
    for (bi, u) in &ends {
        for p in &u.ports {
            if let Ok(single) = match &u.owner {
                Owner::Inst(i, mm) => sc.unit(&Owner::Inst(i.clone(), mm.clone()), &p.port),
                Owner::Page => sc.unit(&Owner::Page, &p.port),
            } {
                if single.single {
                    by_port.push((*bi, single, p.port.clone()));
                }
            }
        }
    }
    let mut port_edges: Vec<(String, String)> = Vec::new();
    for (ab, a, ap) in &by_port {
        let a_open = match &a.owner {
            Owner::Inst(i, _) => !covered.contains(&(i.clone(), ap.clone())),
            Owner::Page => true,
        };
        for (bb, b, bp) in &by_port {
            if ab == bb || (a.owner == Owner::Page && b.owner == Owner::Page) {
                continue;
            }
            let b_open = match &b.owner {
                Owner::Inst(i, _) => !covered.contains(&(i.clone(), bp.clone())),
                Owner::Page => true,
            };
            // A page port pairs with an open instance port; two instances need one open side.
            let both_inst = a.owner != Owner::Page && b.owner != Owner::Page;
            if !(a_open && b_open || both_inst && (a_open || b_open)) {
                continue;
            }
            let (x, y) = (&a.ports[0], &b.ports[0]);
            if wired(x, y) && a.drives(x) == Some(true) && b.drives(y) == Some(false) {
                add(*ab, *bb, format!("{} {}", full(a, ap), full(b, bp)), &mut edges);
                port_edges.extend([a, b].iter().filter_map(|u| match &u.owner {
                    Owner::Inst(i, _) => Some((i.clone(), u.ports[0].port.clone())),
                    Owner::Page => None,
                }));
            }
        }
    }
    covered.extend(port_edges);
    // Connections no edge can draw (through logic in this module) are omitted.
    for inst in &m.instances {
        let skip = child_cr.get(&inst.name).cloned().unwrap_or_default();
        for c in &inst.connections {
            let on_clock = c.sources.iter().all(|s| page_cr.contains(sc.net.root(s)) || page_cr.contains(s));
            if !c.sources.is_empty() && !on_clock && !skip.contains(&c.port) && !covered.contains(&(inst.name.clone(), c.port.clone())) {
                omit.insert(format!("{}.{}", inst.name, c.port));
            }
        }
    }
    let omission = (!omit.is_empty()).then(|| {
        (
            omit.into_iter().collect(),
            format!(
                "Generated by circus draft: clock and reset connections (Circus derives them from the RTL) and connections through logic in {} are not drawn.",
                sc.module
            ),
        )
    });
    Model { blocks, edges, omission }
}

// -------------------------------------------------------------- register

fn comb_kind(m: &Module, target: &str) -> Kind {
    let assigns: Vec<_> = m.assignments_to(target).collect();
    let cond = assigns.len() > 1 || assigns.iter().any(|a| !a.conditions.is_empty() || matches!(a.rhs, Expr::Op { op: Op::Cond, .. }));
    if cond {
        Kind::Mux
    } else if assigns.iter().any(|a| matches!(a.rhs, Expr::Op { op: Op::Add | Op::Sub, .. })) {
        Kind::Add
    } else {
        Kind::Logic
    }
}

fn register_model(ctx: &Ctx, module: &str, m: &Module) -> Model {
    let net = ctx.nets.get(module).expect("checked by the caller");
    let mut ids = Ids(["0", "1"].iter().map(|s| s.to_string()).collect());
    let mut blocks: Vec<DBlock> = Vec::new();
    let mut st = PageState::default();
    let cr: BTreeSet<String> = net.clock_ports.union(&net.reset_ports).cloned().collect();
    let ports: BTreeSet<&str> = m.ports.iter().map(|p| p.name.as_str()).collect();
    let mut taken: BTreeSet<String> = BTreeSet::new();

    let push = |b: DBlock, bound: Bound, blocks: &mut Vec<DBlock>, st: &mut PageState| {
        st.blocks.insert(b.id.clone(), bound);
        blocks.push(b);
    };
    for (name, group) in unit_groups(ctx.ifaces, module, m) {
        let group: Vec<String> = group.into_iter().filter(|p| !cr.contains(p)).collect();
        if group.is_empty() {
            continue;
        }
        taken.extend(group.iter().cloned());
        let b = DBlock {
            id: ids.take(&format!("port_{name}")),
            kind: Kind::Port,
            label: name.clone(),
            rtl: group.clone(),
            module: None,
            side: port_side(m, &group),
        };
        push(b, Bound { signals: group.iter().cloned().collect(), ..Default::default() }, &mut blocks, &mut st);
    }
    for r in &m.registers {
        if !taken.insert(r.signal.clone()) {
            continue;
        }
        let b = DBlock {
            id: ids.take(&r.signal),
            kind: Kind::Reg,
            label: r.signal.clone(),
            rtl: vec![r.signal.clone()],
            module: None,
            side: None,
        };
        push(b, Bound { signals: [r.signal.clone()].into_iter().collect(), ..Default::default() }, &mut blocks, &mut st);
    }
    let mut comb: Vec<&str> = m.assignments.iter().filter(|a| a.kind == AssignKind::Comb).map(|a| a.target.as_str()).collect();
    comb.sort();
    comb.dedup();
    for t in comb {
        if ports.contains(t) || !taken.insert(t.to_string()) {
            continue;
        }
        let b = DBlock { id: ids.take(t), kind: comb_kind(m, t), label: t.to_string(), rtl: vec![t.to_string()], module: None, side: None };
        push(b, Bound { signals: [t.to_string()].into_iter().collect(), ..Default::default() }, &mut blocks, &mut st);
    }
    for inst in &m.instances {
        let (outs, ins) = instance_nets(ctx, m, &inst.name);
        let outs: BTreeSet<String> = outs.into_iter().filter(|s| !taken.contains(s)).collect();
        taken.extend(outs.iter().cloned());
        let b = DBlock {
            id: ids.take(&inst.name),
            kind: Kind::Logic,
            label: format!("{}<br>{}", inst.module, inst.name),
            rtl: vec![inst.name.clone()],
            module: None,
            side: None,
        };
        let bound = Bound { signals: outs, inputs: ins, instances: [inst.name.clone()].into_iter().collect(), port: false };
        push(b, bound, &mut blocks, &mut st);
    }
    st.assign_owners();
    let index: BTreeMap<&str, usize> = blocks.iter().enumerate().map(|(i, b)| (b.id.as_str(), i)).collect();
    let edges = direct_paths(net, &st)
        .into_iter()
        .map(|((a, b), (s, t))| DEdge { src: index[a.as_str()], dst: index[b.as_str()], rtl: format!("{s} {t}") })
        .collect();
    Model { blocks, edges, omission: None }
}

// ------------------------------------------------------------------ write

fn write(model: &Model, module: &str, level: Level, page: &str) -> String {
    let sizes: Vec<(f64, f64)> = model
        .blocks
        .iter()
        .map(|b| {
            let s = shape(b.kind);
            let text = crate::diagram::plain_label(&b.label, true);
            let longest = text.split_whitespace().map(str::len).max().unwrap_or(0) as f64;
            let w = s.w.max(longest * 7.0 + 24.0);
            let w = (w / 10.0).ceil() * 10.0;
            (w, s.h)
        })
        .collect();
    // An edge's source signal is the first name of its rtl.
    let signals: Vec<String> = model.edges.iter().map(|e| e.rtl.split_whitespace().next().unwrap_or_default().to_string()).collect();
    let lay = layout::layout(
        &sizes,
        &model.blocks.iter().map(|b| b.side).collect::<Vec<_>>(),
        &model.edges.iter().map(|e| (e.src, e.dst)).collect::<Vec<_>>(),
        &signals,
    );
    let mut cells = String::new();
    for (i, b) in model.blocks.iter().enumerate() {
        let r = lay.rects[i];
        let module_attr = b.module.as_ref().map(|m| format!(" module=\"{}\"", escape_attr(m))).unwrap_or_default();
        cells.push_str(&format!(
            "        <object label=\"{}\" kind=\"{}\" rtl=\"{}\"{module_attr} id=\"{}\">\n          <mxCell style=\"{}\" vertex=\"1\" parent=\"1\">\n            <mxGeometry x=\"{}\" y=\"{}\" width=\"{}\" height=\"{}\" as=\"geometry\" />\n          </mxCell>\n        </object>\n",
            escape_attr(&b.label),
            b.kind,
            escape_attr(&b.rtl.join(" ")),
            escape_attr(&b.id),
            escape_attr(shape(b.kind).style),
            r.x,
            r.y,
            r.w,
            r.h
        ));
    }
    let mut note_h = 0.0;
    if let Some((rtl, reason)) = &model.omission {
        let s = shape(Kind::Omit);
        let label = format!("Not drawn: {}", rtl.join(", "));
        let note_w = (lay.width - 80.0).clamp(s.w.max(220.0), 640.0).floor();
        note_h = note_height(&label, note_w).max(s.h);
        cells.push_str(&format!(
            "        <object label=\"{}\" kind=\"omit\" rtl=\"{}\" reason=\"{}\" id=\"omit_clocks\">\n          <mxCell style=\"{}\" vertex=\"1\" parent=\"1\">\n            <mxGeometry x=\"{}\" y=\"{}\" width=\"{}\" height=\"{}\" as=\"geometry\" />\n          </mxCell>\n        </object>\n",
            escape_attr(&label),
            escape_attr(&rtl.join(" ")),
            escape_attr(reason),
            escape_attr(s.style),
            40.0,
            lay.height + 20.0,
            note_w,
            note_h
        ));
    }
    let mut eids = Ids(model.blocks.iter().map(|b| b.id.clone()).chain(["0".into(), "1".into(), "omit_clocks".into()]).collect());
    for (i, e) in model.edges.iter().enumerate() {
        let id = eids.take(&format!("e_{}_{}", model.blocks[e.src].id, model.blocks[e.dst].id));
        let pts: String = lay.waypoints[i].iter().map(|p| format!("                <mxPoint x=\"{}\" y=\"{}\" />\n", p[0], p[1])).collect();
        let (s, d) = (lay.rects[e.src], lay.rects[e.dst]);
        let exit_y = fraction(s.y, s.h, s.y + lay.exits[i]);
        let entry_y = fraction(d.y, d.h, d.y + lay.entries[i]);
        let style = format!("{EDGE_STYLE}exitX=1;exitY={exit_y};exitDx=0;exitDy=0;entryX=0;entryY={entry_y};entryDx=0;entryDy=0;");
        cells.push_str(&format!(
            "        <object label=\"\" rtl=\"{}\" id=\"{id}\">\n          <mxCell style=\"{}\" edge=\"1\" parent=\"1\" source=\"{}\" target=\"{}\">\n            <mxGeometry relative=\"1\" as=\"geometry\">\n              <Array as=\"points\">\n{pts}              </Array>\n            </mxGeometry>\n          </mxCell>\n        </object>\n",
            escape_attr(&e.rtl),
            escape_attr(&style),
            escape_attr(&model.blocks[e.src].id),
            escape_attr(&model.blocks[e.dst].id),
        ));
    }
    let height = lay.height + if model.omission.is_some() { note_h + 40.0 } else { 0.0 };
    format!(
        "<mxfile host=\"Circus\" agent=\"circus draft\">\n  <diagram id=\"{id}\" name=\"{name}\">\n    <mxGraphModel grid=\"1\" gridSize=\"10\" guides=\"1\" tooltips=\"1\" connect=\"1\" arrows=\"1\" fold=\"1\" page=\"1\" pageScale=\"1\" pageWidth=\"{w}\" pageHeight=\"{h}\" math=\"0\" shadow=\"0\">\n      <root>\n        <object label=\"\" module=\"{module}\" level=\"{level}\" id=\"0\">\n          <mxCell />\n        </object>\n        <mxCell id=\"1\" parent=\"0\" />\n{cells}      </root>\n    </mxGraphModel>\n  </diagram>\n</mxfile>\n",
        id = escape_attr(&ident(page)),
        name = escape_attr(page),
        w = lay.width.ceil(),
        h = height.ceil(),
        module = escape_attr(module),
        level = level.name(),
    )
}

/// A relative position `f` along a side with `origin + f * size == at`
/// exactly, so the loader puts the pin on the waypoints' line.
fn fraction(origin: f64, size: f64, at: f64) -> f64 {
    let f = (at - origin) / size;
    let step = |v: f64, up: bool| {
        if v == 0.0 {
            return v;
        }
        let bits = v.to_bits();
        f64::from_bits(if up == (v > 0.0) { bits + 1 } else { bits - 1 })
    };
    let (mut up, mut down) = (f, f);
    for _ in 0..8 {
        for c in [up, down] {
            if origin + c * size == at {
                return c;
            }
        }
        up = step(up, true);
        down = step(down, false);
    }
    f
}

/// Height of an omission note holding `label` in a note `w` wide at the
/// viewer's 11.5-unit note font: wrapped lines of about 7 units a character.
fn note_height(label: &str, w: f64) -> f64 {
    let per_line = ((w - 34.0) / 7.0).floor().max(8.0) as usize;
    let mut lines = 0usize;
    let mut len = 0usize;
    for word in label.split_whitespace() {
        let n = word.chars().count();
        if len > 0 && len + 1 + n > per_line {
            lines += 1;
            len = 0;
        }
        len += if len > 0 { 1 + n } else { n };
    }
    if len > 0 {
        lines += 1;
    }
    ((lines.max(1) as f64 * 16.0 + 24.0) / 10.0).ceil() * 10.0
}

#[cfg(test)]
mod tests;
