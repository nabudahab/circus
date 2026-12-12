//! Tracer tests on `fixtures/trace_top.*`: the RTL (`trace_top.sv`), its
//! implementation graph (`trace_top.json`) and a run of `tb_trace`
//! (`trace_top.vcd`, which leaves out `ghost` on purpose).
//!
//! Timeline (ns): clk rises at 5, 15, 25, ...; rst_n falls at 2 and rises at
//! 12; en=1 and a=0x10 at 18; en=0, sel=1 at 28; sel=2, b=0x07 at 38; sel=3,
//! en=1 at 42; en=x at 48.

use circus_core::graph::{Direction, ImplGraph, Level, ResetKind};
use circus_core::trace::{self, Element, InputValue, TraceStep};
use circus_core::waves::Waves;

const SCOPE: &str = "tb_trace.dut";

fn fixture(name: &str) -> Vec<u8> {
    let path = format!("{}/tests/fixtures/{name}", env!("CARGO_MANIFEST_DIR"));
    std::fs::read(&path).unwrap_or_else(|e| panic!("{path}: {e}"))
}

fn setup() -> (ImplGraph, Waves) {
    let graph: ImplGraph = serde_json::from_slice(&fixture("trace_top.json")).expect("graph parses");
    let waves = Waves::open(fixture("trace_top.vcd")).expect("waveform opens");
    (graph, waves)
}

fn step(path: &str, time: u64) -> TraceStep {
    let (graph, mut waves) = setup();
    trace::trace(&graph, &mut waves, SCOPE, &format!("trace_top.{path}"), time).expect("trace runs")
}

fn inputs(s: &TraceStep) -> Vec<(String, u64, String)> {
    s.inputs
        .iter()
        .map(|InputValue { path, time, value }| (path.trim_start_matches("trace_top.").to_string(), *time, value.clone()))
        .collect()
}

fn input(p: &str, t: u64, v: &str) -> (String, u64, String) {
    (p.to_string(), t, v.to_string())
}

fn branch(s: &TraceStep) -> Vec<(String, String, bool)> {
    s.branch.iter().map(|b| (b.expr.clone(), b.value.clone(), b.taken)).collect()
}

fn has_note(s: &TraceStep, part: &str) -> bool {
    s.notes.iter().any(|n| n.contains(part))
}

#[test]
fn waveform_basics() {
    let (graph, mut waves) = setup();
    assert_eq!(waves.timescale().as_deref(), Some("1ns"));
    assert_eq!(waves.start(), 0);
    assert_eq!(waves.value_at("tb_trace.dut.q", 30).unwrap().display(), "0x2a");
    assert_eq!(waves.value_at("tb_trace.dut.q", 1).unwrap().display(), "x");
    assert_eq!(waves.value_at("tb_trace.dut.en", 50).unwrap().display(), "x");
    assert_eq!(waves.value_before("tb_trace.dut.q", 25).unwrap().display(), "0x0");
    assert_eq!(waves.width("tb_trace.dut.sel"), Some(2));
    assert!(waves.value_at("tb_trace.dut.ghost", 30).unwrap_err().starts_with("no data"));
    assert_eq!(waves.edges("tb_trace.dut.clk", 0, 30, circus_core::graph::Edge::Pos).unwrap(), vec![5, 15, 25]);
    assert_eq!(waves.edges("tb_trace.dut.clk", 15, 40, circus_core::graph::Edge::Neg).unwrap(), vec![20, 30, 40]);
    assert_eq!(waves.edges("tb_trace.dut.rst_n", 0, 60, circus_core::graph::Edge::Neg).unwrap(), vec![2]);

    let choice = trace::derive_scope(&graph, &waves).unwrap();
    assert_eq!(choice.scope.as_deref(), Some(SCOPE));
    assert_eq!(choice.candidates, vec!["tb_trace.dut".to_string(), "tb_trace".to_string()]);

    let clocks = trace::clocks(&graph).unwrap();
    assert_eq!(clocks.len(), 1);
    assert_eq!(clocks[0].path, "trace_top.clk");
    assert!(clocks[0].pos && !clocks[0].neg);
}

#[test]
fn ambiguous_scope_lists_candidates() {
    let waves = Waves::open(fixture("two_duts.vcd")).unwrap();
    let choice = waves.derive_scope("trace_inv", &[("i", 8), ("o", 8)], &["i", "o"]);
    assert_eq!(choice.scope, None);
    assert_eq!(choice.candidates, vec!["tb.dut0".to_string(), "tb.dut1".to_string()]);
}

/// The only scope with the top's port names records one of them with another
/// width: it is offered, never chosen.
#[test]
fn a_scope_of_another_width_is_not_chosen() {
    let vcd = |w: u32| {
        format!(
            "$scope module other $end\n$var wire {w} ! a $end\n$var wire 1 # y $end\n$upscope $end\n$enddefinitions $end\n#0\nb0 !\n0#\n"
        )
    };
    let ports = [("a", 8), ("y", 1)];
    let choice = Waves::open(vcd(1).into_bytes()).unwrap().derive_scope("top", &ports, &["a", "y"]);
    assert_eq!((choice.scope, choice.candidates), (None, vec!["other".to_string()]));
    assert_eq!(choice.conflicts, ["other.a is recorded with 1 bit, the design declares 8 bits"]);
    let choice = Waves::open(vcd(8).into_bytes()).unwrap().derive_scope("top", &ports, &["a", "y"]);
    assert_eq!((choice.scope.as_deref(), choice.conflicts.len()), (Some("other"), 0));
}

#[test]
fn comb_chain() {
    let s = step("dbl", 30);
    assert_eq!(s.element, Element::Comb);
    assert_eq!(s.value, "0x2a");
    assert_eq!(s.module, "trace_top");
    assert_eq!(s.instance, "trace_top");
    assert_eq!(s.assignment.as_deref(), Some("trace_top#2"));
    assert_eq!(s.source.as_ref().map(|s| s.line), Some(15));
    assert_eq!(inputs(&s), vec![input("sum", 30, "0x15")]);
    assert!(s.notes.is_empty(), "{:?}", s.notes);

    let s = step("sum", 30);
    assert_eq!(s.assignment.as_deref(), Some("trace_top#1"));
    assert_eq!(inputs(&s), vec![input("a", 30, "0x10"), input("b", 30, "0x5")]);
    assert!(s.notes.is_empty(), "{:?}", s.notes);
}

#[test]
fn register_with_enable_names_the_loading_edge() {
    // The edge at 35 has en=0 and holds; the value came from the edge at 25.
    for t in [30, 40] {
        let s = step("q", t);
        assert_eq!(s.element, Element::Register);
        assert_eq!(s.value, "0x2a");
        assert_eq!(s.assignment.as_deref(), Some("trace_top#4"));
        assert_eq!(s.source.as_ref().map(|s| s.line), Some(19));
        let load = s.load.as_ref().expect("load");
        assert_eq!(load.edge_time, 25);
        assert_eq!(load.enable.as_deref(), Some("0x1"));
        assert!(!load.reset);
        // Inputs are valued just before the edge.
        assert_eq!(inputs(&s), vec![input("dbl", 24, "0x2a"), input("en", 24, "0x1"), input("rst_n", 24, "0x1")]);
        assert_eq!(branch(&s), vec![("!rst_n".into(), "0x0".into(), false), ("en".into(), "0x1".into(), true)]);
        let r = s.reset.as_ref().expect("reset");
        assert_eq!((r.signal.as_str(), r.value.as_str()), ("trace_top.rst_n", "0x1"));
        assert_eq!((r.active, r.kind, r.reset_value.as_deref()), (Level::Low, ResetKind::Async, Some("8'h0")));
        // At 40 the register held at the edge at 35: en was low.
        if t == 30 {
            assert!(s.held.is_none());
            assert!(s.notes.is_empty(), "{:?}", s.notes);
        } else {
            let h = s.held.as_ref().expect("held");
            assert_eq!(h.edge_time, 35);
            assert_eq!(
                h.branch.iter().map(|b| (b.expr.as_str(), b.value.as_str())).collect::<Vec<_>>(),
                vec![("!rst_n", "0x0"), ("en", "0x0")]
            );
            assert_eq!(
                h.inputs.iter().map(|i| (i.path.as_str(), i.time, i.value.as_str())).collect::<Vec<_>>(),
                vec![("trace_top.en", 34, "0x0"), ("trace_top.rst_n", 34, "0x1")]
            );
            assert_eq!(s.notes, vec!["held at 35: no assignment to `q` applied; it last loaded at 25"]);
        }
    }
}

#[test]
fn async_active_low_reset() {
    // Loaded by the reset assertion at 2.
    let s = step("q", 3);
    assert_eq!(s.value, "0x0");
    assert_eq!(s.assignment.as_deref(), Some("trace_top#3"));
    let load = s.load.as_ref().unwrap();
    assert_eq!((load.edge_time, load.reset, load.enable.as_deref()), (2, true, None));
    assert_eq!(s.reset.as_ref().unwrap().value, "0x0");
    assert!(has_note(&s, "loaded when asynchronous reset `trace_top.rst_n` was asserted at 2"), "{:?}", s.notes);
    assert!(!has_note(&s, "inactive level"), "{:?}", s.notes);

    // Held in reset: the clock edge at 5 takes the reset branch.
    let s = step("q", 8);
    let load = s.load.as_ref().unwrap();
    assert_eq!((load.edge_time, load.reset), (5, true));
    assert_eq!(branch(&s), vec![("!rst_n".into(), "0x1".into(), true)]);
    assert_eq!(s.reset.as_ref().unwrap().value, "0x0");
    assert!(s.notes.is_empty(), "{:?}", s.notes);
}

#[test]
fn mis_polarized_reset_shows_the_wrong_branch() {
    // `if (rst_n) qb <= 0`: the reset branch applies at every edge while rst_n is high.
    let s = step("qb", 30);
    assert_eq!(s.value, "0x0");
    assert_eq!(s.assignment.as_deref(), Some("trace_top#5"));
    let load = s.load.as_ref().unwrap();
    assert_eq!((load.edge_time, load.reset), (25, true));
    assert_eq!(branch(&s), vec![("rst_n".into(), "0x1".into(), true)]);
    assert_eq!(s.reset.as_ref().unwrap().value, "0x1");
    assert!(has_note(&s, "the reset branch applied while `trace_top.rst_n` was 0x1, its inactive level (active low)"), "{:?}", s.notes);

    // Asserting rst_n runs the block, which takes the data branch.
    let s = step("qb", 3);
    assert_eq!(s.value, "0x3");
    assert_eq!(s.assignment.as_deref(), Some("trace_top#6"));
    let load = s.load.as_ref().unwrap();
    assert_eq!((load.edge_time, load.reset), (2, false));
    assert_eq!(inputs(&s), vec![input("a", 2, "0x3"), input("rst_n", 2, "0x0")]);
    assert!(has_note(&s, "took a non-reset branch"), "{:?}", s.notes);
}

#[test]
fn case_and_if_branch_selection() {
    let s = step("m", 30);
    assert_eq!((s.value.as_str(), s.assignment.as_deref()), ("0x5", Some("trace_top#11")));
    // A case item holds when no earlier item matched (`===`, first match wins).
    assert_eq!(branch(&s), vec![("sel === 2'd0".into(), "0x0".into(), false), ("sel === 2'd1".into(), "0x1".into(), true)]);
    assert_eq!(inputs(&s), vec![input("b", 30, "0x5"), input("sel", 30, "0x1")]);

    let s = step("m", 40);
    assert_eq!((s.value.as_str(), s.assignment.as_deref()), ("0x2a", Some("trace_top#13")));
    assert_eq!(s.source.as_ref().map(|s| s.line), Some(35));
    assert_eq!(branch(&s), vec![("(sel === 2'd0) || (sel === 2'd1)".into(), "0x0".into(), false), ("en".into(), "0x0".into(), false)]);
    assert_eq!(inputs(&s), vec![input("en", 40, "0x0"), input("q", 40, "0x2a"), input("sel", 40, "0x2")]);

    let s = step("m", 44);
    assert_eq!((s.value.as_str(), s.assignment.as_deref()), ("0x17", Some("trace_top#12")));
    assert!(s.notes.is_empty(), "{:?}", s.notes);
}

#[test]
fn x_is_followed_to_the_register_it_came_from() {
    let s = step("xo", 12);
    assert_eq!((s.element, s.value.as_str()), (Element::Comb, "x"));
    assert_eq!(inputs(&s), vec![input("xr", 12, "x")]);
    assert!(s.notes.is_empty(), "{:?}", s.notes);

    let s = step("xr", 12);
    assert_eq!((s.element, s.value.as_str()), (Element::Register, "x"));
    assert!(s.load.is_none());
    assert!(s.assignment.is_none());
    assert_eq!(s.source.as_ref().map(|s| s.line), Some(25));
    assert!(has_note(&s, "holds the value recorded when the waveform starts at 0"), "{:?}", s.notes);
}

#[test]
fn x_condition_lists_candidates() {
    let s = step("m", 50);
    assert_eq!(s.value, "0x2e");
    assert_eq!(s.assignment, None);
    assert!(has_note(&s, "condition `en` is x"), "{:?}", s.notes);
    assert!(has_note(&s, "no single assignment is certain; candidates: "), "{:?}", s.notes);
    assert!(has_note(&s, "trace_top#12") && has_note(&s, "trace_top#13"), "{:?}", s.notes);
    let names: Vec<String> = inputs(&s).into_iter().map(|i| i.0).collect();
    assert_eq!(names, vec!["en", "q", "sel", "sum"]);

    // The edge at 55 samples en=x: whether it loaded q is unknown.
    let s = step("q", 58);
    assert_eq!(s.assignment, None);
    // An edge that may not have loaded it is a candidate, never `load`.
    assert!(s.load.is_none());
    let events: Vec<_> = s.load_candidates.iter().map(|c| (c.event.as_str(), c.signal.as_deref(), c.edge_time)).collect();
    assert_eq!(events, [("posedge clk", Some("trace_top.clk"), Some(55))]);
    assert!(has_note(&s, "condition `en` is x"), "{:?}", s.notes);
    assert!(has_note(&s, "`trace_top.q` last changed at 45"), "{:?}", s.notes);
}

#[test]
fn port_crossings_both_ways() {
    // Parent signal driven by a child output.
    let s = step("y", 30);
    assert_eq!((s.element, s.value.as_str()), (Element::Port, "0xfa"));
    assert_eq!(inputs(&s), vec![input("u_inv.o", 30, "0xfa")]);
    assert_eq!(s.source.as_ref().map(|s| s.line), Some(41));

    // Inside the child.
    let s = step("u_inv.o", 30);
    assert_eq!((s.element, s.module.as_str(), s.instance.as_str()), (Element::Comb, "trace_inv", "trace_top.u_inv"));
    assert_eq!(s.assignment.as_deref(), Some("trace_inv#1"));
    assert_eq!(inputs(&s), vec![input("u_inv.i", 30, "0x5")]);

    // Child input driven by the parent.
    let s = step("u_inv.i", 30);
    assert_eq!((s.element, s.value.as_str()), (Element::Port, "0x5"));
    assert_eq!(inputs(&s), vec![input("m", 30, "0x5")]);
}

#[test]
fn top_input_ends_the_trace() {
    let (graph, _) = setup();
    assert!(graph.modules["trace_top"].ports.iter().any(|p| p.name == "a" && p.dir == Direction::In));
    let s = step("a", 30);
    assert_eq!((s.element, s.value.as_str()), (Element::Input, "0x10"));
    assert!(s.inputs.is_empty());
    assert_eq!(s.source.as_ref().map(|s| s.line), Some(8));
    // No assignment: the JSON leaves the key out rather than writing null.
    let json = serde_json::to_value(&s).unwrap();
    assert!(json.get("assignment").is_none(), "{json}");
}

#[test]
fn missing_signal_is_no_data() {
    let s = step("ghost", 30);
    assert_eq!((s.element, s.value.as_str()), (Element::Comb, "no-data"));
    assert_eq!(s.assignment.as_deref(), Some("trace_top#14"));
    assert_eq!(inputs(&s), vec![input("q", 30, "0x2a")]);
    assert!(has_note(&s, "no data: the waveform has no signal `tb_trace.dut.ghost`"), "{:?}", s.notes);
}

#[test]
fn rejects_unknown_paths() {
    let (graph, mut waves) = setup();
    for bad in ["trace_top.nope", "other.q", "trace_top.u_x.q", "q"] {
        assert!(trace::trace(&graph, &mut waves, SCOPE, bad, 30).is_err(), "{bad}");
    }
}

#[test]
fn deterministic() {
    let (graph, mut waves) = setup();
    for path in ["q", "qb", "m", "y", "ghost", "xr"] {
        let p = format!("trace_top.{path}");
        let a = serde_json::to_string(&trace::trace(&graph, &mut waves, SCOPE, &p, 50).unwrap()).unwrap();
        let b = serde_json::to_string(&trace::trace(&graph, &mut waves, SCOPE, &p, 50).unwrap()).unwrap();
        assert_eq!(a, b);
    }
}

#[test]
fn one_element_array_reads_as_its_element() {
    let vcd = "$timescale 1ns $end\n$scope module top $end\n\
               $var wire 4 ! one[0] [3:0] $end\n\
               $var wire 4 \" two[0] [3:0] $end\n$var wire 4 # two[1] [3:0] $end\n\
               $var wire 4 $ neg[-1] [3:0] $end\n$var wire 4 % neg[0] [3:0] $end\n\
               $var wire 4 & high[3] [3:0] $end\n\
               $upscope $end\n$enddefinitions $end\n#0\nb1010 !\nb1 \"\nb10 #\nb1 $\nb10 %\nb111 &\n";
    let mut waves = Waves::open(vcd.as_bytes().to_vec()).expect("waveform opens");
    assert_eq!(waves.value_at("top.one", 0).unwrap().display(), "0xa");
    assert!(!waves.has_signal("top.two"), "a two-element array has no single value");
    assert!(!waves.has_signal("top.neg"), "a two-element array has no single value");
    assert_eq!(waves.value_at("top.high", 0).unwrap().display(), "0x7");
}

#[test]
fn signed_comparison_picks_the_branch_the_simulator_took() {
    // y = (d < 0) ? via if/else, with d signed: d = -1 takes the if side.
    let graph: ImplGraph = serde_json::from_value(serde_json::json!({
        "schema": "circus-impl-graph/2", "top": "t", "files": {},
        "modules": { "t": {
            "source": null,
            "ports": [
                { "name": "d", "dir": "in", "width": 8, "signed": true, "source": null },
                { "name": "y", "dir": "out", "width": 1, "source": null }
            ],
            "assignments": [
                { "id": "t#1", "target": "y", "bits": null, "kind": "comb", "reset": false, "sources": ["d"],
                  "conditions": [ { "expr": { "op": "lt", "args": [ { "sig": "d" }, { "const": "0" } ] }, "taken": true } ],
                  "rhs": { "const": "1'b1" }, "source": null, "text": "y = 1'b1;" },
                { "id": "t#2", "target": "y", "bits": null, "kind": "comb", "reset": false, "sources": ["d"],
                  "conditions": [ { "expr": { "op": "lt", "args": [ { "sig": "d" }, { "const": "0" } ] }, "taken": false } ],
                  "rhs": { "const": "1'b0" }, "source": null, "text": "y = 1'b0;" }
            ]
        } }
    }))
    .unwrap();
    let vcd = "$timescale 1ns $end\n$scope module tb $end\n$scope module dut $end\n\
               $var wire 8 ! d [7:0] $end\n$var wire 1 \" y $end\n\
               $upscope $end\n$upscope $end\n$enddefinitions $end\n#0\nb11111111 !\n1\"\n";
    let mut waves = Waves::open(vcd.as_bytes().to_vec()).unwrap();
    let s = trace::trace(&graph, &mut waves, "tb.dut", "t.y", 0).unwrap();
    assert_eq!(s.assignment.as_deref(), Some("t#1"), "{s:#?}");
}

#[test]
fn width_mismatch_is_reported_never_padded() {
    // y = d with d declared 8 bits; the waveform records d with 4 bits.
    let graph: ImplGraph = serde_json::from_value(serde_json::json!({
        "schema": "circus-impl-graph/2", "top": "t", "files": {},
        "modules": { "t": {
            "source": null,
            "ports": [
                { "name": "d", "dir": "in", "width": 8, "source": null },
                { "name": "y", "dir": "out", "width": 8, "source": null }
            ],
            "assignments": [
                { "id": "t#1", "target": "y", "bits": null, "kind": "comb", "reset": false, "sources": ["d"],
                  "conditions": [], "rhs": { "sig": "d" }, "source": null, "text": "y = d;" }
            ]
        } }
    }))
    .unwrap();
    let vcd = |dw: u32| {
        format!(
            "$timescale 1ns $end\n$scope module tb $end\n$scope module dut $end\n\
             $var wire {dw} ! d [{}:0] $end\n$var wire 8 \" y [7:0] $end\n\
             $upscope $end\n$upscope $end\n$enddefinitions $end\n#0\nb101 !\nb101 \"\n",
            dw - 1
        )
    };
    // Matching widths: no note, the rhs agrees.
    let mut waves = Waves::open(vcd(8).into_bytes()).unwrap();
    let s = trace::trace(&graph, &mut waves, "tb.dut", "t.y", 0).unwrap();
    assert!(!has_note(&s, "width mismatch"), "{s:#?}");
    assert!(!has_note(&s, "rhs not evaluated"), "{s:#?}");
    // The mistake: d recorded with 4 bits. Reported, shown as recorded, not evaluated.
    let mut waves = Waves::open(vcd(4).into_bytes()).unwrap();
    let s = trace::trace(&graph, &mut waves, "tb.dut", "t.y", 0).unwrap();
    assert!(has_note(&s, "width mismatch: the waveform records `tb.dut.d` with 4 bits; the design declares 8"), "{s:#?}");
    assert!(has_note(&s, "rhs not evaluated: width mismatch"), "{s:#?}");
    assert_eq!(s.inputs.iter().find(|i| i.path == "t.d").map(|i| i.value.as_str()), Some("0x5"), "{s:#?}");
}

/// `assign y = g[0][0] ? a : g[0][1] ? b : c;` over `logic [1:0][2:0] g`,
/// as the elaborator writes it: each element select is a bit range of `g`.
const PACKED_GRAPH: &str = r#"{"schema": "circus-impl-graph/2", "top": "pk", "files": {}, "modules": {"pk": {
  "ports": [
    {"name": "g", "dir": "in", "width": 6}, {"name": "a", "dir": "in", "width": 4},
    {"name": "b", "dir": "in", "width": 4}, {"name": "c", "dir": "in", "width": 4},
    {"name": "y", "dir": "out", "width": 4}],
  "signals": [], "registers": [], "instances": [],
  "assignments": [
    {"id": "pk#1", "target": "y", "kind": "comb", "rhs": {"sig": "a"}, "sources": ["a", "g"], "text": "y = a",
     "conditions": [{"expr": {"sig": "g", "bits": [0, 0]}, "taken": true}]},
    {"id": "pk#2", "target": "y", "kind": "comb", "rhs": {"sig": "b"}, "sources": ["b", "g"], "text": "y = b",
     "conditions": [{"expr": {"sig": "g", "bits": [0, 0]}, "taken": false}, {"expr": {"sig": "g", "bits": [1, 1]}, "taken": true}]},
    {"id": "pk#3", "target": "y", "kind": "comb", "rhs": {"sig": "c"}, "sources": ["c", "g"], "text": "y = c",
     "conditions": [{"expr": {"sig": "g", "bits": [0, 0]}, "taken": false}, {"expr": {"sig": "g", "bits": [1, 1]}, "taken": false}]}]
}}}"#;

const PACKED_VCD: &str = "$timescale 1ns $end
$scope module tb $end
$scope module dut $end
$var wire 6 G g [5:0] $end
$var wire 4 A a [3:0] $end
$var wire 4 B b [3:0] $end
$var wire 4 C c [3:0] $end
$var wire 4 Y y [3:0] $end
$upscope $end
$upscope $end
$enddefinitions $end
#0
b100001 G
b1 A
b10 B
b11 C
b1 Y
#10
b100010 G
b10 Y
#20
b100000 G
b11 Y
#30
b10000x G
bx Y
";

#[test]
fn packed_array_element_picks_the_taken_arm() {
    let graph: ImplGraph = serde_json::from_str(PACKED_GRAPH).expect("graph parses");
    let mut waves = Waves::open(PACKED_VCD.as_bytes().to_vec()).expect("waveform opens");
    let mut at = |t: u64| trace::trace(&graph, &mut waves, "tb.dut", "pk.y", t).expect("trace runs");
    // g[0][0] = 1: the first arm.
    assert_eq!(at(5).assignment.as_deref(), Some("pk#1"));
    // g[0][0] = 0, g[0][1] = 1: the second arm.
    let s = at(15);
    assert_eq!(s.assignment.as_deref(), Some("pk#2"));
    assert!(s.candidates.is_empty());
    // Both 0: the last arm.
    assert_eq!(at(25).assignment.as_deref(), Some("pk#3"));
    // g[0][0] = x: which arm applied is unknown.
    let s = at(35);
    assert_eq!(s.assignment, None);
    assert!(!s.candidates.is_empty(), "{s:?}");
}
