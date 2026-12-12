//! Small designs elaborated with slang (it must be on PATH) and traced on
//! hand-written waveforms. Each test is a construct where a trace step could
//! name a wrong cause; it asserts the step names the right one or says that
//! no single cause is known, with every candidate.

use circus_core::graph::ImplGraph;
use circus_core::trace::{self, Element, TraceStep, Unresolved};
use circus_core::waves::Waves;
use std::path::Path;

/// Elaborates `sv`, whose top module is `t`.
fn elaborate(name: &str, sv: &str) -> ImplGraph {
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("trace_rtl_{name}"));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    std::fs::write(dir.join("t.sv"), sv).unwrap();
    std::fs::write(dir.join("circus.toml"), "[design]\nsources = [\"t.sv\"]\ntop = \"t\"\n").unwrap();
    let m = circus_elab::load_manifest(dir.join("circus.toml")).unwrap();
    circus_elab::elaborate(&m).unwrap_or_else(|e| panic!("{name}: {e}"))
}

/// A VCD of `vars` (name, width) under `tb.dut`, with value changes
/// (time, name, value: binary digits, most significant first).
fn vcd(vars: &[(&str, u32)], changes: &[(u64, &str, &str)]) -> Waves {
    let id = |i: usize| char::from(b'!' + i as u8).to_string();
    let mut s = String::from("$timescale 1ns $end\n$scope module tb $end\n$scope module dut $end\n");
    for (i, (n, w)) in vars.iter().enumerate() {
        s.push_str(&format!("$var wire {w} {} {n} $end\n", id(i)));
    }
    s.push_str("$upscope $end\n$upscope $end\n$enddefinitions $end\n");
    let mut times: Vec<u64> = changes.iter().map(|c| c.0).collect();
    times.sort();
    times.dedup();
    for t in times {
        s.push_str(&format!("#{t}\n"));
        for (_, n, v) in changes.iter().filter(|c| c.0 == t) {
            let i = vars.iter().position(|(m, _)| m == n).unwrap_or_else(|| panic!("no var {n}"));
            if vars[i].1 == 1 {
                s.push_str(&format!("{v}{}\n", id(i)));
            } else {
                s.push_str(&format!("b{v} {}\n", id(i)));
            }
        }
    }
    Waves::open(s.into_bytes()).unwrap()
}

fn step(g: &ImplGraph, w: &mut Waves, signal: &str, time: u64) -> TraceStep {
    trace::trace(g, w, "tb.dut", &format!("t.{signal}"), time).unwrap()
}

fn line(g: &ImplGraph, needle: &str) -> u32 {
    let text = &g.files["t.sv"];
    text.lines().position(|l| l.contains(needle)).unwrap_or_else(|| panic!("no line with {needle}")) as u32 + 1
}

fn cand_lines(s: &TraceStep) -> Vec<u32> {
    s.candidates.iter().map(|c| c.source.as_ref().unwrap().line).collect()
}

fn input_names(s: &TraceStep) -> Vec<&str> {
    s.inputs.iter().map(|i| i.path.trim_start_matches("t.")).collect()
}

/// `y[0] <= a; y[1] <= b;` loads two parts at one edge: both are named.
#[test]
fn register_written_in_parts_names_every_part() {
    let g = elaborate(
        "lanes",
        "module t (input logic clk, a, b, output logic [1:0] y, output logic [1:0] z);
  always_ff @(posedge clk) begin
    y[0] <= a;
    y[1] <= b;
  end
  always_ff @(posedge clk) z <= {b, a};
endmodule
",
    );
    let mut w = vcd(
        &[("clk", 1), ("a", 1), ("b", 1), ("y", 2), ("z", 2)],
        &[
            (0, "clk", "0"),
            (0, "a", "1"),
            (0, "b", "1"),
            (0, "y", "00"),
            (0, "z", "00"),
            (5, "clk", "1"),
            (5, "y", "11"),
            (5, "z", "11"),
            (10, "clk", "0"),
        ],
    );
    let s = step(&g, &mut w, "y", 8);
    assert_eq!(s.element, Element::Register);
    assert_eq!(s.unresolved, Some(Unresolved::Parts), "{s:#?}");
    assert_eq!(s.assignment, None);
    assert_eq!(cand_lines(&s), vec![line(&g, "y[0] <= a"), line(&g, "y[1] <= b")]);
    assert_eq!(s.candidates.iter().map(|c| c.bits).collect::<Vec<_>>(), vec![Some([0, 0]), Some([1, 1])]);
    assert_eq!(input_names(&s), ["a", "b"]);
    assert_eq!(s.load.as_ref().unwrap().edge_time, 5);
    // The whole-word write is one cause.
    let s = step(&g, &mut w, "z", 8);
    assert_eq!((s.unresolved, s.source.as_ref().unwrap().line), (None, line(&g, "z <= {b, a}")));
    assert!(s.assignment.is_some());
}

/// Two clocked processes write one variable: which one loaded it is not traced.
#[test]
fn two_clocked_processes_are_not_run() {
    let g = elaborate(
        "two_clocks",
        "module t (input logic c1, c2, d1, d2, output logic q, output logic r);
  always @(posedge c1) q <= d1;
  always @(posedge c2) q <= d2;
  always @(posedge c1) r <= d1;
endmodule
",
    );
    let mut w = vcd(
        &[("c1", 1), ("c2", 1), ("d1", 1), ("d2", 1), ("q", 1), ("r", 1)],
        &[
            (0, "c1", "0"),
            (0, "c2", "0"),
            (0, "d1", "1"),
            (0, "d2", "1"),
            (0, "q", "0"),
            (0, "r", "0"),
            (5, "c1", "1"),
            (5, "q", "1"),
            (5, "r", "1"),
            (10, "c2", "1"),
        ],
    );
    let s = step(&g, &mut w, "q", 15);
    assert_eq!((s.element, s.unresolved), (Element::Register, Some(Unresolved::NotRun)), "{s:#?}");
    assert_eq!(s.assignment, None);
    assert!(s.load.is_none());
    assert_eq!(cand_lines(&s), vec![line(&g, "q <= d1"), line(&g, "q <= d2")]);
    assert!(s.notes.iter().any(|n| n.contains("written by 2 clocked processes")), "{:?}", s.notes);
    // One process: an ordinary register step.
    let s = step(&g, &mut w, "r", 15);
    assert_eq!((s.unresolved, s.load.as_ref().map(|l| l.edge_time)), (None, Some(5)));
}

/// An index outside a packed array reads x; it does not wrap round to an
/// element that exists.
#[test]
fn an_out_of_range_packed_index_selects_nothing() {
    let g = elaborate(
        "packed_wrap",
        "module t (input logic [1:0][1:0] g, input logic [31:0] i, input logic a, b, output logic y,
          input logic [7:0] h, input logic signed [2:0] j, output logic z);
  always_comb begin
    if (g[i] == 2'b11) y = a;
    else y = b;
  end
  assign z = h[j] ? a : b;
endmodule
",
    );
    let vars = [("g", 4), ("i", 32), ("a", 1), ("b", 1), ("y", 1), ("h", 8), ("j", 3), ("z", 1)];
    let trace = |q: &str, i: &str, j: &str| {
        let mut changes = vec![(0, "g", "0011"), (0, "i", i), (0, "a", "1"), (0, "b", "1"), (0, "y", "1")];
        changes.extend([(0, "h", "10000100"), (0, "j", j), (0, "z", "1")]);
        step(&g, &mut vcd(&vars, &changes), q, 5)
    };
    let at = |i: &str| trace("y", i, "000");
    let s = at("0");
    assert_eq!((s.unresolved, input_names(&s)), (None, vec!["a", "g", "i"]), "{s:#?}");
    let s = at("1");
    assert_eq!((s.unresolved, input_names(&s)), (None, vec!["b", "g", "i"]), "{s:#?}");
    let s = at("10000000000000000000000000000000");
    assert_eq!((s.unresolved, s.assignment.is_none()), (Some(Unresolved::Ambiguous), true), "{s:#?}");
    // A signed 3-bit -1 is not bit 7.
    let s = trace("z", "0", "010");
    assert_eq!((s.unresolved, input_names(&s)), (None, vec!["a", "h", "j"]), "{s:#?}");
    let s = trace("z", "0", "111");
    assert_eq!(s.unresolved, Some(Unresolved::Ambiguous), "{s:#?}");
}

/// The events that may have loaded a register: text and latest time.
fn events(s: &TraceStep) -> Vec<(&str, Option<u64>)> {
    s.load_candidates.iter().map(|c| (c.event.as_str(), c.edge_time)).collect()
}

/// One block run by two clocks: the latest load is not the first clock's, so
/// the step claims no load and names each event.
#[test]
fn one_process_on_two_clocks_is_not_run() {
    let g = elaborate(
        "two_events",
        "module t (input logic c1, c2, a, b, en, input logic [1:0] ck, output logic y, s, w, z);
  always @(posedge c1 or posedge c2)
    if (en) y <= a;
    else y <= b;
  always @(posedge ck[0] or posedge ck[1])
    if (en) s <= a;
    else s <= b;
  always @(posedge c1 iff en) w <= a;
  always @(posedge c1)
    if (en) z <= a;
    else z <= b;
endmodule
",
    );
    let vars = [("c1", 1), ("c2", 1), ("a", 1), ("b", 1), ("en", 1), ("ck", 2), ("y", 1), ("s", 1), ("w", 1), ("z", 1)];
    // en rises between the edge of c1 at 5 and the edge of c2 at 15; a and b are equal.
    let mut changes: Vec<(u64, &str, &str)> =
        vec![(0, "c1", "0"), (0, "c2", "0"), (0, "a", "1"), (0, "b", "1"), (0, "en", "0"), (0, "ck", "00")];
    changes.extend(["y", "s", "w", "z"].map(|q| (0, q, "x")));
    changes.extend([(5, "c1", "1"), (5, "ck", "01"), (5, "y", "1"), (5, "s", "1"), (5, "z", "1"), (10, "en", "1")]);
    changes.extend([(15, "c2", "1"), (15, "ck", "11")]);
    let mut waves = vcd(&vars, &changes);
    let s = step(&g, &mut waves, "y", 20);
    assert_eq!((s.element, s.unresolved), (Element::Register, Some(Unresolved::NotRun)), "{s:#?}");
    assert!(s.load.is_none() && s.assignment.is_none() && s.inputs.is_empty(), "{s:#?}");
    assert_eq!(events(&s), [("posedge c1", Some(5)), ("posedge c2", Some(15))]);
    assert_eq!(cand_lines(&s), [line(&g, "if (en) y <= a"), line(&g, "else y <= b")]);
    // Bits of one clock vector: clocked, not a live mux.
    let s = step(&g, &mut waves, "s", 20);
    assert_eq!((s.element, s.unresolved), (Element::Register, Some(Unresolved::NotRun)), "{s:#?}");
    assert_eq!(events(&s), [("posedge ck[0]", None), ("posedge ck[1]", None)]);
    // A qualified event is not evaluated.
    let s = step(&g, &mut waves, "w", 20);
    assert_eq!((s.unresolved, s.load.is_none()), (Some(Unresolved::NotRun), true), "{s:#?}");
    assert_eq!(events(&s), [("posedge c1 iff en", None)]);
    // One clock: the load at 5 took the else side.
    let s = step(&g, &mut waves, "z", 20);
    assert_eq!((s.unresolved, s.load.as_ref().map(|l| l.edge_time)), (None, Some(5)), "{s:#?}");
    assert!(s.load_candidates.is_empty());
    assert_eq!(s.source.as_ref().unwrap().line, line(&g, "else z <= b"));
    // Every clock that loads a register can be stepped.
    let clocks: Vec<String> = trace::clocks(&g).unwrap().into_iter().map(|c| c.path).collect();
    assert_eq!(clocks, ["t.c1", "t.c2"]);
}

/// An edge in the sensitivity list that the block does not test as its reset
/// loads the register too; a reset tested by each statement is recognised.
#[test]
fn an_async_reset_is_the_one_every_statement_tests() {
    let g = elaborate(
        "reset_each",
        "module t (input logic clk, rst_n, d, output logic p, q, r);
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) p <= 1'b0;
    else p <= d;
    if (!rst_n) q <= 1'b0;
    else q <= p;
  end
  always_ff @(posedge clk or negedge rst_n) r <= d;
endmodule
",
    );
    let m = &g.modules["t"];
    for q in ["p", "q"] {
        assert_eq!(m.register(q).unwrap().reset.as_ref().map(|r| r.signal.as_str()), Some("rst_n"));
        assert_eq!(m.assignments_to(q).map(|a| a.reset).collect::<Vec<_>>(), [true, false]);
    }
    let mut w = vcd(
        &[("clk", 1), ("rst_n", 1), ("d", 1), ("p", 1), ("q", 1), ("r", 1)],
        &[
            (0, "clk", "0"),
            (0, "rst_n", "1"),
            (0, "d", "1"),
            (0, "p", "x"),
            (0, "q", "x"),
            (0, "r", "x"),
            (5, "clk", "1"),
            (5, "p", "1"),
            (5, "r", "1"),
            (10, "rst_n", "0"),
            (10, "p", "0"),
            (10, "q", "0"),
        ],
    );
    let s = step(&g, &mut w, "p", 12);
    assert_eq!(s.load.as_ref().map(|l| (l.edge_time, l.reset)), Some((10, true)), "{s:#?}");
    let s = step(&g, &mut w, "r", 12);
    assert_eq!((s.unresolved, s.load.is_none()), (Some(Unresolved::NotRun), true), "{s:#?}");
    assert_eq!(events(&s), [("posedge clk", Some(5)), ("negedge rst_n", Some(10))]);
}

/// Without the clock in the waveform nothing says when the register loaded.
#[test]
fn a_missing_clock_is_not_run() {
    let g = elaborate("no_clock", "module t (input logic clk, d, output logic y);\n  always_ff @(posedge clk) y <= d;\nendmodule\n");
    let mut w = vcd(&[("d", 1), ("y", 1)], &[(0, "d", "1"), (0, "y", "x"), (5, "y", "1")]);
    let s = step(&g, &mut w, "y", 20);
    assert_eq!((s.unresolved, s.load.is_none()), (Some(Unresolved::NotRun), true), "{s:#?}");
    assert_eq!(events(&s), [("posedge clk", None)]);
    assert!(s.notes.iter().any(|n| n.contains("the waveform has no signal `tb.dut.clk`")), "{:?}", s.notes);
    assert!(!s.notes.iter().any(|n| n.contains("no active clock edge")), "{:?}", s.notes);
}

/// The one element of an unpacked array is all of it: its load is certain.
#[test]
fn the_only_element_of_an_array_is_loaded_whole() {
    let g = elaborate(
        "one_element",
        "module t #(parameter N = 1) (input logic clk, input logic [1:0] d, output logic [1:0] y);
  typedef struct packed { logic a, b; } pair_t;
  pair_t one [N];
  logic [1:0] two [2];
  for (genvar i = 0; i < N; i++) begin : g
    always_ff @(posedge clk) one[i] <= d;
  end
  always_ff @(posedge clk) two[0] <= d;
  assign y = one[N-1];
endmodule
",
    );
    let indexed = |q: &str| g.modules["t"].assignments_to(q).map(|a| a.indexed).collect::<Vec<_>>();
    assert_eq!((indexed("one"), indexed("two")), (vec![false], vec![true]));
    let mut w = vcd(
        &[("clk", 1), ("d", 2), ("one[0]", 2), ("y", 2)],
        &[(0, "clk", "0"), (0, "d", "11"), (0, "one[0]", "xx"), (0, "y", "xx"), (5, "clk", "1"), (5, "one[0]", "11"), (5, "y", "11")],
    );
    let s = step(&g, &mut w, "one", 8);
    assert_eq!((s.unresolved, s.load.as_ref().map(|l| l.edge_time)), (None, Some(5)), "{s:#?}");
}

/// Each bit has the last assignment that writes it: an assignment that later
/// ones override in every bit is no cause, and an edge that writes some bits
/// is not the load of the whole value.
#[test]
fn partial_writes_name_the_bits_they_decide() {
    let g = elaborate(
        "partial",
        "module t (input logic clk, i, input logic [3:0] a, input logic [1:0] b, c, output logic [3:0] y, p, s, v, m);
  always_ff @(posedge clk) begin
    y <= a;
    y[1:0] <= b;
    y[3:2] <= c;
  end
  always_ff @(posedge clk) begin
    p <= a;
    p[2:1] <= b;
  end
  always_ff @(posedge clk) s[0] <= i;
  always_ff @(posedge clk) v[i] <= c[0];
  always_comb begin
    m = a;
    m[0] = i;
  end
endmodule
",
    );
    let vars = [("clk", 1), ("i", 1), ("a", 4), ("b", 2), ("c", 2), ("y", 4), ("p", 4), ("s", 4), ("v", 4), ("m", 4)];
    let mut changes = vec![(0, "clk", "0"), (0, "i", "1"), (0, "a", "0000"), (0, "b", "11"), (0, "c", "11"), (0, "m", "0001")];
    changes.extend(["y", "p", "s", "v"].map(|q| (0, q, "xxxx")));
    changes.extend([(5, "clk", "1"), (5, "y", "1111"), (5, "p", "0110"), (5, "s", "xxx1"), (5, "v", "xx1x")]);
    let mut w = vcd(&vars, &changes);
    let parts = |s: &TraceStep| s.candidates.iter().map(|c| (c.source.as_ref().unwrap().line, c.bits.unwrap())).collect::<Vec<_>>();

    let s = step(&g, &mut w, "y", 8);
    assert_eq!(s.unresolved, Some(Unresolved::Parts), "{s:#?}");
    assert_eq!(parts(&s), [(line(&g, "y[1:0] <= b"), [1, 0]), (line(&g, "y[3:2] <= c"), [3, 2])]);
    assert_eq!(input_names(&s), ["b", "c"]);
    assert_eq!(s.source.as_ref().unwrap().line, line(&g, "y[1:0] <= b"));
    assert_eq!(s.load.as_ref().map(|l| l.edge_time), Some(5));
    assert!(!s.notes.iter().any(|n| n.contains("evaluates to")), "{:?}", s.notes);

    let s = step(&g, &mut w, "p", 8);
    let whole = line(&g, "p <= a");
    assert_eq!(parts(&s), [(whole, [3, 3]), (whole, [0, 0]), (line(&g, "p[2:1] <= b"), [2, 1])], "{s:#?}");

    // One bit loaded: the other three were not, at this edge.
    let s = step(&g, &mut w, "s", 8);
    assert_eq!((s.unresolved, s.load.is_none()), (Some(Unresolved::Parts), true), "{s:#?}");
    assert_eq!((events(&s), &s.load_candidates[0].bits), (vec![("posedge clk", Some(5))], &vec![[0, 0]]));
    assert!(s.notes.iter().any(|n| n.contains("no assignment writes bits [3:1] of `s` at that edge")), "{:?}", s.notes);

    // Which bit an index selects is not resolved.
    let s = step(&g, &mut w, "v", 8);
    assert_eq!((s.unresolved, s.load.is_none(), s.assignment.is_none()), (Some(Unresolved::Ambiguous), true, true), "{s:#?}");
    assert_eq!(events(&s), [("posedge clk", Some(5))]);
    assert!(s.notes.iter().any(|n| n.contains("depends on an index")), "{:?}", s.notes);

    let s = step(&g, &mut w, "m", 8);
    assert_eq!(parts(&s), [(line(&g, "m = a"), [3, 1]), (line(&g, "m[0] = i"), [0, 0])], "{s:#?}");
}

/// Two continuous assignments drive one net: neither is chosen. Disjoint
/// bits of one net are parts, each certain.
#[test]
fn multi_driver_net_lists_every_driver() {
    let g = elaborate(
        "multidriver",
        "module t (input logic a, b, output wire y, output wire [1:0] p);
  assign y = a;
  assign y = b;
  assign p[0] = a;
  assign p[1] = b;
endmodule
",
    );
    let mut w = vcd(&[("a", 1), ("b", 1), ("y", 1), ("p", 2)], &[(0, "a", "1"), (0, "b", "z"), (0, "y", "1"), (0, "p", "z1")]);
    let s = step(&g, &mut w, "y", 5);
    assert_eq!((s.element, s.unresolved), (Element::Comb, Some(Unresolved::NotRun)), "{s:#?}");
    assert_eq!(s.assignment, None);
    assert_eq!(cand_lines(&s), vec![line(&g, "assign y = a"), line(&g, "assign y = b")]);
    assert_eq!(input_names(&s), ["a", "b"]);
    assert!(s.notes.iter().any(|n| n.contains("has 2 drivers")), "{:?}", s.notes);
    let s = step(&g, &mut w, "p", 5);
    assert_eq!(s.unresolved, Some(Unresolved::Parts), "{s:#?}");
    assert_eq!(cand_lines(&s), vec![line(&g, "assign p[0]"), line(&g, "assign p[1]")]);
}

/// A `case` takes its first matching item, compared with `===`.
#[test]
fn case_takes_the_first_match_with_case_equality() {
    let g = elaborate(
        "case_priority",
        "module t (input logic [1:0] s, input logic a, b, output logic y, output logic z);
  always_comb
    case (s)
      2'd0: y = a;
      2'd0: y = b;
      default: y = 1'b0;
    endcase
  always_comb
    case (s)
      2'd1: z = a;
      default: z = b;
    endcase
endmodule
",
    );
    let mut w = vcd(
        &[("s", 2), ("a", 1), ("b", 1), ("y", 1), ("z", 1)],
        &[(0, "s", "00"), (0, "a", "1"), (0, "b", "1"), (0, "y", "1"), (0, "z", "1"), (10, "s", "xx")],
    );
    let s = step(&g, &mut w, "y", 5);
    assert_eq!((s.unresolved, s.source.as_ref().unwrap().line), (None, line(&g, "2'd0: y = a")), "{s:#?}");
    // An x selector matches no item exactly: the default applies, certainly.
    let s = step(&g, &mut w, "z", 15);
    assert_eq!((s.unresolved, s.source.as_ref().unwrap().line), (None, line(&g, "default: z = b")), "{s:#?}");
}

/// A guard read after a blocking write in the same block is not the
/// waveform's settled value: the step is ambiguous, not the settled branch.
#[test]
fn guard_after_blocking_write_is_not_evaluated() {
    let g = elaborate(
        "blocking_guard",
        "module t (input logic a, b, c, output logic y, output logic v);
  logic tt, u;
  always_comb begin
    tt = a;
    if (tt) y = b;
    else y = c;
    tt = 1'b0;
  end
  always_comb begin
    u = a;
    if (u) v = b;
    else v = c;
  end
endmodule
",
    );
    let mut w = vcd(
        &[("a", 1), ("b", 1), ("c", 1), ("y", 1), ("v", 1), ("tt", 1), ("u", 1)],
        &[(0, "a", "1"), (0, "b", "1"), (0, "c", "1"), (0, "y", "1"), (0, "v", "1"), (0, "tt", "0"), (0, "u", "1")],
    );
    let s = step(&g, &mut w, "y", 5);
    assert_eq!(s.unresolved, Some(Unresolved::Ambiguous), "{s:#?}");
    assert_eq!(cand_lines(&s), vec![line(&g, "if (tt) y = b"), line(&g, "else y = c")]);
    // Written before the read and not after: the settled value is the read value.
    let s = step(&g, &mut w, "v", 5);
    assert_eq!((s.unresolved, s.source.as_ref().unwrap().line), (None, line(&g, "if (u) v = b")), "{s:#?}");
}

/// A narrowing cast keeps the low bits; the `?:` side taken is its span.
#[test]
fn cast_is_evaluated_and_the_arm_is_the_span() {
    let g = elaborate(
        "cast",
        "module t (input logic [7:0] a, input logic b, c, output logic y);
  assign y = (4'(a) == 4'd0) ? b : c;
endmodule
",
    );
    let mut w = vcd(&[("a", 8), ("b", 1), ("c", 1), ("y", 1)], &[(0, "a", "00010000"), (0, "b", "1"), (0, "c", "1"), (0, "y", "1")]);
    let s = step(&g, &mut w, "y", 5);
    assert_eq!(s.unresolved, None, "{s:#?}");
    assert_eq!(input_names(&s), ["a", "b"]);
    let span = s.span.as_ref().expect("the taken side's span");
    let text = g.files["t.sv"].lines().nth(span.line as usize - 1).unwrap();
    let (c0, c1) = (span.column.unwrap() as usize - 1, span.end_column.unwrap() as usize - 1);
    assert_eq!(&text[c0..c1], "b");
}

/// An active-low async reset written as the `else` branch is the reset.
#[test]
fn reset_in_the_else_branch_is_the_reset() {
    let g = elaborate(
        "reset_else",
        "module t (input logic clk, rst_n, d, output logic q);
  always @(posedge clk or negedge rst_n)
    if (rst_n) q <= d;
    else q <= 1'b0;
endmodule
",
    );
    let m = &g.modules["t"];
    let reset: Vec<bool> = m.assignments_to("q").map(|a| a.reset).collect();
    assert_eq!(reset, [false, true]);
    let r = m.register("q").unwrap().reset.as_ref().unwrap();
    assert_eq!((r.active, r.value.as_deref()), (circus_core::graph::Level::Low, Some("1'b0")));
    let mut w = vcd(
        &[("clk", 1), ("rst_n", 1), ("d", 1), ("q", 1)],
        &[(0, "clk", "0"), (0, "rst_n", "1"), (0, "d", "1"), (0, "q", "1"), (10, "rst_n", "0"), (10, "q", "0")],
    );
    let s = step(&g, &mut w, "q", 12);
    let load = s.load.as_ref().unwrap();
    assert_eq!((load.edge_time, load.reset), (10, true), "{s:#?}");
    assert_eq!(s.source.as_ref().unwrap().line, line(&g, "else q <= 1'b0"));
    assert!(s.notes.iter().any(|n| n.contains("loaded when asynchronous reset")), "{:?}", s.notes);
}

/// Processes are numbered per module; a connection carries its own range.
#[test]
fn processes_and_connection_ranges() {
    let g = elaborate(
        "processes",
        "module c (input logic i, output logic o);
  assign o = i;
endmodule
module t (input logic a, b, output logic x, output logic y);
  assign x = a;
  always_comb begin
    y = 1'b0;
    if (b) y = a;
  end
  c u_c (
    .i(a),
    .o()
  );
endmodule
",
    );
    let m = &g.modules["t"];
    let procs = |t: &str| m.assignments_to(t).map(|a| a.process.unwrap()).collect::<Vec<_>>();
    assert_eq!((procs("x"), procs("y")), (vec![1], vec![2, 2]));
    let conn = &m.instance("u_c").unwrap().connections[0];
    assert_eq!(conn.source.as_ref().map(|s| s.line), Some(line(&g, ".i(a)")));
}

/// A latch that holds: no assignment applies now, so the step names every
/// assignment and says the load is not traced.
#[test]
fn latch_hold_is_not_run() {
    let g = elaborate(
        "latch",
        "module t (input logic en, d, output logic q);
  always_latch
    if (en) q = d;
endmodule
",
    );
    let mut w = vcd(&[("en", 1), ("d", 1), ("q", 1)], &[(0, "en", "1"), (0, "d", "1"), (0, "q", "1"), (5, "en", "0"), (6, "d", "0")]);
    let s = step(&g, &mut w, "q", 8);
    assert_eq!((s.element, s.unresolved), (Element::Comb, Some(Unresolved::NotRun)), "{s:#?}");
    assert_eq!(cand_lines(&s), vec![line(&g, "if (en) q = d")]);
    // While the latch is open the assignment applies.
    let s = step(&g, &mut w, "q", 2);
    assert_eq!((s.unresolved, s.assignment.is_some()), (None, true));
}

/// A nested `?:` on elements of a packed array (the forwarding mux of
/// `examples/spectrum-soc`): the step names the arm the select picks, and is
/// ambiguous only while the select is x.
#[test]
fn nested_mux_on_packed_elements_names_the_taken_arm() {
    let g = elaborate(
        "packed_mux",
        "module t (input logic [1:0][2:0] g, input logic [3:0] a, b, c, output logic [3:0] y);
  assign y = g[0][0] ? a : g[0][1] ? b : c;
endmodule
",
    );
    let mut w = vcd(
        &[("g", 6), ("a", 4), ("b", 4), ("c", 4), ("y", 4)],
        &[
            (0, "g", "010001"),
            (0, "a", "0001"),
            (0, "b", "0010"),
            (0, "c", "0011"),
            (0, "y", "0001"),
            (10, "g", "001010"),
            (10, "y", "0010"),
            (20, "g", "011100"),
            (20, "y", "0011"),
            (30, "g", "00000x"),
            (30, "y", "00xx"),
            (40, "g", "0000x1"),
            (40, "y", "0001"),
        ],
    );
    let guards = |s: &TraceStep| s.branch.iter().map(|b| (b.expr.clone(), b.value.clone(), b.taken)).collect::<Vec<_>>();
    let arms = |s: &TraceStep| input_names(s).into_iter().filter(|n| *n != "g").map(String::from).collect::<Vec<_>>();
    for (t, arm, want) in [
        (5, "a", vec![("g[0][0]", "0x1", true)]),
        (15, "b", vec![("g[0][0]", "0x0", false), ("g[0][1]", "0x1", true)]),
        (25, "c", vec![("g[0][0]", "0x0", false), ("g[0][1]", "0x0", false)]),
        // g[0][1] is x but g[0][0] decides.
        (45, "a", vec![("g[0][0]", "0x1", true)]),
    ] {
        let s = step(&g, &mut w, "y", t);
        assert_eq!((s.unresolved, arms(&s)), (None, vec![arm.to_string()]), "{t}: {s:#?}");
        let want: Vec<_> = want.into_iter().map(|(e, v, k)| (e.to_string(), v.to_string(), k)).collect();
        assert_eq!(guards(&s), want, "{t}");
        assert!(s.notes.is_empty(), "{t}: {:?}", s.notes);
    }
    let s = step(&g, &mut w, "y", 35);
    assert_eq!(s.unresolved, Some(Unresolved::Ambiguous), "{s:#?}");
    assert_eq!(s.assignment, None);
    assert!(s.notes.iter().any(|n| n.contains("condition `g[0][0]` is x")), "{:?}", s.notes);
}
