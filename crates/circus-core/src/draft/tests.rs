use super::*;
use crate::check::tests::{core_graph, soc_graph};
use crate::check::{check, Report};
use crate::diagram::{load, Page};

fn load_draft(text: &str) -> Page {
    let mut pages = load("diagrams/draft.drawio", text).unwrap_or_else(|e| panic!("{e:?}\n{text}"));
    assert_eq!(pages.len(), 1);
    pages.remove(0)
}

fn assert_routes(p: &Page) {
    for e in &p.edges {
        let (s, d) = (p.block(&e.source).unwrap().rect(), p.block(&e.target).unwrap().rect());
        let first = e.points[0];
        let last = *e.points.last().unwrap();
        assert!(first[0] == s.x + s.w && first[1] > s.y && first[1] < s.y + s.h, "{} leaves its source's right side: {first:?}", e.id);
        assert!(last[0] == d.x && last[1] > d.y && last[1] < d.y + d.h, "{} enters its target's left side: {last:?}", e.id);
        for w in e.points.windows(2) {
            assert!(w[0][0] == w[1][0] || w[0][1] == w[1][1], "{} is orthogonal: {:?}", e.id, e.points);
        }
    }
    assert_no_shared_lines(p);
}

/// Edges whose source signals differ never share a stretch of line.
fn assert_no_shared_lines(p: &Page) {
    let span = |a: f64, b: f64| (a.min(b), a.max(b));
    let shared = |a: [[f64; 2]; 2], b: [[f64; 2]; 2]| {
        let (i, j) = if a[0][1] == a[1][1] && b[0][1] == b[1][1] && a[0][1] == b[0][1] {
            (span(a[0][0], a[1][0]), span(b[0][0], b[1][0]))
        } else if a[0][0] == a[1][0] && b[0][0] == b[1][0] && a[0][0] == b[0][0] {
            (span(a[0][1], a[1][1]), span(b[0][1], b[1][1]))
        } else {
            return false;
        };
        i.1.min(j.1) > i.0.max(j.0)
    };
    for (n, e) in p.edges.iter().enumerate() {
        for f in &p.edges[n + 1..] {
            if e.rtl[0] == f.rtl[0] {
                continue;
            }
            for a in e.points.windows(2) {
                for b in f.points.windows(2) {
                    assert!(!shared([a[0], a[1]], [b[0], b[1]]), "{} and {} share a line: {:?} {:?}", e.id, f.id, e.points, f.points);
                }
            }
        }
    }
}

fn clean(r: &Report) {
    assert!(r.findings.is_empty(), "{}", r.to_text());
}

#[test]
fn system_draft_checks_clean() {
    let g = soc_graph("");
    let text = draft(&g, "soc", Level::System, &InterfaceSet::default(), "soc").unwrap();
    let p = load_draft(&text);
    assert_eq!((p.page.as_str(), p.module.as_str(), p.level), ("soc", "soc", Level::System));
    let insts: Vec<&str> = p.blocks.iter().filter(|b| b.kind == Kind::Module).map(|b| b.rtl[0].as_str()).collect();
    assert_eq!(insts, ["u_core", "u_mem", "u_sync"]);
    let mut rtl: Vec<String> = p.edges.iter().map(|e| e.rtl.join(" ")).collect();
    rtl.sort();
    assert_eq!(rtl, ["btn u_sync.d", "u_core.dmem u_mem.s", "u_mem.led led", "u_sync.q u_core.btn"]);
    assert_eq!(p.omissions[0].rtl, ["clk", "rst_n"]);
    assert_routes(&p);
    clean(&check(&[p], &g, &InterfaceSet::default()));
}

/// An input wired straight to an output is an edge between their ports.
#[test]
fn a_direct_port_wire_is_drawn() {
    let mut g = soc_graph("");
    let soc = g.modules.get_mut("soc").unwrap();
    let port = |name: &str, dir| crate::graph::Port { name: name.into(), dir, width: 4, signed: false, source: None };
    soc.ports.extend([port("a", crate::graph::Direction::In), port("y", crate::graph::Direction::Out)]);
    soc.assignments.push(crate::graph::Assignment {
        id: "soc#1".into(),
        target: "y".into(),
        bits: None,
        indexed: false,
        kind: AssignKind::Comb,
        reset: false,
        sources: vec!["a".into()],
        conditions: vec![],
        rhs: crate::graph::Expr::Sig { sig: "a".into(), bits: None },
        source: None,
        text: String::new(),
        process: None,
        arm: None,
    });
    let p = load_draft(&draft(&g, "soc", Level::System, &InterfaceSet::default(), "soc").unwrap());
    assert!(p.edges.iter().any(|e| e.rtl == ["a", "y"]), "{:?}", p.edges.iter().map(|e| &e.rtl).collect::<Vec<_>>());
    clean(&check(&[p], &g, &InterfaceSet::default()));
}

#[test]
fn register_draft_checks_clean() {
    let g = core_graph("");
    let text = draft(&g, "core", Level::Register, &InterfaceSet::default(), "core-register").unwrap();
    let p = load_draft(&text);
    let kinds: Vec<(String, Kind)> = p.blocks.iter().map(|b| (b.rtl.join(" "), b.kind)).collect();
    assert!(kinds.contains(&("pc_q".into(), Kind::Reg)), "{kinds:?}");
    assert!(kinds.contains(&("imem_rdata imem_addr".into(), Kind::Port)), "{kinds:?}");
    assert!(!kinds.iter().any(|(r, _)| r == "clk" || r == "rst_n"), "{kinds:?}");
    assert!(p.edges.iter().any(|e| e.rtl == ["pc_next", "pc_q"]));
    assert_routes(&p);
    // Input ports sit left of everything they feed.
    let jump = p.blocks.iter().find(|b| b.rtl == ["jump"]).unwrap();
    assert!(p.blocks.iter().filter(|b| b.kind != Kind::Port).all(|b| b.x > jump.x));
    clean(&check(&[p], &g, &InterfaceSet::default()));
}

#[test]
fn draft_is_deterministic() {
    let g = core_graph("dbg");
    let a = draft(&g, "core", Level::Register, &InterfaceSet::default(), "x").unwrap();
    let b = draft(&g, "core", Level::Register, &InterfaceSet::default(), "x").unwrap();
    assert_eq!(a, b);
}

#[test]
fn unknown_module_names_the_modules() {
    let e = draft(&soc_graph(""), "cpu", Level::System, &InterfaceSet::default(), "x").unwrap_err();
    assert_eq!(e, "module cpu is not in the elaboration; modules: core, mem, soc, sync2");
}

#[test]
fn connections_through_logic_are_omitted() {
    // The core's btn input is driven by logic in the parent, not by another port.
    let mut g = soc_graph("");
    let soc = g.modules.get_mut("soc").unwrap();
    soc.assignments.push(crate::graph::Assignment {
        id: "soc#1".into(),
        target: "btn_s".into(),
        bits: None,
        indexed: false,
        kind: AssignKind::Comb,
        reset: false,
        sources: vec!["btn".into(), "led".into()],
        conditions: vec![],
        rhs: Expr::Opaque { op: crate::graph::OpaqueTag::Opaque, text: "btn & led[0]".into(), sources: vec!["btn".into(), "led".into()] },
        source: None,
        text: String::new(),
        process: None,
        arm: None,
    });
    for i in &mut soc.instances {
        if i.name == "u_sync" {
            i.connections.retain(|c| c.port != "q");
        }
    }
    let text = draft(&g, "soc", Level::System, &InterfaceSet::default(), "soc").unwrap();
    let p = load_draft(&text);
    assert!(p.omissions[0].rtl.contains(&"u_core.btn".to_string()), "{:?}", p.omissions);
    clean(&check(&[p], &g, &InterfaceSet::default()));
}

#[test]
fn omission_note_holds_its_text() {
    assert_eq!(note_height("Not drawn: clk, rst_n", 220.0), 40.0);
    // 24 names of 22 characters, one a line at 220 units.
    let names: Vec<String> = (10..34).map(|i| format!("u_block{i}.clock_input")).collect();
    let long = note_height(&format!("Not drawn: {}", names.join(", ")), 220.0);
    assert!(long >= 24.0 * 16.0, "{long}");
}

#[test]
fn pin_fractions_are_exact() {
    for (origin, size) in [(130.0, 120.0), (37.0, 60.0), (1210.0, 340.0)] {
        for k in 1..12 {
            let at = origin + 5.0 * k as f64;
            if at < origin + size {
                assert_eq!(origin + fraction(origin, size, at) * size, at, "{origin} {size} {at}");
            }
        }
    }
}

#[test]
fn draft_edges_enter_through_their_own_pins() {
    // The soc draft's edges each leave and enter through their own pin.
    let g = soc_graph("");
    let p = load_draft(&draft(&g, "soc", Level::System, &InterfaceSet::default(), "soc").unwrap());
    let ends: BTreeSet<(String, i64)> = p.edges.iter().map(|e| (e.target.clone(), e.points.last().unwrap()[1] as i64)).collect();
    assert_eq!(ends.len(), p.edges.len());
    assert_routes(&p);
}
