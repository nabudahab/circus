//! Hand-built implementation graphs and pages for tests.

use crate::diagram::{route, Block, DiagramEdge, Kind, Level, Omission, Page, Term};
use crate::graph::*;
use std::collections::BTreeMap;

pub struct M {
    pub name: String,
    pub m: Module,
}

fn src(line: u32) -> Option<Source> {
    Some(Source { file: "rtl/x.sv".into(), line, end_line: None, column: None, end_column: None })
}

impl M {
    pub fn new(name: &str) -> M {
        M {
            name: name.into(),
            m: Module {
                definition: None,
                source: src(1),
                ports: vec![],
                signals: vec![],
                registers: vec![],
                clocked: vec![],
                assignments: vec![],
                instances: vec![],
            },
        }
    }

    fn port(mut self, name: &str, dir: Direction, width: u32) -> Self {
        self.m.ports.push(Port { name: name.into(), dir, width, signed: false, source: src(2) });
        self
    }
    pub fn input(self, name: &str, width: u32) -> Self {
        self.port(name, Direction::In, width)
    }
    pub fn output(self, name: &str, width: u32) -> Self {
        self.port(name, Direction::Out, width)
    }
    pub fn signal(mut self, name: &str, width: u32) -> Self {
        self.m.signals.push(Signal { name: name.into(), width, signed: false, source: src(3) });
        self
    }

    fn assign(mut self, target: &str, sources: &[&str], kind: AssignKind) -> Self {
        let n = self.m.assignments.len() + 1;
        let mut srcs: Vec<String> = sources.iter().map(|s| s.to_string()).collect();
        srcs.sort();
        srcs.dedup();
        let rhs = if sources.len() == 1 {
            Expr::Sig { sig: sources[0].into(), bits: None }
        } else {
            Expr::Opaque { op: OpaqueTag::Opaque, text: sources.join(" ^ "), sources: srcs.clone() }
        };
        self.m.assignments.push(Assignment {
            id: format!("{}#{n}", self.name),
            target: target.into(),
            bits: None,
            indexed: false,
            kind,
            reset: false,
            sources: srcs,
            conditions: vec![],
            rhs,
            source: src(10 + n as u32),
            text: String::new(),
            process: Some(n as u32),
            arm: None,
        });
        self
    }

    pub fn comb(self, target: &str, sources: &[&str]) -> Self {
        self.assign(target, sources, AssignKind::Comb)
    }

    /// A register on `clock` with an async active-low reset `rst_n`, loading `sources`.
    pub fn reg(mut self, target: &str, sources: &[&str], clock: &str) -> Self {
        if !self.m.signals.iter().any(|s| s.name == target) && !self.m.ports.iter().any(|p| p.name == target) {
            self.m.signals.push(Signal { name: target.into(), width: 8, signed: false, source: src(4) });
        }
        self.m.registers.push(Register {
            signal: target.into(),
            clock: clock.into(),
            edge: Edge::Pos,
            reset: Some(Reset {
                signal: "rst_n".into(),
                active: crate::graph::Level::Low,
                kind: ResetKind::Async,
                value: Some("'0".into()),
            }),
            source: src(5),
        });
        // Real elaborators list the reset in the sources of the load branch's condition.
        let mut all: Vec<&str> = sources.to_vec();
        all.push("rst_n");
        self.assign(target, &all, AssignKind::Seq)
    }

    pub fn inst(mut self, name: &str, module: &str, conns: &[(&str, &[&str])]) -> Self {
        self.m.instances.push(Instance {
            name: name.into(),
            module: module.into(),
            connections: conns
                .iter()
                .map(|(p, s)| Connection {
                    port: p.to_string(),
                    expr: s.first().map(|x| Expr::Sig { sig: x.to_string(), bits: None }),
                    sources: s.iter().map(|x| x.to_string()).collect(),
                    source: None,
                })
                .collect(),
            source: src(6),
        });
        self
    }
}

pub fn graph(top: &str, mods: Vec<M>) -> ImplGraph {
    ImplGraph { schema: SCHEMA.into(), top: top.into(), files: BTreeMap::new(), modules: mods.into_iter().map(|m| (m.name, m.m)).collect() }
}

pub fn block(id: &str, kind: Kind, rtl: &str, x: f64, y: f64) -> Block {
    let (w, h) = if kind == Kind::Bar { (20.0, 400.0) } else { (40.0, 40.0) };
    let y = if kind == Kind::Bar { 0.0 } else { y };
    Block {
        id: id.into(),
        kind,
        label: id.to_uppercase(),
        rtl: crate::diagram::split_names(rtl),
        module: None,
        x,
        y,
        w,
        h,
        parent: None,
        style: BTreeMap::new(),
        outline: Vec::new(),
    }
}

pub fn module_block(id: &str, inst: &str, module: &str, x: f64, y: f64) -> Block {
    let mut b = block(id, Kind::Module, inst, x, y);
    b.module = Some(module.into());
    b
}

pub fn omission(id: &str, rtl: &str) -> Omission {
    Omission {
        id: id.into(),
        rtl: crate::diagram::split_names(rtl),
        reason: "test".into(),
        label: String::new(),
        x: 0.0,
        y: 500.0,
        w: 10.0,
        h: 10.0,
        style: BTreeMap::new(),
    }
}

/// A page whose edges are routed straight between their blocks' borders.
pub fn page(module: &str, level: Level, blocks: Vec<Block>, edges: &[(&str, &str, &str, &str)], omissions: Vec<Omission>) -> Page {
    let edges = edges
        .iter()
        .map(|(id, s, t, rtl)| {
            let r = |id: &str| blocks.iter().find(|b| b.id == id).unwrap_or_else(|| panic!("no block {id}")).rect();
            DiagramEdge {
                id: id.to_string(),
                source: s.to_string(),
                target: t.to_string(),
                rtl: crate::diagram::split_names(rtl),
                points: route(&BTreeMap::new(), Term::Shape(r(s)), Term::Shape(r(t)), &[]),
                label: String::new(),
                style: BTreeMap::new(),
                labels: Vec::new(),
            }
        })
        .collect();
    Page {
        file: format!("diagrams/{module}.drawio"),
        page: format!("{module}-{}", level.name()),
        page_id: "p".into(),
        module: module.into(),
        level,
        width: 1000.0,
        height: 600.0,
        blocks,
        edges,
        omissions,
        decorations: vec![],
    }
}
