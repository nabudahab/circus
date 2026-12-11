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
        assert_eq!(first, [s.x + s.w, s.y + s.h / 2.0], "{} leaves its source's right side", e.id);
        assert_eq!(last, [d.x, d.y + d.h / 2.0], "{} enters its target's left side", e.id);
        for w in e.points.windows(2) {
            assert!(w[0][0] == w[1][0] || w[0][1] == w[1][1], "{} is orthogonal: {:?}", e.id, e.points);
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
