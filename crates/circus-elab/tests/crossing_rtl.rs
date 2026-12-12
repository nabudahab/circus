//! The `crossing` rule on small designs elaborated with slang (it must be on
//! PATH). Each test has a design with one clock at both ends and the same
//! design with the mistake.

use circus_core::bind::iface::InterfaceSet;
use circus_core::check::{check, Report, Rule};
use std::path::Path;

/// One edge `e` between blocks `a` and `b` of the `level` page of module `t`.
/// A block is (kind, rtl); a system block's module is the RTL's.
fn report(name: &str, sv: &str, level: &str, a: (&str, &str), b: (&str, &str), edge: &str) -> Report {
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("crossing_rtl_{name}"));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    std::fs::write(dir.join("t.sv"), sv).unwrap();
    std::fs::write(dir.join("circus.toml"), "[design]\nsources = [\"t.sv\"]\ntop = \"t\"\n").unwrap();
    let g = circus_elab::elaborate(&circus_elab::load_manifest(dir.join("circus.toml")).unwrap()).unwrap_or_else(|e| panic!("{name}: {e}"));
    let block = |id: &str, (kind, rtl): (&str, &str), x: u32| {
        let inst = g.modules["t"].instance(rtl).filter(|_| level == "system");
        let module = inst.map(|i| format!(" module=\"{}\"", i.module)).unwrap_or_default();
        format!(
            "<object id=\"{id}\" label=\"{id}\" kind=\"{kind}\" rtl=\"{rtl}\"{module}><mxCell vertex=\"1\" parent=\"1\">\
             <mxGeometry x=\"{x}\" y=\"40\" width=\"80\" height=\"40\" as=\"geometry\"/></mxCell></object>"
        )
    };
    let xml = format!(
        "<mxfile><diagram id=\"p\" name=\"p\"><mxGraphModel><root><object id=\"0\" module=\"t\" level=\"{level}\"><mxCell/></object>\
         <mxCell id=\"1\" parent=\"0\"/>{}{}<object id=\"e\" label=\"\" rtl=\"{edge}\"><mxCell edge=\"1\" parent=\"1\" source=\"a\" target=\"b\">\
         <mxGeometry relative=\"1\" as=\"geometry\"/></mxCell></object></root></mxGraphModel></diagram></mxfile>",
        block("a", a, 0),
        block("b", b, 300),
    );
    let pages = circus_core::diagram::load("d.drawio", &xml).unwrap_or_else(|e| panic!("{name}: {e:?}"));
    check(&pages, &g, &InterfaceSet::default())
}

/// What `crossing` says of the edge: a finding, why it did not run, that it
/// does not apply, or that it passed.
fn crossing(r: &Report) -> String {
    let finding = r.findings.iter().filter(|f| f.rule == Rule::Crossing).map(|f| format!("finding: {}", f.message));
    let not_checked = r.not_checked.iter().filter(|n| n.rule == Rule::Crossing).map(|n| format!("not checked: {}", n.reason));
    let na = r.not_applicable.iter().filter(|n| n.rule == Rule::Crossing).map(|_| "not applicable".to_string());
    let all: Vec<String> = finding.chain(not_checked).chain(na).collect();
    if all.is_empty() {
        "passed".into()
    } else {
        all.join(" | ")
    }
}

/// Two processes load the two bits of `pq` on their own clocks.
#[test]
fn each_lane_has_the_clock_of_its_own_process() {
    let g = |reads: &str| {
        let sv = format!(
            "module t (input logic c1, c2, a, b, output logic y);
  logic [1:0] pq;
  always_ff @(posedge c1) pq[0] <= a;
  always_ff @(posedge c2) pq[1] <= b;
  always_ff @(posedge c1) y <= {reads};
endmodule
"
        );
        report("lanes", &sv, "register", ("reg", "pq"), ("reg", "y"), "pq y")
    };
    assert_eq!(crossing(&g("pq[0]")), "passed");
    assert_eq!(crossing(&g("pq[1]")), "finding: pq[1] (clock c2) reaches y (clock c1) with no block of kind sync on the edge");
    assert_eq!(crossing(&g("^pq")), "finding: pq[1] (clock c2) reaches y (clock c1) with no block of kind sync on the edge");
}

/// Lanes stay apart through wiring, a child without registers and a
/// concatenation.
#[test]
fn lanes_are_followed_through_wiring_and_children() {
    let g = |pick: &str| {
        let sv = format!(
            "module pass (input logic [3:0] i, output logic [3:0] o);
  assign o = ~i;
endmodule
module t (input logic c1, c2, a, b, output logic y);
  logic [1:0] pq;
  logic [3:0] w, v;
  always_ff @(posedge c1) pq[0] <= a;
  always_ff @(posedge c2) pq[1] <= b;
  assign w = {{pq, 2'b00}};
  pass u_pass (.i(w), .o(v));
  always_ff @(posedge c1) y <= {pick};
endmodule
"
        );
        report("wiring", &sv, "register", ("reg", "pq"), ("logic", "w"), "pq w")
    };
    assert_eq!(crossing(&g("v[2]")), "passed");
    assert_eq!(crossing(&g("v[3]")), "finding: pq[1] (clock c2) reaches w (clock c1) with no block of kind sync on the edge");
}

const SRC_DST: &str = "module src (input logic clk, d, output logic q);
  always_ff @(posedge clk) q <= d;
endmodule
module dst (input logic clk, d, output logic q);
  always_ff @(posedge clk) q <= d;
endmodule
";

fn children(name: &str, clocks: &str, src: &str, dst: &str) -> Report {
    let sv = format!(
        "{SRC_DST}module t (input logic [1:0] clks, input logic en, d, output logic q);
  logic n, other;
  {clocks}
  src u_s (.clk({src}), .d(d), .q(n));
  dst u_d (.clk({dst}), .d(n), .q(q));
endmodule
"
    );
    report(name, &sv, "system", ("module", "u_s"), ("module", "u_d"), "u_s.q u_d.d")
}

/// A clock is one bit of a net, however the children are wired to it.
#[test]
fn children_on_one_clock_bit_share_a_clock() {
    let one = |name: &str, clocks: &str, src: &str, dst: &str| crossing(&children(name, clocks, src, dst));
    assert_eq!(one("same_bit", "", "clks[0]", "clks[0]"), "passed");
    assert_eq!(one("same_wire", "wire ck; assign ck = clks[1];", "ck", "clks[1]"), "passed");
    let two = one("other_bit", "", "clks[0]", "clks[1]");
    assert!(two.contains("u_s.q is launched on clks[0] and captured by u_d.d on clks[1]"), "{two}");
    let two = one("other_wire", "wire ck; assign ck = clks[1];", "ck", "clks[0]");
    assert!(two.contains("launched on clks[1] and captured by u_d.d on clks[0]"), "{two}");
    // An expression equals itself; whether it is another clock is not known.
    assert_eq!(one("same_gate", "", "clks[0] & en", "clks[0] & en"), "passed");
    let unknown = one("gate", "", "clks[0] & en", "clks[0]");
    assert!(unknown.starts_with("not checked: the clock expression `clks[0] & en` is not compared"), "{unknown}");
}

/// A clock a child makes and sends out is the parent's net.
#[test]
fn a_generated_clock_is_one_clock_inside_and_outside() {
    let g = |dst: &str| {
        let sv = format!(
            "{SRC_DST}module gen (input logic clk, d, output logic ck, q);
  always_ff @(posedge clk) ck <= ~ck;
  always_ff @(posedge ck) q <= d;
endmodule
module t (input logic clk, d, output logic q);
  logic ck, n;
  gen u_g (.clk(clk), .d(d), .ck(ck), .q(n));
  dst u_d (.clk({dst}), .d(n), .q(q));
endmodule
"
        );
        crossing(&report("generated", &sv, "system", ("module", "u_g"), ("module", "u_d"), "u_g.q u_d.d"))
    };
    assert_eq!(g("ck"), "passed");
    assert!(g("clk").contains("u_g.q is launched on ck and captured by u_d.d on clk"), "{}", g("clk"));
}

/// A block on several clock events has no single clock to compare.
#[test]
fn a_register_on_two_clocks_is_not_compared() {
    let g = |events: &str| {
        let sv = format!(
            "module t (input logic c1, c2, d, output logic y);
  logic q;
  always @({events}) q <= d;
  always_ff @(posedge c1) y <= q;
endmodule
"
        );
        crossing(&report("two_events", &sv, "register", ("reg", "q"), ("reg", "y"), "q y"))
    };
    assert_eq!(g("posedge c1"), "passed");
    assert_eq!(g("posedge c1 or posedge c2"), "not checked: the block that writes q runs at each of `posedge c1`, `posedge c2`");
}

/// Ports that do not connect have no path: the `unconnected` finding says
/// so, and `crossing` is not run rather than found or not applicable.
#[test]
fn disconnected_ports_are_not_compared() {
    let g = |src_net: &str| {
        let sv = format!(
            "{SRC_DST}module t (input logic c1, c2, d, output logic q);
  logic n, other;
  src u_s (.clk(c1), .d(d), .q({src_net}));
  dst u_d (.clk(c2), .d(n), .q(q));
endmodule
"
        );
        report("unwired", &sv, "system", ("module", "u_s"), ("module", "u_d"), "u_s.q u_d.d")
    };
    assert!(crossing(&g("n")).starts_with("finding: u_s.q is clocked by c1 and u_d.d by c2"));
    let r = g("other");
    assert!(r.findings.iter().any(|f| f.rule == Rule::Unconnected));
    assert_eq!(
        crossing(&r),
        "not checked: u_s.q does not connect to u_d.d, so there is no path to compare; see the unconnected finding on this edge"
    );
}

/// Nothing in the design launches an input of its top. Captured without a
/// sync block, it is listed as not checked at both levels.
#[test]
fn an_input_of_the_top_has_an_unknown_launch_clock() {
    let sv = format!(
        "{SRC_DST}module t (input logic clk, pin, output logic q, w);
  dst u_d (.clk(clk), .d(pin), .q(q));
  assign w = ~pin;
endmodule
"
    );
    let why =
        "not checked: pin is an input of the design top, so its launch clock is unknown; it is captured on clk with no block of kind sync";
    let system = |kind: &str| crossing(&report("pin", &sv, "system", ("port", "pin"), (kind, "u_d"), "pin u_d.d"));
    assert_eq!(system("module"), why);
    assert_eq!(system("sync"), "passed");
    assert_eq!(crossing(&report("pin", &sv, "register", ("port", "pin"), ("logic", "u_d"), "pin q")), why);
    // Nothing captures the output of the design.
    assert_eq!(crossing(&report("pin", &sv, "system", ("module", "u_d"), ("port", "q"), "u_d.q q")), "not applicable");
}
