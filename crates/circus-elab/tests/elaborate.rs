//! Elaborates the fixtures with slang (it must be on PATH) and checks the
//! implementation graph's content.

use circus_core::graph::{AssignKind, Assignment, Condition, Direction, Edge, Expr, ImplGraph, Level, Module, Op, ResetKind};
use std::path::Path;

fn graph_with_guard_sources(name: &str) -> ImplGraph {
    let path = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/fixtures").join(name).join("circus.toml");
    let m = circus_elab::load_manifest(&path).unwrap();
    circus_elab::elaborate(&m).unwrap_or_else(|e| panic!("elaborating {name}: {e}"))
}

/// The graph with each condition's source left out, so tests compare
/// guards by expression (`guard_sources` checks the sources).
fn graph(name: &str) -> ImplGraph {
    let mut g = graph_with_guard_sources(name);
    strip_guard_sources(&mut g);
    g
}

fn strip_guard_sources(g: &mut ImplGraph) {
    for m in g.modules.values_mut() {
        for a in &mut m.assignments {
            a.conditions.iter_mut().for_each(|c| c.source = None);
        }
    }
}

fn sig(name: &str) -> Expr {
    Expr::Sig { sig: name.into(), bits: None }
}

fn bits(name: &str, msb: u32, lsb: u32) -> Expr {
    Expr::Sig { sig: name.into(), bits: Some([msb, lsb]) }
}

fn c(v: &str) -> Expr {
    Expr::Const { value: v.into() }
}

fn op(op: Op, args: Vec<Expr>) -> Expr {
    Expr::Op { op, args }
}

fn taken(expr: Expr) -> Condition {
    Condition { expr, taken: true, source: None }
}

fn not_taken(expr: Expr) -> Condition {
    Condition { expr, taken: false, source: None }
}

fn assigns<'a>(m: &'a Module, target: &'a str) -> Vec<&'a Assignment> {
    m.assignments_to(target).collect()
}

/// The value of a SystemVerilog integer literal (`8'h3`, `'0`, `5`).
fn literal_value(v: &str) -> Option<u64> {
    let v = v.trim();
    if let Ok(i) = v.parse() {
        return Some(i);
    }
    let (_, rest) = v.split_once('\'')?;
    let rest = rest.trim_start_matches(['s', 'S']);
    let (radix, digits) = match rest.chars().next()? {
        'd' | 'D' => (10, &rest[1..]),
        'h' | 'H' => (16, &rest[1..]),
        'b' | 'B' => (2, &rest[1..]),
        'o' | 'O' => (8, &rest[1..]),
        '0' | '1' => (2, rest),
        _ => return None,
    };
    u64::from_str_radix(&digits.replace('_', ""), radix).ok()
}

/// 1-based line of the first line in `file` containing `needle`.
fn line_of(g: &ImplGraph, file: &str, needle: &str) -> u32 {
    let text = &g.files[file];
    text.lines().position(|l| l.contains(needle)).unwrap_or_else(|| panic!("{needle} not in {file}")) as u32 + 1
}

fn port_dir(m: &Module, name: &str) -> (Direction, u32) {
    let p = m.ports.iter().find(|p| p.name == name).unwrap_or_else(|| panic!("no port {name}"));
    (p.dir, p.width)
}

fn check_ids(g: &ImplGraph) {
    let mut seen = std::collections::BTreeSet::new();
    for (name, m) in &g.modules {
        for a in &m.assignments {
            assert!(a.id.starts_with(&format!("{name}#")), "{}", a.id);
            assert!(seen.insert(a.id.clone()), "duplicate id {}", a.id);
            if a.kind == AssignKind::Seq {
                assert!(m.register(&a.target).is_some(), "seq target {} has no register", a.target);
            }
        }
    }
}

#[test]
fn basic_graph_header_and_ports() {
    let g = graph("basic");
    assert_eq!(g.schema, "circus-impl-graph/2");
    assert_eq!(g.top, "basic");
    assert_eq!(g.modules.keys().collect::<Vec<_>>(), vec!["basic"]);
    assert!(g.files["rtl/basic.sv"].starts_with("// Registers and combinational forms"));
    check_ids(&g);
    let m = &g.modules["basic"];
    assert_eq!(m.source.as_ref().unwrap().file, "rtl/basic.sv");
    // basic.sv declares 16 ports; they keep declaration order.
    let names: Vec<_> = m.ports.iter().map(|p| p.name.as_str()).collect();
    assert_eq!(
        names,
        vec![
            "clk", "rst_n", "srst", "en", "d", "sel", "a", "b", "q_async", "q_sync", "y_if", "y_case", "y_tern", "y_assign", "y_part",
            "word",
        ]
    );
    assert_eq!(port_dir(m, "clk"), (Direction::In, 1));
    assert_eq!(port_dir(m, "d"), (Direction::In, 8));
    assert_eq!(port_dir(m, "sel"), (Direction::In, 2));
    assert_eq!(port_dir(m, "q_async"), (Direction::Out, 8));
    assert_eq!(port_dir(m, "word"), (Direction::Out, 8));
    assert_eq!(m.ports[0].source.as_ref().unwrap().line, line_of(&g, "rtl/basic.sv", "logic       clk"));
    // Ports are not repeated as signals.
    assert!(m.signals.iter().all(|s| s.name != "clk"), "{:?}", m.signals);
}

#[test]
fn async_active_low_reset_with_enable() {
    let g = graph("basic");
    let m = &g.modules["basic"];
    let r = m.register("q_async").expect("q_async register");
    assert_eq!((r.clock.as_str(), r.edge), ("clk", Edge::Pos));
    let reset = r.reset.as_ref().expect("q_async reset");
    assert_eq!(reset.signal, "rst_n");
    assert_eq!(reset.active, Level::Low);
    assert_eq!(reset.kind, ResetKind::Async);
    assert_eq!(reset.value.as_deref(), Some("8'h0"));

    let a = assigns(m, "q_async");
    assert_eq!(a.len(), 2, "{a:#?}");
    let not_rst = op(Op::Not, vec![sig("rst_n")]);
    assert!(a[0].reset);
    assert_eq!(a[0].kind, AssignKind::Seq);
    assert_eq!(a[0].conditions, vec![taken(not_rst.clone())]);
    assert_eq!(a[0].rhs, c("8'h0"));
    assert_eq!(a[0].sources, vec!["rst_n"]);

    assert!(!a[1].reset);
    assert_eq!(a[1].conditions, vec![not_taken(not_rst), taken(sig("en"))]);
    assert_eq!(a[1].rhs, sig("d"));
    assert_eq!(a[1].sources, vec!["d", "en", "rst_n"]);
    assert_eq!(a[1].bits, None);
    assert_eq!(a[1].text.trim_end_matches(';'), "q_async <= d");
    let src = a[1].source.as_ref().unwrap();
    assert_eq!(src.file, "rtl/basic.sv");
    assert_eq!(src.line, line_of(&g, "rtl/basic.sv", "q_async <= d;"));
}

#[test]
fn sync_active_high_reset() {
    let g = graph("basic");
    let m = &g.modules["basic"];
    let r = m.register("q_sync").expect("q_sync register");
    assert_eq!((r.clock.as_str(), r.edge), ("clk", Edge::Pos));
    let reset = r.reset.as_ref().expect("q_sync reset");
    assert_eq!(reset.signal, "srst");
    assert_eq!(reset.active, Level::High);
    assert_eq!(reset.kind, ResetKind::Sync);
    assert_eq!(reset.value.as_deref(), Some("8'hA5"));

    let a = assigns(m, "q_sync");
    assert_eq!(a.len(), 2);
    assert!(a[0].reset);
    assert_eq!(a[0].conditions, vec![taken(sig("srst"))]);
    assert!(!a[1].reset);
    assert_eq!(a[1].conditions, vec![not_taken(sig("srst"))]);
    assert_eq!(a[1].rhs, op(Op::Add, vec![sig("q_sync"), c("8'd1")]));
    assert_eq!(a[1].sources, vec!["q_sync", "srst"]);
    assert_eq!(a[1].source.as_ref().unwrap().line, line_of(&g, "rtl/basic.sv", "q_sync <= q_sync + 8'd1;"));
}

#[test]
fn if_else_chain() {
    let g = graph("basic");
    let m = &g.modules["basic"];
    assert!(m.register("y_if").is_none());
    let a = assigns(m, "y_if");
    assert_eq!(a.len(), 3);
    let s0 = op(Op::Eq, vec![sig("sel"), c("2'd0")]);
    let s1 = op(Op::Eq, vec![sig("sel"), c("2'd1")]);
    assert!(a.iter().all(|x| x.kind == AssignKind::Comb && !x.reset));
    assert_eq!(a[0].conditions, vec![taken(s0.clone())]);
    assert_eq!(a[0].rhs, sig("a"));
    assert_eq!(a[1].conditions, vec![not_taken(s0.clone()), taken(s1.clone())]);
    assert_eq!(a[1].rhs, sig("b"));
    assert_eq!(a[2].conditions, vec![not_taken(s0), not_taken(s1)]);
    assert_eq!(a[2].rhs, op(Op::Band, vec![sig("a"), sig("b")]));
    assert_eq!(a[2].sources, vec!["a", "b", "sel"]);
}

#[test]
fn case_items_and_default() {
    let g = graph("basic");
    let m = &g.modules["basic"];
    let a = assigns(m, "y_case");
    assert_eq!(a.len(), 4, "{a:#?}");
    // An item matches with case equality (`===`), and only when no earlier
    // item matched: the first matching item wins.
    let eq = |v: &str| op(Op::Ceq, vec![sig("sel"), c(v)]);
    assert!(a[0].conditions.is_empty());
    assert_eq!(a[0].rhs, c("4'h0"));
    assert_eq!(a[1].conditions, vec![taken(eq("2'd0"))]);
    assert_eq!(a[1].rhs, sig("a"));
    assert_eq!(a[2].conditions, vec![not_taken(eq("2'd0")), taken(op(Op::Or, vec![eq("2'd1"), eq("2'd2")]))]);
    assert_eq!(a[2].rhs, sig("b"));
    // Operators take two arguments: three items nest.
    let first_two = op(Op::Or, vec![eq("2'd0"), eq("2'd1")]);
    assert_eq!(a[3].conditions, vec![not_taken(op(Op::Or, vec![first_two, eq("2'd2")]))]);
    assert_eq!(a[3].rhs, op(Op::Bnot, vec![sig("a")]));
    // Later assignments override earlier ones: source order is kept.
    let lines: Vec<u32> = a.iter().map(|x| x.source.as_ref().unwrap().line).collect();
    assert!(lines.windows(2).all(|w| w[0] < w[1]), "{lines:?}");
}

/// Each guard names its text: the `if` condition, the `case` item's
/// expressions, or the selector when no earlier item matched.
#[test]
fn guard_sources() {
    let g = graph_with_guard_sources("basic");
    let m = &g.modules["basic"];
    let text = &g.files["rtl/basic.sv"];
    let at = |c: &Condition| {
        let s = c.source.as_ref().expect("guard source");
        let line = text.lines().nth(s.line as usize - 1).unwrap();
        let (from, to) = (s.column.unwrap() as usize - 1, s.end_column.unwrap() as usize - 1);
        assert_eq!(s.end_line, Some(s.line));
        line[from..to].to_string()
    };
    let y_if = assigns(m, "y_if");
    assert_eq!(at(&y_if[0].conditions[0]), "sel == 2'd0");
    let y_case = assigns(m, "y_case");
    assert_eq!(at(&y_case[1].conditions[0]), "2'd0");
    assert_eq!(at(&y_case[2].conditions[0]), "sel");
    assert_eq!(at(&y_case[2].conditions[1]), "2'd1, 2'd2");
    // The default: no item matched.
    assert_eq!(y_case[3].conditions.len(), 1);
    assert_eq!(at(&y_case[3].conditions[0]), "sel");
    let y_tern = assigns(m, "y_tern");
    assert_eq!(at(&y_tern[1].conditions[0]), "en");
}

#[test]
fn ternary_continuous_assign_and_part_selects() {
    let g = graph("basic");
    let m = &g.modules["basic"];

    let t = assigns(m, "y_tern");
    assert_eq!(t.len(), 2);
    assert_eq!(t[0].conditions, vec![taken(sig("en"))]);
    assert_eq!(t[0].rhs, sig("a"));
    assert_eq!(t[1].conditions, vec![not_taken(sig("en"))]);
    assert_eq!(t[1].rhs, sig("b"));
    assert_eq!(t[0].text, "y_tern = en ? a : b;");
    assert_eq!(t[0].sources, vec!["a", "en"]);

    let x = assigns(m, "y_assign");
    assert_eq!(x.len(), 1);
    assert_eq!(x[0].kind, AssignKind::Comb);
    assert_eq!(x[0].rhs, op(Op::Bxor, vec![sig("a"), sig("b")]));
    assert_eq!(x[0].source.as_ref().unwrap().line, line_of(&g, "rtl/basic.sv", "assign y_assign"));

    let p = assigns(m, "y_part");
    assert_eq!(p[0].rhs, bits("d", 5, 2));
    assert_eq!(p[0].sources, vec!["d"]);

    let w = assigns(m, "word");
    assert_eq!(w.len(), 2);
    assert_eq!((w[0].bits, &w[0].rhs), (Some([7, 4]), &sig("a")));
    assert_eq!((w[1].bits, &w[1].rhs), (Some([3, 0]), &sig("b")));

    // Packed two-dimensional array `logic [1:0][2:0] grid`: a constant
    // element is a bit range, a variable one indexes each of its bits.
    assert_eq!(assigns(m, "g_row")[0].rhs, bits("grid", 5, 3));
    assert_eq!(assigns(m, "g_bit")[0].rhs, bits("grid", 5, 5));
    assert_eq!(assigns(m, "g_var")[0].rhs, op(Op::Index, vec![bits("grid", 2, 0), sig("sel")]));
    let wide = op(Op::Concat, vec![c("32'd0"), bits("sel", 0, 0)]);
    let row = |k: &str| op(Op::Index, vec![sig("grid"), op(Op::Add, vec![op(Op::Mul, vec![wide.clone(), c("3")]), c(k)])]);
    assert_eq!(assigns(m, "g_rowvar")[0].rhs, op(Op::Concat, vec![row("2"), row("1"), row("0")]));
    // `[7:4] off`, `[0:3] asc` and a slice of two elements of `[2:0][1:0] pairs`.
    assert_eq!(assigns(m, "off_bit")[0].rhs, bits("off", 1, 1));
    assert_eq!(assigns(m, "off_hi")[0].rhs, bits("off", 3, 2));
    assert_eq!(assigns(m, "asc_bit")[0].rhs, bits("asc", 3, 3));
    assert_eq!(assigns(m, "two_pairs")[0].rhs, bits("pairs", 5, 2));
}

/// `rf[sel] <= d` writes one element of a packed array: the array is the
/// target, loaded from the data and the index.
#[test]
fn packed_element_write_targets_the_array() {
    let g = graph("basic");
    let m = &g.modules["basic"];
    let w = assigns(m, "rf");
    assert_eq!(w.len(), 1);
    assert_eq!((w[0].kind, w[0].bits), (AssignKind::Seq, None));
    assert_eq!(w[0].sources, ["d", "en", "sel"]);
    assert_eq!(w[0].conditions, [taken(sig("en"))]);
    assert_eq!(m.registers.iter().find(|r| r.signal == "rf").map(|r| r.clock.as_str()), Some("clk"));
}

#[test]
fn two_level_hierarchy_with_parameters_and_defines() {
    let g = graph("hier");
    assert_eq!(g.top, "top");
    assert_eq!(g.modules.keys().collect::<Vec<_>>(), vec!["leaf", "mid", "top"]);
    check_ids(&g);
    for f in ["rtl/leaf.sv", "rtl/mid.sv", "rtl/top.sv"] {
        assert!(g.files.contains_key(f), "{f} missing from files");
    }

    let top = &g.modules["top"];
    // -G WIDTH=8 reaches the top and, through #(.W(WIDTH)), the children.
    assert_eq!(port_dir(top, "in_a"), (Direction::In, 8));
    let names: Vec<_> = top.instances.iter().map(|i| (i.name.as_str(), i.module.as_str())).collect();
    // `ifdef SECOND_STAGE` holds: -D reached the preprocessor.
    assert_eq!(names, vec![("u_m0", "mid"), ("u_m1", "mid")]);
    assert!(assigns(top, "out_b").is_empty());

    let u0 = top.instance("u_m0").unwrap();
    let conn = |p: &str| u0.connections.iter().find(|c| c.port == p).unwrap_or_else(|| panic!("no {p}"));
    assert_eq!(conn("clk").expr, Some(sig("clk")));
    assert_eq!(conn("x").expr, Some(sig("in_a")));
    assert_eq!(conn("x").sources, vec!["in_a"]);
    assert_eq!(conn("y").expr, Some(sig("out_a")));
    assert_eq!(conn("odd").expr, None);
    assert!(conn("odd").sources.is_empty());
    assert_eq!(u0.source.as_ref().unwrap().line, line_of(&g, "rtl/top.sv", "u_m0"));

    let u1 = top.instance("u_m1").unwrap();
    let x = u1.connections.iter().find(|c| c.port == "x").unwrap();
    assert_eq!(x.expr, Some(bits("out_a", 7, 0)));

    let mid = &g.modules["mid"];
    assert_eq!(mid.signal_width("stage"), Some(8));
    let leaf_inst = mid.instance("u_leaf").unwrap();
    assert_eq!(leaf_inst.module, "leaf");
    let din = leaf_inst.connections.iter().find(|c| c.port == "din").unwrap();
    assert_eq!(din.expr, Some(op(Op::Bxor, vec![sig("x"), sig("stage")])));
    assert_eq!(din.sources, vec!["stage", "x"]);
    let dout = leaf_inst.connections.iter().find(|c| c.port == "dout").unwrap();
    assert_eq!(dout.expr, Some(sig("stage")));
    assert_eq!(assigns(mid, "odd")[0].rhs, op(Op::Redxor, vec![sig("stage")]));

    let leaf = &g.modules["leaf"];
    assert_eq!(port_dir(leaf, "dout"), (Direction::Out, 8));
    let r = leaf.register("dout").unwrap();
    let reset = r.reset.as_ref().unwrap();
    assert_eq!((reset.signal.as_str(), reset.active, reset.kind), ("rst", Level::High, ResetKind::Async));
    // The reset value comes from a macro in an included file.
    let v = reset.value.as_deref().expect("reset value");
    assert_eq!(literal_value(v), Some(3), "{v}");
    let a = assigns(leaf, "dout");
    assert_eq!(a.len(), 2);
    assert_eq!(a[1].conditions, vec![not_taken(sig("rst"))]);
    assert_eq!(a[1].rhs, sig("din"));
}

#[test]
fn interface_ports_are_flattened() {
    let g = graph("iface");
    assert_eq!(g.modules.keys().collect::<Vec<_>>(), vec!["consumer", "producer", "top"]);
    check_ids(&g);

    let top = &g.modules["top"];
    for (s, w) in [("s.clk", 1), ("s.valid", 1), ("s.ready", 1), ("s.data", 8)] {
        assert_eq!(top.signal_width(s), Some(w), "{s}");
    }
    // The interface instance's port connection drives its port signal.
    assert_eq!(assigns(top, "s.clk")[0].rhs, sig("clk"));
    let up = top.instance("u_p").unwrap();
    assert_eq!(up.module, "producer");
    let mut ports: Vec<_> = up.connections.iter().map(|c| c.port.as_str()).collect();
    ports.sort();
    assert_eq!(ports, vec!["clk", "out.data", "out.ready", "out.valid", "rst_n"]);
    let valid = up.connections.iter().find(|c| c.port == "out.valid").unwrap();
    assert_eq!(valid.expr, Some(sig("s.valid")));
    assert_eq!(valid.sources, vec!["s.valid"]);

    let p = &g.modules["producer"];
    assert_eq!(port_dir(p, "out.valid"), (Direction::Out, 1));
    assert_eq!(port_dir(p, "out.data"), (Direction::Out, 8));
    assert_eq!(port_dir(p, "out.ready"), (Direction::In, 1));
    assert_eq!(assigns(p, "out.data")[0].rhs, sig("count"));
    let r = p.register("count").unwrap();
    let reset = r.reset.as_ref().unwrap();
    assert_eq!((reset.signal.as_str(), reset.active, reset.kind), ("rst_n", Level::Low, ResetKind::Async));
    assert_eq!(literal_value(reset.value.as_deref().unwrap()), Some(0));
    let load = assigns(p, "count")[1];
    let handshake = op(Op::And, vec![sig("out.valid"), sig("out.ready")]);
    assert_eq!(load.conditions[1], taken(handshake));
    assert_eq!(load.rhs, op(Op::Add, vec![sig("count"), c("8'd1")]));
    assert_eq!(load.sources, vec!["count", "out.ready", "out.valid", "rst_n"]);

    let cons = &g.modules["consumer"];
    assert_eq!(port_dir(cons, "in.valid"), (Direction::In, 1));
    assert_eq!(port_dir(cons, "in.ready"), (Direction::Out, 1));
    assert_eq!(assigns(cons, "in.ready")[0].rhs, c("1'b1"));
    let r = cons.register("last").unwrap();
    assert!(r.reset.is_none());
    let a = assigns(cons, "last");
    assert_eq!(a[0].conditions, vec![taken(op(Op::And, vec![sig("in.valid"), sig("in.ready")]))]);
    assert_eq!(a[0].rhs, sig("in.data"));
}

#[test]
fn unsupported_constructs_stay_as_opaque() {
    let g = graph("misc");
    let m = &g.modules["misc"];
    check_ids(&g);
    assert_eq!(port_dir(m, "item"), (Direction::Out, 5));
    assert_eq!(port_dir(m, "state"), (Direction::Out, 2));

    // Enum reset value; casez items are opaque conditions with their sources.
    let r = m.register("state").unwrap();
    assert_eq!(literal_value(r.reset.as_ref().unwrap().value.as_deref().unwrap()), Some(0));
    let st = assigns(m, "state");
    assert_eq!(st.len(), 3);
    match &st[1].conditions[1].expr {
        Expr::Opaque { sources, .. } => assert_eq!(sources, &vec!["a".to_string()]),
        other => panic!("casez item should be opaque: {other:?}"),
    }
    assert!(st[1].conditions[1].taken);

    // Packed struct members are bit ranges of the struct.
    let tag = assigns(m, "item").into_iter().find(|a| a.bits == Some([4, 1])).expect("item.tag write");
    assert_eq!(tag.rhs, sig("a"));
    let ok = assigns(m, "item").into_iter().find(|a| a.bits == Some([0, 0])).expect("item.ok write");
    match &ok.rhs {
        Expr::Op { op: Op::Gt, args } => {
            assert!(matches!(&args[0], Expr::Opaque { sources, .. } if sources == &vec!["a".to_string()]));
        }
        other => panic!("{other:?}"),
    }
    assert_eq!(m.register("item").unwrap().clock, "clk");

    // A write with a dynamic index targets the whole memory.
    let w = assigns(m, "mem");
    assert_eq!(w.len(), 1);
    assert_eq!(w[0].bits, None);
    assert!(matches!(&w[0].rhs, Expr::Opaque { .. }));
    assert_eq!(w[0].sources, vec!["a", "addr"]);
    assert_eq!(assigns(m, "rd")[0].rhs, op(Op::Index, vec![sig("mem"), sig("addr")]));

    // Generate loops name their blocks.
    for i in 0..4 {
        let t = format!("g_lane[{i}].t");
        assert_eq!(m.signal_width(&t), Some(1), "{t}");
        let a = assigns(m, &t);
        assert_eq!(a[0].rhs, op(Op::Band, vec![bits("a", i, i), sig("rst_n")]));
        let l = assigns(m, "lanes").into_iter().find(|x| x.bits == Some([i, i])).unwrap();
        assert_eq!(l.rhs, sig(&t));
    }

    // A procedural loop keeps its assignments under an opaque condition.
    let any = assigns(m, "any_set");
    assert_eq!(any.len(), 2);
    assert!(any[1].conditions.iter().any(|c| matches!(c.expr, Expr::Opaque { .. })));
    assert_eq!(any[1].rhs, c("1'b1"));
}

#[test]
fn deterministic_output() {
    let a = serde_json::to_string(&graph("iface")).unwrap();
    let b = serde_json::to_string(&graph("iface")).unwrap();
    assert_eq!(a, b);
}

/// slang's AST nests one level per `else if` and per operator. A design
/// deeper than serde_json's default limit (128) elaborates on a test thread's
/// small stack, keeps every branch, and yields a graph that default
/// serde_json readers (the view bundle) can read back.
#[test]
fn deep_ast_elaborates() {
    const N: usize = 300;
    let dir = tempfile::tempdir().unwrap();
    std::fs::create_dir(dir.path().join("rtl")).unwrap();
    std::fs::write(dir.path().join("circus.toml"), "[design]\nsources = [\"rtl/*.sv\"]\ntop = \"deep\"\n").unwrap();
    let mut sv = String::from(
        "module deep (input logic [15:0] s, input logic [7:0] a, output logic [7:0] y, output logic [7:0] z,\n\
         \x20            output logic [7:0] t);\n  always_comb begin\n",
    );
    for i in 0..N {
        let els = if i == 0 { "" } else { "else " };
        sv.push_str(&format!("    {els}if (s == 16'd{i}) y = a + 8'd{};\n", i % 256));
    }
    sv.push_str("    else y = '0;\n  end\n");
    sv.push_str(&format!("  assign z = {};\n", vec!["a"; N].join(" + ")));
    let tern: String = (0..N).map(|i| format!("s == 16'd{i} ? 8'd{} : ", i % 256)).collect();
    sv.push_str(&format!("  assign t = {tern}a;\nendmodule\n"));
    std::fs::write(dir.path().join("rtl/deep.sv"), sv).unwrap();

    let m = circus_elab::load_manifest(dir.path().join("circus.toml")).unwrap();
    let g = circus_elab::elaborate(&m).unwrap_or_else(|e| panic!("{e}"));
    let deep = &g.modules["deep"];
    check_ids(&g);

    let y = assigns(deep, "y");
    assert_eq!(y.len(), N + 1);
    assert_eq!(y[N].conditions.len(), N);
    assert!(y[N].conditions.iter().all(|c| !c.taken));
    assert_eq!(y[N - 1].rhs, op(Op::Add, vec![sig("a"), c(&format!("8'd{}", (N - 1) % 256))]));

    // A top-level `?:` chain splits into one assignment per arm.
    assert_eq!(assigns(deep, "t").len(), N + 1);

    // A long operator chain keeps its outer operators; the rest is opaque.
    let z = assigns(deep, "z");
    assert_eq!(z.len(), 1);
    assert!(matches!(&z[0].rhs, Expr::Op { op: Op::Add, .. }), "{:?}", z[0].rhs);
    assert_eq!(z[0].sources, vec!["a"]);

    let json = serde_json::to_string(&g).unwrap();
    let back: ImplGraph = serde_json::from_str(&json).expect("default serde_json reads the graph");
    assert_eq!(back.modules["deep"].assignments.len(), deep.assignments.len());
}

/// The spectrum-soc example (procedural loops over automatic variables,
/// interfaces, packages) elaborates, and every `seq` target is a register.
#[test]
fn spectrum_soc_example_elaborates() {
    let path = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../examples/spectrum-soc/circus.toml");
    let m = circus_elab::load_manifest(&path).unwrap();
    let g = circus_elab::elaborate(&m).unwrap_or_else(|e| panic!("elaborating spectrum-soc: {e}"));
    assert_eq!(g.top, "soc");
    // 16 definitions; the pipeline registers come at three widths.
    assert_eq!(g.modules.len(), 18, "{:?}", g.modules.keys());
    let width = |key: &str| g.modules[key].ports.iter().find(|p| p.name == "data_out").map(|p| p.width);
    assert_eq!(
        [width("pipeline_register"), width("pipeline_register(DATA_WIDTH=39)"), width("pipeline_register(DATA_WIDTH=38)")],
        [Some(32), Some(39), Some(38)]
    );
    check_ids(&g);
}

#[test]
fn a_call_lists_the_signals_its_function_reads() {
    let g = graph("func");
    let m = &g.modules["func"];
    // `sel ? mix() : a` is two assignments; the taken side calls `mix()`,
    // which takes no arguments but reads `a` and `b`.
    let y = assigns(m, "y");
    let call = y.iter().find(|a| a.conditions.first().is_some_and(|c| c.taken)).expect("the sel side");
    assert_eq!(call.sources, vec!["a".to_string(), "b".to_string(), "sel".to_string()]);
    assert!(matches!(&call.rhs, Expr::Opaque { sources, .. } if sources == &vec!["a".to_string(), "b".to_string()]), "{:?}", call.rhs);
}

#[test]
fn a_call_does_not_read_what_its_function_writes() {
    let g = graph("func");
    let z = assigns(&g.modules["func"], "z");
    assert_eq!(z.len(), 1);
    assert_eq!(z[0].sources, vec!["b".to_string()], "`shadow` is written by `keep`, not read");
}

#[test]
fn each_parameterization_is_its_own_module() {
    let g = graph("params");
    let insts: Vec<(&str, &str)> = g.modules["params"].instances.iter().map(|i| (i.name.as_str(), i.module.as_str())).collect();
    assert_eq!(insts, [("u_a", "stage"), ("u_wide", "stage(W=39)"), ("u_b", "stage")]);
    let width = |key: &str| g.modules[key].ports.iter().find(|p| p.name == "q").map(|p| p.width);
    assert_eq!((width("stage"), width("stage(W=39)")), (Some(32), Some(39)));
    assert_eq!(g.modules["stage"].definition, None);
    assert_eq!(g.modules["stage(W=39)"].definition.as_deref(), Some("stage"));
    assert_eq!(g.definition("stage(W=39)"), "stage");
    let ids: Vec<&str> = g.modules["stage(W=39)"].assignments.iter().map(|a| a.id.as_str()).collect();
    assert_eq!(ids, ["stage(W=39)#1"]);
}

/// Elaborates one file, `t.sv`, whose top module is `top`.
fn elaborate_text(name: &str, sv: &str) -> ImplGraph {
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("elaborate_{name}"));
    std::fs::create_dir_all(&dir).unwrap();
    std::fs::write(dir.join("t.sv"), sv).unwrap();
    std::fs::write(dir.join("circus.toml"), "[design]\nsources = [\"t.sv\"]\ntop = \"top\"\n").unwrap();
    circus_elab::elaborate(&circus_elab::load_manifest(dir.join("circus.toml")).unwrap()).unwrap_or_else(|e| panic!("{name}: {e}"))
}

/// The key of each instance of `top`.
fn instance_keys(g: &ImplGraph) -> Vec<(&str, &str)> {
    g.modules["top"].instances.iter().map(|i| (i.name.as_str(), i.module.as_str())).collect()
}

/// Bodies that differ only by a type parameter are separate modules; a
/// typedef of the same type is the same parameterization.
#[test]
fn each_type_parameterization_is_its_own_module() {
    let g = elaborate_text(
        "type_params",
        "package p; typedef enum logic [1:0] {A, B} e_t; typedef enum logic [1:0] {C, D} f_t; endpackage
module child #(parameter type T = logic) (input logic a, output logic y);
  if ($bits(T) == 1) assign y = a; else assign y = 1'b0;
endmodule
module top (input logic a, output logic [5:0] y);
  typedef logic [1:0] two_t;
  child #(.T(logic)) u0 (a, y[0]);
  child #(.T(logic [1:0])) u1 (a, y[1]);
  child #(.T(two_t)) u2 (a, y[2]);
  child #(.T(p::e_t)) u3 (a, y[3]);
  child #(.T(p::f_t)) u4 (a, y[4]);
  child u5 (a, y[5]);
endmodule
",
    );
    assert_eq!(
        instance_keys(&g),
        [
            ("u0", "child"),
            ("u1", "child(T=logic[1:0])"),
            ("u2", "child(T=logic[1:0])"),
            ("u3", "child(T=p::e_t)"),
            ("u4", "child(T=p::f_t)"),
            ("u5", "child")
        ]
    );
    let reads = |key: &str| assigns(&g.modules[key], "y")[0].sources.clone();
    assert_eq!(reads("child"), ["a"]);
    assert_eq!(reads("child(T=logic[1:0])"), [""; 0]);
    assert_eq!(g.definition("child(T=logic[1:0])"), "child");
}

/// A module with an interface port has the widths of the interface it is
/// connected to, and a parameter declared in the body counts too.
#[test]
fn interface_widths_and_body_parameters_separate_modules() {
    let g = elaborate_text(
        "iface_params",
        "interface bus #(parameter W = 8) (); logic [W-1:0] d; modport m (output d); endinterface
module child (bus.m b); assign b.d = '1; endmodule
module old (output logic [7:0] y); parameter V = 1; assign y = V; endmodule
module top (output logic [7:0] y, z);
  bus #(8) b0 (); bus #(16) b1 (); bus #(8) b2 ();
  child u0 (b0); child u1 (b1); child u2 (b2);
  old u3 (y); old #(.V(2)) u4 (z);
endmodule
",
    );
    assert_eq!(instance_keys(&g), [("u0", "child"), ("u1", "child(b=bus(W=16))"), ("u2", "child"), ("u3", "old"), ("u4", "old(V=2)")]);
    let width = |key: &str| g.modules[key].ports.iter().find(|p| p.name == "b.d").map(|p| p.width);
    assert_eq!((width("child"), width("child(b=bus(W=16))")), (Some(8), Some(16)));
}

/// The tracer's fixture graph (`circus-core/tests/fixtures/trace_top.json`)
/// says what the elaborator gives for its RTL: registers and assignments.
#[test]
fn trace_fixture_graph_matches_elaboration() {
    let fixtures = Path::new(env!("CARGO_MANIFEST_DIR")).join("../circus-core/tests/fixtures");
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR")).join("trace_top");
    std::fs::create_dir_all(&dir).unwrap();
    std::fs::copy(fixtures.join("trace_top.sv"), dir.join("trace_top.sv")).unwrap();
    std::fs::write(dir.join("circus.toml"), "[design]\nsources = [\"trace_top.sv\"]\ntop = \"trace_top\"\n").unwrap();
    let g = circus_elab::elaborate(&circus_elab::load_manifest(dir.join("circus.toml")).unwrap()).unwrap();
    let fixture: ImplGraph = serde_json::from_str(&std::fs::read_to_string(fixtures.join("trace_top.json")).unwrap()).unwrap();
    let (got, want) = (&g.modules["trace_top"], &fixture.modules["trace_top"]);
    let reg = |r: &circus_core::graph::Register| (r.signal.clone(), r.clock.clone(), r.edge, r.reset.clone());
    assert_eq!(got.registers.iter().map(reg).collect::<Vec<_>>(), want.registers.iter().map(reg).collect::<Vec<_>>());
    // Guard sources are compared by `guard_sources`; the fixture leaves them out.
    let guards = |a: &Assignment| a.conditions.iter().map(|c| (c.expr.clone(), c.taken)).collect::<Vec<_>>();
    let key = |a: &Assignment| (a.target.clone(), a.reset, guards(a), a.rhs.clone());
    assert_eq!(got.assignments.iter().map(key).collect::<Vec<_>>(), want.assignments.iter().map(key).collect::<Vec<_>>());
}

#[test]
fn signedness_is_recorded() {
    let g = graph("func");
    let m = &g.modules["func"];
    assert!(m.signal_signed("sd"));
    assert!(!m.signal_signed("a"));
}
