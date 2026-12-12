//! Each rule has a passing case and a case that reintroduces its mistake.

use super::fixture::*;
use super::*;
use crate::diagram::{Block, Kind, Level, Omission};
use crate::graph::{Connection, Direction, Expr, Port};

fn run(pages: &[Page], graph: &ImplGraph) -> Report {
    check(pages, graph, &InterfaceSet::default())
}

fn rules(r: &Report) -> Vec<(String, Rule)> {
    r.findings.iter().map(|f| (f.element.clone(), f.rule)).collect()
}

fn has(r: &Report, element: &str, rule: Rule, text: &str) -> bool {
    r.findings.iter().any(|f| f.element == element && f.rule == rule && f.message.contains(text))
}

fn show(r: &Report) -> String {
    r.to_text()
}

// ---------------------------------------------------------------- register

/// A small fetch/decode/execute datapath.
fn core(variant: &str) -> M {
    let mut m = M::new("core")
        .input("clk", 1)
        .input("clk2", 1)
        .input("rst_n", 1)
        .input("jump", 1)
        .input("imm", 8)
        .input("imem_rdata", 16)
        .output("imem_addr", 8)
        .output("out_y", 8)
        .signal("pc_plus1", 8)
        .signal("pc_next", 8)
        .signal("dec", 8)
        .reg("pc_q", &["pc_next"], "clk")
        .comb("pc_plus1", &["pc_q"])
        .comb("pc_next", &["pc_plus1", "jump", "imm"])
        .reg("ifid_instr", &["imem_rdata"], "clk")
        .comb("dec", &["ifid_instr"])
        .reg("idex_a", &["dec"], if variant == "clk2" { "clk2" } else { "clk" })
        .comb("out_y", &["idex_a"]);
    if variant == "extra_reg" {
        m = m.reg("pc_q2", &["pc_q"], "clk").comb("imem_addr", &["pc_q2"]);
    } else {
        m = m.comb("imem_addr", &["pc_q"]);
    }
    if variant == "dbg" {
        m = m.reg("dbg_q", &["dec"], "clk");
    }
    m
}

pub(crate) fn core_graph(variant: &str) -> ImplGraph {
    graph("core", vec![core(variant)])
}

const CORE_EDGES: [(&str, &str, &str, &str); 9] = [
    ("e_next_pc", "next", "pc", "pc_next pc_q"),
    ("e_pc_inc", "pc", "inc", "pc_q pc_plus1"),
    ("e_inc_next", "inc", "next", "pc_plus1 pc_next"),
    ("e_pc_imem", "pc", "imem", "pc_q imem_addr"),
    ("e_imem_ifid", "imem", "ifid", "imem_rdata ifid_instr"),
    ("e_ifid_dec", "ifid", "dec", "ifid_instr dec"),
    ("e_dec_idex", "dec", "idex", "dec idex_a"),
    ("e_idex_out", "idex", "out", "idex_a out_y"),
    ("e_jmp_next", "jmp", "next", "jump pc_next"),
];

fn core_blocks() -> Vec<Block> {
    vec![
        block("jmp", Kind::Port, "jump imm", 0.0, 100.0),
        block("next", Kind::Mux, "pc_next", 100.0, 100.0),
        block("pc", Kind::Reg, "pc_q", 200.0, 100.0),
        block("inc", Kind::Add, "pc_plus1", 300.0, 200.0),
        block("imem", Kind::Port, "imem_addr imem_rdata", 400.0, 100.0),
        block("ifid", Kind::Bar, "ifid_instr", 500.0, 0.0),
        block("dec", Kind::Logic, "dec", 600.0, 100.0),
        block("idex", Kind::Bar, "idex_a", 700.0, 0.0),
        block("out", Kind::Port, "out_y", 800.0, 100.0),
    ]
}

fn core_page(blocks: Vec<Block>, edges: &[(&str, &str, &str, &str)], omissions: Vec<Omission>) -> Page {
    page("core", Level::Register, blocks, edges, omissions)
}

#[test]
fn register_page_clean() {
    let r = run(&[core_page(core_blocks(), &CORE_EDGES, vec![])], &core_graph(""));
    assert!(r.findings.is_empty(), "{}", show(&r));
    let b = &r.bindings["diagrams/core.drawio#core-register"];
    assert_eq!(b.blocks["pc"].signals, ["pc_q"]);
    assert_eq!(b.blocks["imem"].ports, ["imem_addr", "imem_rdata"]);
    assert_eq!(b.edges["e_pc_imem"], EdgeBinding { from: "pc_q".into(), to: "imem_addr".into(), pairs: vec![], derived: false });
    // An edge from an input of the design top has no launch clock to compare:
    // not checked, never as passed.
    let of = |r: &Report, id: &str| {
        let nc = r.not_checked.iter().filter(|n| n.element == id).map(|n| n.reason.clone());
        let na = r.not_applicable.iter().filter(|n| n.elements.iter().any(|e| e == id)).map(|n| n.reason.clone());
        (nc.collect::<Vec<_>>().join("; "), na.collect::<Vec<_>>().join("; "))
    };
    let (nc, na) = of(&r, "e_jmp_next");
    assert!(nc.contains("jump is an input of the design top, so its launch clock is unknown; it is captured on clk"), "{}", show(&r));
    assert!(na.is_empty(), "{}", show(&r));
    // The same port below the top does not apply: the parent's page compares it.
    let mut g = core_graph("");
    let soc = graph(
        "soc",
        vec![M::new("soc").input("clk", 1).input("jump", 1).inst("u_core", "core", &[("clk", &["clk"]), ("jump", &["jump"])])],
    );
    g.modules.extend(soc.modules);
    g.top = "soc".into();
    let r = run(&[core_page(core_blocks(), &CORE_EDGES, vec![])], &g);
    let (nc, na) = of(&r, "e_jmp_next");
    assert!(nc.is_empty() && na.contains("compared on the parent's page"), "{}", show(&r));
    assert!(!r.not_checked.iter().any(|n| n.rule == Rule::Stage));
}

#[test]
fn register_unbound_name() {
    let mut blocks = core_blocks();
    blocks[2].rtl = vec!["pc_d".into()];
    let r = run(&[core_page(blocks, &CORE_EDGES, vec![])], &core_graph(""));
    assert!(has(&r, "pc", Rule::Unbound, "no signal, register or instance named pc_d; similar: pc_q"), "{}", show(&r));
    // The register it should have bound is now undrawn.
    assert!(has(&r, "", Rule::Undrawn, "register pc_q"), "{}", show(&r));
}

#[test]
fn register_unbound_edge_endpoint() {
    let mut edges = CORE_EDGES;
    edges[3] = ("e_pc_imem", "pc", "imem", "pc_plus1 imem_addr");
    let r = run(&[core_page(core_blocks(), &edges, vec![])], &core_graph(""));
    assert!(has(&r, "e_pc_imem", Rule::Unbound, "pc_plus1 is not bound by the source block"), "{}", show(&r));
}

#[test]
fn register_unconnected_after_extra_register() {
    // An extra register between pc_q and imem_addr: the drawn edge no longer holds.
    let r = run(&[core_page(core_blocks(), &CORE_EDGES, vec![])], &core_graph("extra_reg"));
    assert!(has(&r, "e_pc_imem", Rule::Unconnected, "pc_q does not reach imem_addr within one clock cycle"), "{}", show(&r));
    assert!(has(&r, "", Rule::Undrawn, "register pc_q2"), "{}", show(&r));
    assert_eq!(r.findings.len(), 2, "{}", show(&r));
    // Stage and crossing compare a path that does not exist: not run, and
    // the reason points at the unconnected finding.
    for rule in [Rule::Stage, Rule::Crossing] {
        let n = r.not_checked.iter().find(|n| n.element == "e_pc_imem" && n.rule == rule);
        assert!(n.is_some_and(|n| n.reason.contains("see the unconnected finding")), "{rule:?}: {:?}", r.not_checked);
    }
}

#[test]
fn register_derived_edge() {
    let mut edges = CORE_EDGES;
    edges[2] = ("e_inc_next", "inc", "next", "");
    let r = run(&[core_page(core_blocks(), &edges, vec![])], &core_graph(""));
    assert!(r.findings.is_empty(), "{}", show(&r));
    let e = &r.bindings["diagrams/core.drawio#core-register"].edges["e_inc_next"];
    assert_eq!((e.from.as_str(), e.to.as_str(), e.derived), ("pc_plus1", "pc_next", true));
    // Two signals on the port block reach pc_next: ambiguous, so unbound with the candidates.
    edges[8] = ("e_jmp_next", "jmp", "next", "");
    let r = run(&[core_page(core_blocks(), &edges, vec![])], &core_graph(""));
    assert!(has(&r, "e_jmp_next", Rule::Unbound, "imm pc_next; jump pc_next"), "{}", show(&r));
}

#[test]
fn register_undrawn_path() {
    let edges: Vec<_> = CORE_EDGES.iter().copied().filter(|e| e.0 != "e_inc_next").collect();
    let r = run(&[core_page(core_blocks(), &edges, vec![])], &core_graph(""));
    assert_eq!(rules(&r), [("inc".to_string(), Rule::Undrawn)], "{}", show(&r));
    assert!(has(&r, "inc", Rule::Undrawn, "pc_plus1 reaches pc_next within one cycle"));
}

#[test]
fn register_undrawn_register_and_omission() {
    let r = run(&[core_page(core_blocks(), &CORE_EDGES, vec![])], &core_graph("dbg"));
    assert_eq!(rules(&r), [(String::new(), Rule::Undrawn)], "{}", show(&r));
    let r = run(&[core_page(core_blocks(), &CORE_EDGES, vec![omission("n1", "dbg_*")])], &core_graph("dbg"));
    assert!(r.findings.is_empty(), "{}", show(&r));
    assert_eq!(r.bindings["diagrams/core.drawio#core-register"].omissions["n1"], ["dbg_q"]);
    // An omission naming nothing is itself reported.
    let r = run(&[core_page(core_blocks(), &CORE_EDGES, vec![omission("n1", "dbq_q")])], &core_graph(""));
    assert!(has(&r, "n1", Rule::Unbound, "dbq_q"), "{}", show(&r));
}

#[test]
fn register_coverage_spans_pages() {
    // dbg_q drawn on a second page of the same module: covered.
    let p1 = core_page(core_blocks(), &CORE_EDGES, vec![]);
    let mut p2 = core_page(vec![block("dbg", Kind::Reg, "dbg_q", 0.0, 0.0)], &[], vec![]);
    p2.page = "debug".into();
    let r = run(&[p1.clone(), p2.clone()], &core_graph("dbg"));
    assert!(r.findings.is_empty(), "{}", show(&r));
    // Selecting one page gives that page's findings from the full run.
    let mut sub = run(&[p1.clone(), p2], &core_graph("dbg"));
    sub.retain_pages(&[p1.key()]);
    assert_eq!(sub.bindings.len(), 1);
}

#[test]
fn register_undrawn_instance() {
    // u passes a to y; the page draws the two ports only.
    let child = M::new("child").input("i", 1).output("o", 1).comb("o", &["i"]);
    let top = M::new("top").input("a", 1).output("y", 1).inst("u", "child", &[("i", &["a"]), ("o", &["y"])]);
    let g = graph("top", vec![child, top]);
    let run_with = |extra: Vec<Block>, om: Vec<Omission>| {
        let mut blocks = vec![block("a", Kind::Port, "a", 0.0, 100.0), block("y", Kind::Port, "y", 400.0, 100.0)];
        blocks.extend(extra);
        run(&[page("top", Level::Register, blocks, &[("e", "a", "y", "a y")], om)], &g)
    };
    let r = run_with(vec![], vec![]);
    assert!(
        has(&r, "", Rule::Undrawn, "instance u (module child) is neither drawn nor omitted on any register page of top"),
        "{}",
        show(&r)
    );
    let undrawn = |r: &Report| r.findings.iter().any(|f| f.message.contains("instance u"));
    assert!(!undrawn(&run_with(vec![], vec![omission("n", "u")])));
    assert!(!undrawn(&run_with(vec![block("u", Kind::Logic, "u", 200.0, 100.0)], vec![])));
    // A block for the value it drives stands for it too.
    assert!(!undrawn(&run_with(vec![block("u", Kind::Logic, "y", 200.0, 100.0)], vec![])));
}

#[test]
fn register_paths_between_pages_are_not_checked() {
    let g = graph("top", vec![M::new("top").input("a", 1).output("y", 1).comb("y", &["a"])]);
    let sheet = |name: &str, names: &[&str], edges: &[(&str, &str, &str, &str)]| {
        let blocks = names.iter().enumerate().map(|(i, n)| block(n, Kind::Port, n, 200.0 * i as f64, 100.0)).collect();
        let mut p = page("top", Level::Register, blocks, edges, vec![]);
        p.page = name.into();
        p
    };
    let undrawn = |r: &Report| -> Vec<String> {
        assert!(r.findings.is_empty(), "{}", show(r));
        r.not_checked.iter().filter(|n| n.rule == Rule::Undrawn).map(|n| n.reason.clone()).collect()
    };
    let apart = run(&[sheet("one", &["a"], &[]), sheet("two", &["y"], &[])], &g);
    assert_eq!(undrawn(&apart), ["1 path runs between signals that no single page of top draws, so no edge can show it: a to y"]);
    // One page draws both ends, and the edge.
    let both = run(&[sheet("one", &["a", "y"], &[("e", "a", "y", "a y")]), sheet("two", &["y"], &[])], &g);
    assert!(undrawn(&both).is_empty(), "{}", show(&both));
}

#[test]
fn register_stage_comb_through_bar() {
    // Moving the memory port past IF/ID: pc_q -> imem_addr now crosses the bar, but is combinational.
    let mut blocks = core_blocks();
    blocks[4].x = 540.0;
    blocks[4].y = 300.0;
    let r = run(&[core_page(blocks, &CORE_EDGES, vec![])], &core_graph(""));
    assert!(has(&r, "e_pc_imem", Rule::Stage, "drawn through pipeline bar \"IFID\" (ifid)"), "{}", show(&r));
}

#[test]
fn register_stage_register_not_drawn() {
    // ID/EX drawn as logic: the RTL registers idex_a but the edge crosses no bar.
    let mut blocks = core_blocks();
    blocks[7] = block("idex", Kind::Logic, "idex_a", 700.0, 100.0);
    let r = run(&[core_page(blocks, &CORE_EDGES, vec![])], &core_graph(""));
    assert!(has(&r, "e_dec_idex", Rule::Stage, "the RTL registers idex_a from dec"), "{}", show(&r));
}

#[test]
fn register_stage_skips_an_edge_crossing_a_bar_backwards() {
    // ID/EX drawn as logic left of IF/ID: dec -> idex runs right to left across IF/ID.
    let mut blocks = core_blocks();
    blocks[7] = block("idex", Kind::Logic, "idex_a", 400.0, 300.0);
    let r = run(&[core_page(blocks, &CORE_EDGES, vec![])], &core_graph(""));
    assert!(!r.findings.iter().any(|f| f.element == "e_dec_idex" && f.rule == Rule::Stage), "{}", show(&r));
}

#[test]
fn register_stage_not_checked_without_bars() {
    let blocks: Vec<Block> = core_blocks()
        .into_iter()
        .map(|mut b| {
            if b.kind == Kind::Bar {
                b.kind = Kind::Reg;
            }
            b
        })
        .collect();
    let r = run(&[core_page(blocks, &CORE_EDGES, vec![])], &core_graph(""));
    assert!(r.findings.is_empty(), "{}", show(&r));
    assert!(r.not_checked.iter().any(|n| n.rule == Rule::Stage && n.element.is_empty() && n.reason.contains("no blocks of kind bar")));
}

#[test]
fn register_crossing() {
    let r = run(&[core_page(core_blocks(), &CORE_EDGES, vec![])], &core_graph("clk2"));
    assert!(has(&r, "e_dec_idex", Rule::Crossing, "dec (clock clk) reaches idex_a (clock clk2)"), "{}", show(&r));
    // The same edge into a block of kind sync is allowed.
    let mut blocks = core_blocks();
    blocks[7].kind = Kind::Sync;
    let r = run(&[core_page(blocks, &CORE_EDGES, vec![])], &core_graph("clk2"));
    assert!(!r.findings.iter().any(|f| f.rule == Rule::Crossing), "{}", show(&r));
}

#[test]
fn unknown_page_module() {
    let mut p = core_page(core_blocks(), &CORE_EDGES, vec![]);
    p.module = "cor".into();
    let r = run(&[p], &core_graph(""));
    assert!(has(&r, "", Rule::Unbound, "page module cor is not in this elaboration; similar modules: core"), "{}", show(&r));
}

/// `cpu` loads `y` through a register inside the child `preg`; with
/// `twice`, the child has two registers in series.
fn registered_child_graph(twice: bool) -> ImplGraph {
    // `v` is the stage's valid flag, cleared by reset only; the bar binds it.
    let mut preg = M::new("preg").input("clk", 1).input("rst_n", 1).input("d", 8).output("q", 8).output("v", 1).reg("v", &[], "clk");
    preg = if twice { preg.reg("m", &["d"], "clk").reg("q", &["m"], "clk") } else { preg.reg("q", &["d"], "clk") };
    let cpu = M::new("cpu")
        .input("clk", 1)
        .input("rst_n", 1)
        .input("a", 8)
        .output("z", 8)
        .signal("x", 8)
        .signal("y", 8)
        .signal("vq", 1)
        .comb("x", &["a"])
        .inst("u_pr", "preg", &[("clk", &["clk"]), ("rst_n", &["rst_n"]), ("d", &["x"]), ("q", &["y"]), ("v", &["vq"])])
        .comb("z", &["y"]);
    graph("cpu", vec![preg, cpu])
}

/// `x` feeds the child `u_pr`, whose output `y` the `pr` block binds. The
/// bar sits at x = 310; `pr_x` places the block; `second_bar` adds a bar at
/// x = 360.
fn registered_child_page(pr_x: f64, second_bar: bool) -> Page {
    let mut blocks = vec![
        block("a", Kind::Port, "a", 0.0, 100.0),
        block("x", Kind::Logic, "x", 150.0, 100.0),
        block("bar", Kind::Bar, "vq", 310.0, 0.0),
        block("pr", Kind::Alu, "y", pr_x, 100.0),
        block("z", Kind::Port, "z", 500.0, 100.0),
    ];
    if second_bar {
        blocks.push(block("bar2", Kind::Bar, "vq", 360.0, 0.0));
    }
    page(
        "cpu",
        Level::Register,
        blocks,
        &[("e_ax", "a", "x", "a x"), ("e_xy", "x", "pr", "x y"), ("e_yz", "pr", "z", "y z")],
        vec![omission("n_clk", "clk rst_n")],
    )
}

#[test]
fn register_edge_through_a_register_in_a_child() {
    // The edge ends at the child's registered output, after the bar.
    let r = run(&[registered_child_page(400.0, false)], &registered_child_graph(false));
    assert!(r.findings.is_empty(), "{}", show(&r));
    // Two registers inside the child: one cycle does not reach y.
    let r = run(&[registered_child_page(400.0, false)], &registered_child_graph(true));
    assert!(has(&r, "e_xy", Rule::Unconnected, "x does not reach y within one clock cycle"), "{}", show(&r));
}

#[test]
fn register_stage_block_holds_its_register() {
    let stage = |r: &Report, e: &str| r.findings.iter().any(|f| f.element == e && f.rule == Rule::Stage);
    // The register lies inside u_pr, which drives the block's signal: the
    // block holds the boundary, so the edge into it may cross no bar ...
    let r = run(&[registered_child_page(220.0, false)], &registered_child_graph(false));
    assert!(!stage(&r, "e_xy"), "{}", show(&r));
    // ... but then the bar after it is on a combinational path (y to z).
    assert!(has(&r, "e_yz", Rule::Stage, "drawn through pipeline bar \"BAR\" (bar), but y reaches z combinationally"), "{}", show(&r));
    // The edge may also cross one bar, which marks where the register sits.
    let r = run(&[registered_child_page(400.0, false)], &registered_child_graph(false));
    assert!(r.findings.is_empty(), "{}", show(&r));
    // Two bars are two boundaries for one register.
    let r = run(&[registered_child_page(400.0, true)], &registered_child_graph(false));
    assert!(has(&r, "e_xy", Rule::Stage, "across 2 register boundaries"), "{}", show(&r));
    // Where the block is drawn means nothing: on the bar, no edge crosses it.
    let r = run(&[registered_child_page(300.0, false)], &registered_child_graph(false));
    assert!(!r.findings.iter().any(|f| f.rule == Rule::Stage), "{}", show(&r));
}

// ------------------------------------------------------------------ system

pub(crate) fn soc_graph(variant: &str) -> ImplGraph {
    let sync2 = M::new("sync2").input("clk", 1).input("rst_n", 1).input("d", 1).output("q", 1).reg("meta", &["d"], "clk").reg(
        "q",
        &["meta"],
        "clk",
    );
    let core = M::new("core")
        .input("clk", 1)
        .input("rst_n", 1)
        .input("btn", 1)
        .output("dmem_valid", 1)
        .input("dmem_ready", 1)
        .output("dmem_addr", 16)
        .input("dmem_rdata", 16)
        .reg("r", &["btn", "dmem_ready", "dmem_rdata"], "clk")
        .comb("dmem_valid", &["r"])
        .comb("dmem_addr", &["r"]);
    let mem = M::new("mem")
        .input("clk", 1)
        .input("s_valid", 1)
        .port_out_or_in("s_ready", variant == "ready_in")
        .input("s_addr", if variant == "narrow" { 8 } else { 16 })
        .output("s_rdata", 16)
        .output("led", 16)
        .reg("q", &["s_valid", "s_addr"], "clk")
        .comb("s_rdata", &["q"])
        .comb("led", &["q"]);
    let mem_clk: &[&str] = if variant == "clk2" { &["clk2"] } else { &["clk"] };
    let s_valid: &[&str] = if variant == "swap" { &["btn_s"] } else { &["d_valid"] };
    let mut soc = M::new("soc")
        .input("clk", 1)
        .input("clk2", 1)
        .input("rst_n", 1)
        .input("btn", 1)
        .output("led", 16)
        .inst("u_sync", "sync2", &[("clk", &["clk"]), ("rst_n", &["rst_n"]), ("d", &["btn"]), ("q", &["btn_s"])])
        .inst(
            "u_core",
            "core",
            &[
                ("clk", &["clk"]),
                ("rst_n", &["rst_n"]),
                ("btn", &["btn_s"]),
                ("dmem_valid", &["d_valid"]),
                ("dmem_ready", &["d_ready"]),
                ("dmem_addr", &["d_addr"]),
                ("dmem_rdata", &["d_rdata"]),
            ],
        )
        .inst(
            "u_mem",
            "mem",
            &[
                ("clk", mem_clk),
                ("s_valid", s_valid),
                ("s_ready", &["d_ready"]),
                ("s_addr", &["d_addr"]),
                ("s_rdata", &["d_rdata"]),
                ("led", &["led"]),
            ],
        );
    if variant == "extra" {
        soc = soc.inst("u_extra", "sync2", &[("clk", &["clk"])]);
    }
    graph("soc", vec![sync2, core, mem, soc])
}

impl M {
    fn port_out_or_in(self, name: &str, input: bool) -> Self {
        if input {
            self.input(name, 1)
        } else {
            self.output(name, 1)
        }
    }
}

const SOC_EDGES: [(&str, &str, &str, &str); 4] = [
    ("e_btn", "btn", "sync", "btn u_sync.d"),
    ("e_sync", "sync", "core", "u_sync.q u_core.btn"),
    ("e_dmem", "core", "mem", "u_core.dmem u_mem.s"),
    ("e_led", "mem", "led", "u_mem.led led"),
];

fn soc_blocks() -> Vec<Block> {
    let mut sync = module_block("sync", "u_sync", "sync2", 100.0, 100.0);
    sync.kind = Kind::Sync;
    vec![
        block("btn", Kind::Port, "btn", 0.0, 100.0),
        sync,
        module_block("core", "u_core", "core", 200.0, 100.0),
        module_block("mem", "u_mem", "mem", 300.0, 100.0),
        block("led", Kind::Port, "led", 400.0, 100.0),
    ]
}

fn soc_page(blocks: Vec<Block>, edges: &[(&str, &str, &str, &str)], omissions: Vec<Omission>) -> Page {
    page("soc", Level::System, blocks, edges, omissions)
}

fn clocks() -> Vec<Omission> {
    vec![omission("n_clk", "clk rst_n")]
}

#[test]
fn system_page_clean() {
    let r = run(&[soc_page(soc_blocks(), &SOC_EDGES, clocks())], &soc_graph(""));
    assert!(r.findings.is_empty(), "{}", show(&r));
    let b = &r.bindings["diagrams/soc.drawio#soc-system"];
    assert_eq!(b.blocks["core"].instance.as_deref(), Some("u_core"));
    let e = &b.edges["e_dmem"];
    assert_eq!((e.from.as_str(), e.to.as_str()), ("u_core.dmem", "u_mem.s"));
    assert!(e.pairs.contains(&["u_core.dmem_valid".to_string(), "u_mem.s_valid".to_string()]));
    // led is a page port: its clocks are compared on the parent's page.
    assert!(r.not_applicable.iter().any(|n| n.elements.contains(&"e_led".to_string()) && n.rule == Rule::Crossing), "{}", show(&r));
    assert!(r.not_checked.is_empty(), "{}", show(&r));
}

#[test]
fn system_module_mismatch() {
    let mut blocks = soc_blocks();
    blocks[3].module = Some("ram".into());
    let r = run(&[soc_page(blocks, &SOC_EDGES, clocks())], &soc_graph(""));
    assert_eq!(rules(&r), [("mem".to_string(), Rule::Module)], "{}", show(&r));
    assert!(has(&r, "mem", Rule::Module, "has module ram, but u_mem is an instance of mem"));
}

#[test]
fn system_block_without_module_data_is_not_checked() {
    let mut blocks = soc_blocks();
    let core = blocks.iter_mut().find(|b| b.rtl == ["u_core"]).unwrap();
    core.module = None;
    let id = core.id.clone();
    let r = run(&[soc_page(blocks, &SOC_EDGES, clocks())], &soc_graph(""));
    let module: Vec<_> = r.not_checked.iter().filter(|n| n.rule == Rule::Module).collect();
    assert_eq!(module.len(), 1, "{}", show(&r));
    assert_eq!(module[0].element, id);
    assert!(module[0].reason.contains("nothing says which module u_core should be; the RTL has core"), "{}", show(&r));
}

/// An instance in a generate block has a dot in its name.
#[test]
fn system_omission_of_a_generated_instance() {
    let child = M::new("child").input("i", 1);
    let top = M::new("top").input("a", 1).inst("g.u", "child", &[("i", &["a"])]);
    let g = graph("top", vec![child, top]);
    let with = |blocks: Vec<Block>, om: &str| run(&[page("top", Level::System, blocks, &[], vec![omission("n", om)])], &g);
    assert!(with(vec![], "g.u").findings.is_empty(), "{}", show(&with(vec![], "g.u")));
    // One port of it.
    let u = || vec![module_block("u", "g.u", "child", 0.0, 100.0)];
    assert!(with(u(), "g.u.i").findings.is_empty(), "{}", show(&with(u(), "g.u.i")));
    // Names that do not exist are still reported.
    assert!(has(&with(vec![], "g.v"), "n", Rule::Unbound, "top has no instance g"));
    assert!(has(&with(u(), "g.u.j"), "n", Rule::Unbound, "child has no bundle or port j"));
}

#[test]
fn system_unbound() {
    let mut blocks = soc_blocks();
    blocks[2].rtl = vec!["u_cpu".into()];
    let r = run(&[soc_page(blocks, &SOC_EDGES, clocks())], &soc_graph(""));
    assert!(has(&r, "core", Rule::Unbound, "soc has no instance u_cpu"), "{}", show(&r));
    // An edge naming a bundle the module lacks.
    let mut edges = SOC_EDGES;
    edges[2] = ("e_dmem", "core", "mem", "u_core.imem u_mem.s");
    let r = run(&[soc_page(soc_blocks(), &edges, clocks())], &soc_graph(""));
    assert!(has(&r, "e_dmem", Rule::Unbound, "core has no bundle or port imem"), "{}", show(&r));
}

#[test]
fn system_derived_edge() {
    let mut edges = SOC_EDGES;
    edges[1] = ("e_sync", "sync", "core", "");
    edges[2] = ("e_dmem", "core", "mem", "");
    let r = run(&[soc_page(soc_blocks(), &edges, clocks())], &soc_graph(""));
    assert!(r.findings.is_empty(), "{}", show(&r));
    let b = &r.bindings["diagrams/soc.drawio#soc-system"];
    assert_eq!((b.edges["e_sync"].from.as_str(), b.edges["e_sync"].to.as_str()), ("u_sync.q", "u_core.btn"));
    assert_eq!((b.edges["e_dmem"].from.as_str(), b.edges["e_dmem"].to.as_str()), ("u_core.dmem", "u_mem.s"));
}

#[test]
fn system_unconnected_swapped_wire() {
    let r = run(&[soc_page(soc_blocks(), &SOC_EDGES, clocks())], &soc_graph("swap"));
    assert!(has(&r, "e_dmem", Rule::Unconnected, "u_core.dmem_valid is on d_valid, u_mem.s_valid on btn_s"), "{}", show(&r));
}

#[test]
fn system_unconnected_shape_mismatch() {
    let mut edges = SOC_EDGES;
    edges[2] = ("e_dmem", "core", "mem", "u_core.dmem u_mem.led");
    let r = run(&[soc_page(soc_blocks(), &edges, clocks())], &soc_graph(""));
    assert!(has(&r, "e_dmem", Rule::Unconnected, "u_core.dmem is a bundle of 4 signals, but u_mem.led is one port"), "{}", show(&r));
}

#[test]
fn system_undrawn() {
    // Without the clock omission, every clock and reset connection is undrawn.
    let r = run(&[soc_page(soc_blocks(), &SOC_EDGES, vec![])], &soc_graph(""));
    assert!(has(&r, "core", Rule::Undrawn, "port connection u_core.clk"), "{}", show(&r));
    // A missing edge leaves its connections undrawn.
    let edges: Vec<_> = SOC_EDGES.iter().copied().filter(|e| e.0 != "e_dmem").collect();
    let r = run(&[soc_page(soc_blocks(), &edges, clocks())], &soc_graph(""));
    assert!(has(&r, "core", Rule::Undrawn, "bundle u_core.dmem (dmem_addr, dmem_rdata, dmem_ready, dmem_valid)"), "{}", show(&r));
    assert!(has(&r, "mem", Rule::Undrawn, "bundle u_mem.s"), "{}", show(&r));
    // An undrawn instance, then omitted.
    let r = run(&[soc_page(soc_blocks(), &SOC_EDGES, clocks())], &soc_graph("extra"));
    assert_eq!(rules(&r), [(String::new(), Rule::Undrawn)], "{}", show(&r));
    let mut om = clocks();
    om.push(omission("n_x", "u_extra"));
    let r = run(&[soc_page(soc_blocks(), &SOC_EDGES, om)], &soc_graph("extra"));
    assert!(r.findings.is_empty(), "{}", show(&r));
}

#[test]
fn system_direction() {
    let mut edges = SOC_EDGES;
    edges[2] = ("e_dmem", "mem", "core", "u_mem.s u_core.dmem");
    let r = run(&[soc_page(soc_blocks(), &edges, clocks())], &soc_graph(""));
    assert!(has(&r, "e_dmem", Rule::Direction, "drawn from u_mem.s to u_core.dmem, but values flow the other way"), "{}", show(&r));
    let r = run(&[soc_page(soc_blocks(), &SOC_EDGES, clocks())], &soc_graph("ready_in"));
    assert!(has(&r, "e_dmem", Rule::Direction, "neither u_core.dmem_ready nor u_mem.s_ready drives"), "{}", show(&r));
}

#[test]
fn system_width() {
    let r = run(&[soc_page(soc_blocks(), &SOC_EDGES, clocks())], &soc_graph("narrow"));
    assert_eq!(rules(&r), [("e_dmem".to_string(), Rule::Width)], "{}", show(&r));
    assert!(has(&r, "e_dmem", Rule::Width, "u_core.dmem_addr is 16 bits, u_mem.s_addr is 8"));
}

#[test]
fn system_crossing() {
    let r = run(&[soc_page(soc_blocks(), &SOC_EDGES, clocks())], &soc_graph("clk2"));
    assert!(has(&r, "e_dmem", Rule::Crossing, "u_core.dmem is clocked by clk and u_mem.s by clk2"), "{}", show(&r));
    // Edges into and out of the sync block are never crossings.
    assert!(!r.findings.iter().any(|f| f.element == "e_sync" || f.element == "e_btn"));
}

/// `cnt` holds a register on its clock input; `top` loads its output into
/// `r` on `r_clock`.
fn child_reg_graph(r_clock: &str) -> ImplGraph {
    let cnt = M::new("cnt").input("clk", 1).input("rst_n", 1).output("q", 8).reg("q", &["q"], "clk");
    let top = M::new("top")
        .input("c1", 1)
        .input("c2", 1)
        .input("rst_n", 1)
        .signal("cq", 8)
        .inst("u_cnt", "cnt", &[("clk", &["c1"]), ("rst_n", &["rst_n"]), ("q", &["cq"])])
        .reg("r", &["cq"], r_clock);
    graph("top", vec![cnt, top])
}

#[test]
fn register_crossing_from_a_child_register() {
    let blocks = vec![block("cq", Kind::Logic, "cq", 0.0, 100.0), block("r", Kind::Reg, "r", 200.0, 100.0)];
    let p = page("top", Level::Register, blocks, &[("e_cq_r", "cq", "r", "")], vec![]);
    // cq is launched by the register inside u_cnt, on c1.
    let r = run(std::slice::from_ref(&p), &child_reg_graph("c2"));
    assert!(has(&r, "e_cq_r", Rule::Crossing, "cq (clock c1) reaches r (clock c2)"), "{}", show(&r));
    let r = run(&[p], &child_reg_graph("c1"));
    assert!(!r.findings.iter().any(|f| f.rule == Rule::Crossing), "{}", show(&r));
    // Compared, so neither not checked nor not applicable.
    assert!(!r.not_checked.iter().any(|n| n.rule == Rule::Crossing), "{}", show(&r));
    assert!(!r.not_applicable.iter().any(|n| n.rule == Rule::Crossing), "{}", show(&r));
}

#[test]
fn register_crossing_flags_only_the_foreign_input_of_a_merge() {
    // y = a ^ b feeds r on c1; a is on c1, b on `b_clock`.
    let g = |b_clock: &str| {
        let top = M::new("top")
            .input("c1", 1)
            .input("c2", 1)
            .input("rst_n", 1)
            .input("da", 8)
            .input("db", 8)
            .signal("y", 8)
            .reg("a", &["da"], "c1")
            .reg("b", &["db"], b_clock)
            .comb("y", &["a", "b"])
            .reg("r", &["y"], "c1");
        graph("top", vec![top])
    };
    let blocks = vec![
        block("a", Kind::Reg, "a", 0.0, 0.0),
        block("b", Kind::Reg, "b", 0.0, 200.0),
        block("y", Kind::Logic, "y", 100.0, 100.0),
        block("r", Kind::Reg, "r", 200.0, 100.0),
    ];
    let edges = [("e_a_y", "a", "y", ""), ("e_b_y", "b", "y", ""), ("e_y_r", "y", "r", "")];
    let p = page("top", Level::Register, blocks, &edges, vec![]);
    let r = run(std::slice::from_ref(&p), &g("c2"));
    assert!(has(&r, "e_b_y", Rule::Crossing, "b (clock c2) reaches y (clock c1)"), "{}", show(&r));
    assert!(!r.findings.iter().any(|f| f.element == "e_a_y" && f.rule == Rule::Crossing), "{}", show(&r));
    let r = run(&[p], &g("c1"));
    assert!(!r.findings.iter().any(|f| f.rule == Rule::Crossing), "{}", show(&r));
}

#[test]
fn system_crossing_through_a_dual_clock_instance() {
    // `dual` captures d on cb and launches q on ca; u_src launches on c1.
    let g = |cb: &str| {
        let src = M::new("src").input("clk", 1).input("rst_n", 1).output("q", 8).reg("q", &["q"], "clk");
        let dual = M::new("dual")
            .input("ca", 1)
            .input("cb", 1)
            .input("rst_n", 1)
            .input("d", 8)
            .output("q", 8)
            .signal("x", 8)
            .reg("x", &["d"], "cb")
            .reg("q", &["x"], "ca");
        let top = M::new("top")
            .input("c1", 1)
            .input("c2", 1)
            .input("rst_n", 1)
            .output("o", 8)
            .signal("n", 8)
            .inst("u_src", "src", &[("clk", &["c1"]), ("rst_n", &["rst_n"]), ("q", &["n"])])
            .inst("u_dual", "dual", &[("ca", &["c1"]), ("cb", &[cb]), ("rst_n", &["rst_n"]), ("d", &["n"]), ("q", &["o"])]);
        graph("top", vec![src, dual, top])
    };
    let blocks = vec![
        module_block("src", "u_src", "src", 0.0, 100.0),
        module_block("dual", "u_dual", "dual", 200.0, 100.0),
        block("o", Kind::Port, "o", 400.0, 100.0),
    ];
    let edges = [("e_n", "src", "dual", "u_src.q u_dual.d"), ("e_o", "dual", "o", "u_dual.q o")];
    let p = page("top", Level::System, blocks, &edges, vec![omission("n_clk", "c1 c2 rst_n")]);
    let r = run(std::slice::from_ref(&p), &g("c2"));
    assert!(has(&r, "e_n", Rule::Crossing, "u_src.q is launched on c1 and captured by u_dual.d on c2"), "{}", show(&r));
    // u_dual also runs on c1, but d is not captured on it.
    let r = run(&[p], &g("c1"));
    assert!(!r.findings.iter().any(|f| f.rule == Rule::Crossing), "{}", show(&r));
    assert!(r.not_checked.is_empty(), "{}", show(&r));
}

#[test]
fn system_crossing_through_a_comb_instance() {
    // u_src (c1) -> u_mux (no register) -> u_dst (`dst_clock`).
    let g = |dst_clock: &str| {
        let src = M::new("src").input("clk", 1).input("rst_n", 1).output("q", 8).reg("q", &["q"], "clk");
        let mux = M::new("mux").input("i", 8).output("o", 8).comb("o", &["i"]);
        let dst = M::new("dst").input("clk", 1).input("rst_n", 1).input("d", 8).output("q", 8).reg("q", &["d"], "clk");
        let top = M::new("top")
            .input("c1", 1)
            .input("c2", 1)
            .input("rst_n", 1)
            .output("o", 8)
            .signal("a", 8)
            .signal("b", 8)
            .inst("u_src", "src", &[("clk", &["c1"]), ("rst_n", &["rst_n"]), ("q", &["a"])])
            .inst("u_mux", "mux", &[("i", &["a"]), ("o", &["b"])])
            .inst("u_dst", "dst", &[("clk", &[dst_clock]), ("rst_n", &["rst_n"]), ("d", &["b"]), ("q", &["o"])]);
        graph("top", vec![src, mux, dst, top])
    };
    let blocks = vec![
        module_block("src", "u_src", "src", 0.0, 100.0),
        module_block("mux", "u_mux", "mux", 200.0, 100.0),
        module_block("dst", "u_dst", "dst", 400.0, 100.0),
        block("o", Kind::Port, "o", 600.0, 100.0),
    ];
    let edges = [("e_a", "src", "mux", "u_src.q u_mux.i"), ("e_b", "mux", "dst", "u_mux.o u_dst.d"), ("e_o", "dst", "o", "u_dst.q o")];
    let p = page("top", Level::System, blocks, &edges, vec![omission("n_clk", "c1 c2 rst_n")]);
    let r = run(std::slice::from_ref(&p), &g("c2"));
    assert!(has(&r, "e_a", Rule::Crossing, "u_src.q is launched on c1 and captured by u_mux.i on c2"), "{}", show(&r));
    assert!(has(&r, "e_b", Rule::Crossing, "u_mux.o is launched on c1 and captured by u_dst.d on c2"), "{}", show(&r));
    let r = run(&[p], &g("c1"));
    assert!(!r.findings.iter().any(|f| f.rule == Rule::Crossing), "{}", show(&r));
    // Compared through the mux, so only the page port's edge does not apply.
    let na: Vec<&String> = r.not_applicable.iter().filter(|n| n.rule == Rule::Crossing).flat_map(|n| &n.elements).collect();
    assert_eq!(na, vec!["e_o"], "{}", show(&r));
}

/// u_a drives `a_expr` from its 4-bit output; u_b reads `b_expr` on its
/// 4-bit input. `top` declares bus (8), x and y (2), n4 (4) and w8 (8),
/// with `assign w8 = n4;`.
fn slice_graph(a_expr: Expr, b_expr: Expr) -> ImplGraph {
    let a = M::new("a").output("o", 4).comb("o", &[]);
    let b = M::new("b").input("i", 4);
    let top = M::new("top")
        .signal("bus", 8)
        .signal("x", 2)
        .signal("y", 2)
        .signal("n4", 4)
        .signal("w8", 8)
        .comb("w8", &["n4"])
        .inst("u_a", "a", &[("o", &["bus"])])
        .inst("u_b", "b", &[("i", &["bus"])]);
    let mut g = graph("top", vec![a, b, top]);
    let top = g.modules.get_mut("top").unwrap();
    for (inst, e) in [("u_a", a_expr), ("u_b", b_expr)] {
        let c = &mut top.instances.iter_mut().find(|i| i.name == inst).unwrap().connections[0];
        c.sources = sig_names(&e);
        c.expr = Some(e);
    }
    g
}

fn slice_page() -> Page {
    let blocks = vec![module_block("a", "u_a", "a", 0.0, 100.0), module_block("b", "u_b", "b", 200.0, 100.0)];
    page("top", Level::System, blocks, &[("e_ab", "a", "b", "u_a.o u_b.i")], vec![])
}

fn sig_names(e: &Expr) -> Vec<String> {
    match e {
        Expr::Sig { sig, .. } => vec![sig.clone()],
        Expr::Op { args, .. } => {
            let mut v: Vec<String> = args.iter().flat_map(sig_names).collect();
            v.sort();
            v.dedup();
            v
        }
        _ => vec![],
    }
}

fn sig(name: &str, bits: Option<[u32; 2]>) -> Expr {
    Expr::Sig { sig: name.into(), bits }
}

fn cat(args: Vec<Expr>) -> Expr {
    Expr::Op { op: crate::graph::Op::Concat, args }
}

#[test]
fn system_unconnected_compares_bits() {
    let low = || sig("bus", Some([3, 0]));
    let r = run(&[slice_page()], &slice_graph(low(), low()));
    assert!(!r.findings.iter().any(|f| f.rule == Rule::Unconnected), "{}", show(&r));
    // Two slices of one net, with no bit in common.
    let r = run(&[slice_page()], &slice_graph(low(), sig("bus", Some([7, 4]))));
    assert!(has(&r, "e_ab", Rule::Unconnected, "u_a.o is on bus[3:0], u_b.i on bus[7:4]"), "{}", show(&r));
    // Partial overlap.
    let r = run(&[slice_page()], &slice_graph(low(), sig("bus", Some([5, 2]))));
    assert!(has(&r, "e_ab", Rule::Unconnected, "u_b.i on bus[5:2]"), "{}", show(&r));
    // The same parts in another order.
    let (xy, yx) = (cat(vec![sig("x", None), sig("y", None)]), cat(vec![sig("y", None), sig("x", None)]));
    let r = run(&[slice_page()], &slice_graph(xy.clone(), xy.clone()));
    assert!(!r.findings.iter().any(|f| f.rule == Rule::Unconnected), "{}", show(&r));
    let r = run(&[slice_page()], &slice_graph(xy, yx));
    assert!(has(&r, "e_ab", Rule::Unconnected, "u_a.o is on {x, y}, u_b.i on {y, x}"), "{}", show(&r));
}

#[test]
fn alias_joins_only_signals_of_one_width() {
    // `assign w8 = n4;` zero-extends: w8[7:4] is not n4.
    let r = run(&[slice_page()], &slice_graph(sig("n4", None), sig("w8", Some([7, 4]))));
    assert!(has(&r, "e_ab", Rule::Unconnected, "u_a.o is on n4, u_b.i on w8[7:4]"), "{}", show(&r));
    let r = run(&[slice_page()], &slice_graph(sig("n4", None), sig("n4", None)));
    assert!(!r.findings.iter().any(|f| f.rule == Rule::Unconnected), "{}", show(&r));
}

const IFACE: &str = r#"
[[interface]]
name = "bus"
clock = "clk"
reset = "rst_n"
reset_active = "low"
signal = [
  { name = "valid", role = "valid", dir = "out", width = 1 },
  { name = "ready", role = "ready", dir = "in", width = 1 },
  { name = "addr", role = "data", dir = "out", width = ADDR },
  { name = "rdata", role = "data", dir = "in", width = 16 },
]
[[bundle]]
module = "core"
name = "dmem"
interface = "bus"
side = "initiator"
prefix = "dmem_"
[[bundle]]
module = "mem"
name = "s"
interface = "bus"
side = "SIDE"
prefix = "s_"
"#;

fn ifaces(addr: u32, side: &str) -> InterfaceSet {
    let text = IFACE.replace("ADDR", &addr.to_string()).replace("SIDE", side);
    InterfaceSet::parse([("if/bus.toml", text.as_str())]).unwrap()
}

#[test]
fn system_declared_bundles() {
    let pages = [soc_page(soc_blocks(), &SOC_EDGES, clocks())];
    let r = check(&pages, &soc_graph(""), &ifaces(16, "target"));
    assert!(r.findings.is_empty(), "{}", show(&r));
    // The interface type says addr is 32 bits.
    let r = check(&pages, &soc_graph(""), &ifaces(32, "target"));
    assert!(has(&r, "e_dmem", Rule::Width, "u_core.dmem_addr is 16 bits, but interface bus declares addr as 32"), "{}", show(&r));
    // Both ends declared as initiators.
    let r = check(&pages, &soc_graph(""), &ifaces(16, "initiator"));
    assert!(
        has(&r, "e_dmem", Rule::Direction, "u_mem.s_valid is an input, but the initiator side of interface bus makes valid an output"),
        "{}",
        show(&r)
    );
}

#[test]
fn json_is_sorted_and_stable() {
    let pages = [soc_page(soc_blocks(), &SOC_EDGES, vec![])];
    let a = serde_json::to_string(&run(&pages, &soc_graph("extra"))).unwrap();
    let b = serde_json::to_string(&run(&pages, &soc_graph("extra"))).unwrap();
    assert_eq!(a, b);
    let r: Report = serde_json::from_str(&a).unwrap();
    assert_eq!(r.schema, SCHEMA);
    let mut sorted = r.findings.clone();
    sorted.sort();
    assert_eq!(sorted, r.findings);
}

#[test]
fn system_bundle_clock_needs_no_partner() {
    // The core's dmem bundle holds its clock input dmem_clk; the memory's s bundle has none.
    let mut g = soc_graph("");
    let core = g.modules.get_mut("core").unwrap();
    core.ports.push(Port { name: "dmem_clk".into(), dir: Direction::In, width: 1, signed: false, source: None });
    core.registers.iter_mut().for_each(|r| r.clock = "dmem_clk".into());
    let soc = g.modules.get_mut("soc").unwrap();
    let u_core = soc.instances.iter_mut().find(|i| i.name == "u_core").unwrap();
    u_core.connections.push(Connection { port: "dmem_clk".into(), expr: None, sources: vec!["clk".into()], source: None });
    let r = run(&[soc_page(soc_blocks(), &SOC_EDGES, clocks())], &g);
    assert!(!r.findings.iter().any(|f| f.element == "e_dmem"), "{}", show(&r));
    // A data port without a partner is still a mismatch.
    let core = g.modules.get_mut("core").unwrap();
    core.ports.push(Port { name: "dmem_extra".into(), dir: Direction::Out, width: 1, signed: false, source: None });
    let r = run(&[soc_page(soc_blocks(), &SOC_EDGES, clocks())], &g);
    assert!(has(&r, "e_dmem", Rule::Unconnected, "u_mem.s has no signal matching u_core.dmem_extra"), "{}", show(&r));
}

#[test]
fn rules_sort_by_name() {
    let mut rules =
        [Rule::Width, Rule::Unconnected, Rule::Direction, Rule::Crossing, Rule::Stage, Rule::Module, Rule::Undrawn, Rule::Unbound];
    rules.sort();
    let names: Vec<&str> = rules.iter().map(|r| r.name()).collect();
    assert_eq!(names, ["crossing", "direction", "module", "stage", "unbound", "unconnected", "undrawn", "width"]);
}

#[test]
fn system_block_names_the_declared_module_of_a_parameterization() {
    // u_mem's module is a parameterization of `mem` with its own graph key.
    let mut g = soc_graph("");
    let mut mem = g.modules.remove("mem").unwrap();
    mem.definition = Some("mem".into());
    g.modules.insert("mem(DEPTH=64)".into(), mem);
    let soc = g.modules.get_mut("soc").unwrap();
    soc.instances.iter_mut().find(|i| i.name == "u_mem").unwrap().module = "mem(DEPTH=64)".into();
    let r = run(&[soc_page(soc_blocks(), &SOC_EDGES, clocks())], &g);
    assert!(r.findings.is_empty(), "{}", show(&r));
    let b = &r.bindings["diagrams/soc.drawio#soc-system"];
    assert_eq!(b.blocks["mem"].module.as_deref(), Some("mem"));
}

#[test]
fn system_inverted_connection_is_not_the_net() {
    // u_mem.s_valid wired to !d_valid: it reads the net, but is not on it.
    let mut g = soc_graph("");
    let soc = g.modules.get_mut("soc").unwrap();
    let u_mem = soc.instances.iter_mut().find(|i| i.name == "u_mem").unwrap();
    let c = u_mem.connections.iter_mut().find(|c| c.port == "s_valid").unwrap();
    c.expr = Some(crate::graph::Expr::Op {
        op: crate::graph::Op::Not,
        args: vec![crate::graph::Expr::Sig { sig: "d_valid".into(), bits: None }],
    });
    let r = run(&[soc_page(soc_blocks(), &SOC_EDGES, clocks())], &g);
    assert!(has(&r, "e_dmem", Rule::Unconnected, "u_mem.s_valid on (!d_valid)"), "{}", show(&r));
    // The binding lists only the pairs that connect.
    let e = &r.bindings["diagrams/soc.drawio#soc-system"].edges["e_dmem"];
    assert!(!e.pairs.iter().any(|p| p[1] == "u_mem.s_valid"), "{:?}", e.pairs);
    assert!(e.pairs.contains(&["u_core.dmem_addr".to_string(), "u_mem.s_addr".to_string()]));
}

// ---------------------------------------------------------------- parameterizations

/// `child` wires a to y; its parameterization `child(N=1)` reads `n1_reads`.
fn variant_graph(n1_reads: &[&str]) -> ImplGraph {
    let child = M::new("child").input("a", 1).output("y", 1).comb("y", &["a"]);
    let mut child1 = M::new("child(N=1)").input("a", 1).output("y", 1).comb("y", n1_reads);
    child1.m.definition = Some("child".into());
    let top = M::new("top").signal("p", 1).signal("q", 1).inst("u0", "child", &[("a", &["p"])]).inst("u1", "child(N=1)", &[("a", &["q"])]);
    graph("top", vec![child, child1, top])
}

#[test]
fn every_parameterization_is_checked() {
    let blocks = vec![block("a", Kind::Port, "a", 0.0, 100.0), block("y", Kind::Port, "y", 200.0, 100.0)];
    let p = page("child", Level::Register, blocks, &[("e_ay", "a", "y", "")], vec![]);
    let r = run(std::slice::from_ref(&p), &variant_graph(&["a"]));
    assert!(r.findings.is_empty(), "{}", show(&r));
    // With N=1, y is a constant: the page's edge holds only for N=0.
    let r = run(&[p], &variant_graph(&[]));
    let f: Vec<&Finding> = r.findings.iter().filter(|f| f.element == "e_ay").collect();
    assert_eq!(f.len(), 1, "{}", show(&r));
    assert_eq!(f[0].rule, Rule::Unconnected, "{}", show(&r));
    assert!(f[0].message.ends_with("(in parameterization child(N=1))"), "{}", show(&r));
}

/// A rule that compares an edge in one parameterization and has nothing to
/// compare in another says so, whichever parameterization comes first.
#[test]
fn a_rule_inapplicable_to_one_parameterization_is_reported() {
    let with_p = |name: &str, registered: bool| {
        let m = M::new(name).input("clk", 1).input("rst_n", 1).input("a", 1).output("y", 1).signal("p", 1);
        let m = if registered { m.reg("p", &["a"], "clk") } else { m.comb("p", &["a"]) };
        m.reg("y", &["p"], "clk")
    };
    let blocks = vec![block("p", Kind::Logic, "p", 0.0, 100.0), block("y", Kind::Reg, "y", 200.0, 100.0)];
    let p = page("child", Level::Register, blocks, &[("e_py", "p", "y", "")], vec![omission("n", "clk rst_n a")]);
    let reasons = |first: bool, second: bool| -> Vec<String> {
        let mut other = with_p("child(N=1)", second);
        other.m.definition = Some("child".into());
        let top = M::new("top").inst("u0", "child", &[]).inst("u1", "child(N=1)", &[]);
        let r = run(std::slice::from_ref(&p), &graph("top", vec![with_p("child", first), other, top]));
        assert!(r.findings.is_empty(), "{}", show(&r));
        r.not_applicable.iter().filter(|n| n.rule == Rule::Crossing && n.elements == ["e_py"]).map(|n| n.reason.clone()).collect()
    };
    assert!(reasons(true, true).is_empty());
    assert_eq!(reasons(false, true).len(), 1);
    let only_second = reasons(true, false);
    assert!(only_second.len() == 1 && only_second[0].ends_with("(in parameterization child(N=1))"), "{only_second:?}");
    // Inapplicable in both: one entry.
    assert_eq!(reasons(false, false).len(), 1);
}

#[test]
fn system_declared_bundles_of_a_parameterization() {
    // u_mem's module is a parameterization of mem: its bundle is declared for mem.
    let mut g = soc_graph("");
    let mut mem = g.modules.remove("mem").unwrap();
    mem.definition = Some("mem".into());
    g.modules.insert("mem(D=1)".into(), mem);
    g.modules.get_mut("soc").unwrap().instances.iter_mut().filter(|i| i.module == "mem").for_each(|i| i.module = "mem(D=1)".into());
    let pages = [soc_page(soc_blocks(), &SOC_EDGES, clocks())];
    let r = check(&pages, &g, &ifaces(16, "target"));
    assert!(r.findings.is_empty(), "{}", show(&r));
    let r = check(&pages, &g, &ifaces(16, "initiator"));
    assert!(
        has(&r, "e_dmem", Rule::Direction, "u_mem.s_valid is an input, but the initiator side of interface bus makes valid an output"),
        "{}",
        show(&r)
    );
}

// ---------------------------------------------------------------- data-only bundles

/// u_s drives o_a and o_b into u_d's i_a and i_b; both receive the clock
/// `clk` on o_clk and i_clk, registering their data on it.
fn data_bundle_graph() -> ImplGraph {
    let s = M::new("s").input("o_clk", 1).input("rst_n", 1).output("o_a", 1).output("o_b", 1).reg("o_a", &["o_a"], "o_clk").reg(
        "o_b",
        &["o_b"],
        "o_clk",
    );
    let d =
        M::new("d").input("i_clk", 1).input("rst_n", 1).input("i_a", 1).input("i_b", 1).signal("r", 1).reg("r", &["i_a", "i_b"], "i_clk");
    let top = M::new("top")
        .input("clk", 1)
        .input("rst_n", 1)
        .signal("a", 1)
        .signal("b", 1)
        .inst("u_s", "s", &[("o_clk", &["clk"]), ("rst_n", &["rst_n"]), ("o_a", &["a"]), ("o_b", &["b"])])
        .inst("u_d", "d", &[("i_clk", &["clk"]), ("rst_n", &["rst_n"]), ("i_a", &["a"]), ("i_b", &["b"])]);
    graph("top", vec![s, d, top])
}

fn data_bundle_page(forward: bool) -> Page {
    let blocks = vec![module_block("s", "u_s", "s", 0.0, 100.0), module_block("d", "u_d", "d", 200.0, 100.0)];
    let e = if forward { ("e", "s", "d", "u_s.o u_d.i") } else { ("e", "d", "s", "u_d.i u_s.o") };
    page("top", Level::System, blocks, &[e], vec![omission("n_clk", "clk rst_n")])
}

#[test]
fn system_direction_of_a_data_only_bundle() {
    let r = run(&[data_bundle_page(true)], &data_bundle_graph());
    assert!(!r.findings.iter().any(|f| f.rule == Rule::Direction), "{}", show(&r));
    // Drawn backwards: every data pair flows the other way.
    let r = run(&[data_bundle_page(false)], &data_bundle_graph());
    assert!(has(&r, "e", Rule::Direction, "drawn from u_d.i to u_s.o, but values flow the other way"), "{}", show(&r));
}

#[test]
fn system_direction_exempts_a_shared_clock() {
    // o_clk and i_clk pair up, and neither drives the other: both receive clk.
    let r = run(&[data_bundle_page(true)], &data_bundle_graph());
    assert!(
        r.bindings["diagrams/top.drawio#top-system"].edges["e"].pairs.contains(&["u_s.o_clk".to_string(), "u_d.i_clk".to_string()]),
        "{}",
        show(&r)
    );
    assert!(!r.findings.iter().any(|f| f.rule == Rule::Direction), "{}", show(&r));
    // Two data inputs with nothing driving them are still a finding.
    let mut g = data_bundle_graph();
    let s = g.modules.get_mut("s").unwrap();
    s.ports.iter_mut().filter(|p| p.name == "o_b").for_each(|p| p.dir = Direction::In);
    let r = run(&[data_bundle_page(true)], &g);
    assert!(has(&r, "e", Rule::Direction, "neither u_s.o_b nor u_d.i_b drives the connection"), "{}", show(&r));
    assert!(!r.findings.iter().any(|f| f.message.contains("o_clk")), "{}", show(&r));
}

#[test]
fn system_undrawn_port_to_port_path() {
    // `assign y = a;` in the page module itself: no instance carries it.
    let g = graph("top", vec![M::new("top").input("a", 1).output("y", 1).comb("y", &["a"])]);
    let blocks = || vec![block("a", Kind::Port, "a", 0.0, 100.0), block("y", Kind::Port, "y", 200.0, 100.0)];
    let p = page("top", Level::System, blocks(), &[("e_ay", "a", "y", "a y")], vec![]);
    let r = run(&[p], &g);
    assert!(r.findings.is_empty(), "{}", show(&r));
    let p = page("top", Level::System, blocks(), &[], vec![]);
    let r = run(&[p], &g);
    assert!(has(&r, "", Rule::Undrawn, "a reaches y through top without an instance"), "{}", show(&r));
    let p = page("top", Level::System, blocks(), &[], vec![omission("n_a", "a")]);
    let r = run(&[p], &g);
    assert!(!r.findings.iter().any(|f| f.rule == Rule::Undrawn), "{}", show(&r));
}

#[test]
fn register_stage_storage_block_holds_a_register() {
    // y = a, then r loads y. Blocks: y drawn as `kind`, r as reg; no bars.
    let g = graph(
        "top",
        vec![M::new("top").input("clk", 1).input("rst_n", 1).input("a", 8).signal("y", 8).comb("y", &["a"]).reg("r", &["y"], "clk")],
    );
    let p = |kind: Kind| {
        let blocks =
            vec![block("a", Kind::Port, "a", 0.0, 100.0), block("y", kind, "y", 100.0, 100.0), block("r", Kind::Reg, "r", 200.0, 100.0)];
        page("top", Level::Register, blocks, &[("e_ay", "a", "y", ""), ("e_yr", "y", "r", "")], vec![omission("n_clk", "clk rst_n")])
    };
    let r = run(&[p(Kind::Logic)], &g);
    assert!(!r.findings.iter().any(|f| f.rule == Rule::Stage), "{}", show(&r));
    let r = run(&[p(Kind::Reg)], &g);
    assert!(has(&r, "y", Rule::Stage, "is drawn as a block of kind reg, but no register holds y"), "{}", show(&r));
    assert!(!r.findings.iter().any(|f| f.element == "r" && f.rule == Rule::Stage), "{}", show(&r));
}
