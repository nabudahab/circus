use super::*;
use crate::graph::Expr;
use std::collections::BTreeMap;

struct TestEnv {
    vals: BTreeMap<String, Value>,
    signed: Vec<String>,
}

impl TestEnv {
    fn new(sigs: &[(&str, &str)]) -> TestEnv {
        TestEnv { vals: sigs.iter().map(|(n, b)| (n.to_string(), Value::from_bin(b))).collect(), signed: vec![] }
    }
}

impl Env for TestEnv {
    fn value(&mut self, name: &str) -> Result<Value, String> {
        self.vals.get(name).cloned().ok_or_else(|| format!("no data for `{name}`"))
    }
    fn width(&self, name: &str) -> Option<u32> {
        self.vals.get(name).map(|v| v.width())
    }
    fn signed(&self, name: &str) -> bool {
        self.signed.iter().any(|s| s == name)
    }
}

fn sig(n: &str) -> Expr {
    Expr::Sig { sig: n.into(), bits: None }
}
fn bits(n: &str, m: u32, l: u32) -> Expr {
    Expr::Sig { sig: n.into(), bits: Some([m, l]) }
}
fn c(t: &str) -> Expr {
    Expr::Const { value: t.into() }
}
fn op(o: Op, args: Vec<Expr>) -> Expr {
    Expr::Op { op: o, args }
}
fn lit(t: &str) -> String {
    let l = parse_literal(t).unwrap();
    format!("{}:{}", l.value.width(), l.value.display())
}

#[test]
fn literals() {
    assert_eq!(lit("32'h4"), "32:0x4");
    assert_eq!(lit("8'b1x0z"), "8:0b00001x0z");
    assert_eq!(lit("4'bx"), "4:x");
    assert_eq!(lit("8'hz"), "8:z");
    assert_eq!(lit("8'hx1"), "8:0bxxxx0001");
    assert_eq!(lit("12"), "32:0xc");
    assert_eq!(lit("'hff"), "32:0xff");
    assert_eq!(lit("16'd65535"), "16:0xffff");
    assert_eq!(lit("8'o17"), "8:0xf");
    assert_eq!(lit("32'hDEAD_BEEF"), "32:0xdeadbeef");
    assert_eq!(lit("3'b11111"), "3:0x7");
    assert_eq!(lit("128'hffffffffffffffffffffffffffffffff"), "128:0xffffffffffffffffffffffffffffffff");
    assert_eq!(lit("99999999999999999999999"), "77:0x152d02c7e14af67fffff");
    assert_eq!(lit("4'dx"), "4:x");
    assert!(parse_literal("8'sd3").unwrap().signed);
    assert!(parse_literal("3").unwrap().signed);
    assert!(!parse_literal("8'd3").unwrap().signed);
    for (t, b) in [("'0", Bit::Zero), ("'1", Bit::One), ("'x", Bit::X), ("'z", Bit::Z)] {
        assert_eq!(parse_literal(t).unwrap().fill, Some(b));
    }
    for bad in ["", "8'", "8'q1", "4'b102", "abc", "0'b1", "1.5"] {
        assert!(parse_literal(bad).is_err(), "{bad} should fail");
    }
}

#[test]
fn display_forms() {
    assert_eq!(Value::from_bin("00000").display(), "0x0");
    assert_eq!(Value::from_bin("11111").display(), "0x1f");
    assert_eq!(Value::from_bin("xxxx").display(), "x");
    assert_eq!(Value::from_bin("zz").display(), "z");
    assert_eq!(Value::from_bin("xz").display(), "0bxz");
    assert_eq!(Value::from_bin("1x0z").display(), "0b1x0z");
}

#[test]
fn resize_and_slice() {
    let v = Value::from_bin("1010");
    assert_eq!(v.resize(8, false).display(), "0xa");
    assert_eq!(v.resize(8, true).display(), "0xfa");
    assert_eq!(Value::from_bin("x010").resize(6, true).display(), "0bxxx010");
    assert_eq!(v.resize(2, false).display(), "0x2");
    assert_eq!(Value::from_u64(u64::MAX, 64).resize(130, true).display(), format!("0x3{}", "f".repeat(32)));
    assert_eq!(v.slice(2, 1).display(), "0x1");
    assert_eq!(v.slice(5, 3).display(), "0bxx1");
}

fn ev_sized(e: Expr, env: &mut TestEnv, w: u32) -> String {
    eval_sized(&e, env, w).map(|v| v.display()).unwrap_or_else(|e| format!("ERR {e}"))
}
fn ev1(e: Expr, env: &mut TestEnv) -> String {
    eval(&e, env).map(|v| v.display()).unwrap_or_else(|e| format!("ERR {e}"))
}

#[test]
fn arithmetic_uses_context_width() {
    let mut env = TestEnv::new(&[("a", "11111111"), ("b", "00000001")]);
    // 8-bit + 8-bit into a 9-bit target keeps the carry.
    assert_eq!(ev_sized(op(Op::Add, vec![sig("a"), sig("b")]), &mut env, 9), "0x100");
    assert_eq!(ev_sized(op(Op::Add, vec![sig("a"), sig("b")]), &mut env, 8), "0x0");
    assert_eq!(ev_sized(op(Op::Sub, vec![sig("b"), sig("a")]), &mut env, 8), "0x2");
    assert_eq!(ev_sized(op(Op::Mul, vec![sig("a"), sig("a")]), &mut env, 16), "0xfe01");
    assert_eq!(ev_sized(op(Op::Neg, vec![sig("b")]), &mut env, 8), "0xff");
    assert_eq!(ev_sized(op(Op::Add, vec![sig("a"), c("32'h4")]), &mut env, 8), "0x3");
    // Wide arithmetic across limbs.
    let mut env = TestEnv::new(&[("w", &"1".repeat(100))]);
    assert_eq!(ev_sized(op(Op::Add, vec![sig("w"), c("1")]), &mut env, 101), format!("0x1{}", "0".repeat(25)));
    assert_eq!(ev_sized(op(Op::Mul, vec![sig("w"), c("2")]), &mut env, 101), format!("0x1{}e", "f".repeat(24)));
}

#[test]
fn x_propagation() {
    let mut env = TestEnv::new(&[("a", "10x1"), ("b", "0011"), ("z", "zzzz"), ("t", "1"), ("f", "0"), ("u", "x")]);
    assert_eq!(ev1(op(Op::Add, vec![sig("a"), sig("b")]), &mut env), "x");
    assert_eq!(ev1(op(Op::Band, vec![sig("a"), sig("b")]), &mut env), "0b00x1");
    assert_eq!(ev1(op(Op::Bor, vec![sig("a"), sig("b")]), &mut env), "0xb");
    assert_eq!(ev1(op(Op::Bxor, vec![sig("a"), sig("b")]), &mut env), "0b10x0");
    assert_eq!(ev1(op(Op::Bnot, vec![sig("a")]), &mut env), "0b01x0");
    assert_eq!(ev1(op(Op::Bnot, vec![sig("z")]), &mut env), "x");
    assert_eq!(ev1(op(Op::Band, vec![sig("z"), c("4'b0")]), &mut env), "0x0");
    // Logical operators keep a known result.
    assert_eq!(ev1(op(Op::And, vec![sig("f"), sig("u")]), &mut env), "0x0");
    assert_eq!(ev1(op(Op::Or, vec![sig("t"), sig("u")]), &mut env), "0x1");
    assert_eq!(ev1(op(Op::And, vec![sig("t"), sig("u")]), &mut env), "x");
    // More than two arguments: each one counts.
    assert_eq!(ev1(op(Op::Or, vec![sig("f"), sig("f"), sig("t")]), &mut env), "0x1");
    assert_eq!(ev1(op(Op::And, vec![sig("t"), sig("t"), sig("f")]), &mut env), "0x0");
    assert_eq!(ev1(op(Op::Not, vec![sig("u")]), &mut env), "x");
    assert_eq!(ev1(op(Op::Not, vec![sig("a")]), &mut env), "0x0");
    // Equality: a differing known bit decides; otherwise x.
    assert_eq!(ev1(op(Op::Eq, vec![sig("a"), sig("b")]), &mut env), "0x0");
    assert_eq!(ev1(op(Op::Eq, vec![sig("a"), c("4'b1001")]), &mut env), "x");
    assert_eq!(ev1(op(Op::Ne, vec![sig("a"), c("4'b1001")]), &mut env), "x");
    assert_eq!(ev1(op(Op::Lt, vec![sig("a"), sig("b")]), &mut env), "x");
    // Case equality compares x and z as values: always 0 or 1.
    assert_eq!(ev1(op(Op::Ceq, vec![sig("a"), c("4'b10x1")]), &mut env), "0x1");
    assert_eq!(ev1(op(Op::Ceq, vec![sig("a"), c("4'b1001")]), &mut env), "0x0");
    assert_eq!(ev1(op(Op::Ceq, vec![sig("z"), c("4'bzzzz")]), &mut env), "0x1");
    assert_eq!(ev1(op(Op::Ceq, vec![sig("z"), c("4'bxxxx")]), &mut env), "0x0");
    assert_eq!(ev1(op(Op::Cne, vec![sig("a"), c("4'b1001")]), &mut env), "0x1");
    // ?: with unknown select merges agreeing bits.
    assert_eq!(ev1(op(Op::Cond, vec![sig("u"), c("4'b1100"), c("4'b1010")]), &mut env), "0b1xx0");
    assert_eq!(ev1(op(Op::Cond, vec![sig("t"), sig("a"), sig("b")]), &mut env), "0b10x1");
    // Reductions.
    assert_eq!(ev1(op(Op::Redor, vec![sig("a")]), &mut env), "0x1");
    assert_eq!(ev1(op(Op::Redand, vec![sig("a")]), &mut env), "0x0");
    assert_eq!(ev1(op(Op::Redand, vec![c("3'b1x1")]), &mut env), "x");
    assert_eq!(ev1(op(Op::Redxor, vec![sig("b")]), &mut env), "0x0");
    assert_eq!(ev1(op(Op::Redxor, vec![sig("a")]), &mut env), "x");
    // Shift by an unknown amount.
    assert_eq!(ev1(op(Op::Shl, vec![sig("b"), sig("u")]), &mut env), "x");
    // Index.
    assert_eq!(ev1(op(Op::Index, vec![sig("a"), c("1")]), &mut env), "x");
    assert_eq!(ev1(op(Op::Index, vec![sig("a"), c("3")]), &mut env), "0x1");
    assert_eq!(ev1(op(Op::Index, vec![sig("a"), c("7")]), &mut env), "x");
    assert_eq!(ev1(op(Op::Index, vec![sig("a"), sig("u")]), &mut env), "x");
}

#[test]
fn packed_array_elements() {
    // `logic [1:0][2:0] g` = {3'b110, 3'b01x}, as the elaborator writes its
    // element selects: a bit range for a constant index, an index per
    // element bit for a variable one.
    let mut env = TestEnv::new(&[("g", "11001x"), ("k", "1"), ("j", "01"), ("u", "x")]);
    assert_eq!(ev1(bits("g", 5, 3), &mut env), "0x6");
    assert_eq!(ev1(bits("g", 1, 1), &mut env), "0x1");
    assert_eq!(ev1(bits("g", 0, 0), &mut env), "x");
    // g[0][j]: bit j of g[2:0].
    assert_eq!(ev1(op(Op::Index, vec![bits("g", 2, 0), sig("j")]), &mut env), "0x1");
    // g[k]: bits k*3+2 .. k*3.
    let row = |sel: &str| {
        let bit = |b: &str| op(Op::Index, vec![sig("g"), op(Op::Add, vec![op(Op::Mul, vec![sig(sel), c("3")]), c(b)])]);
        op(Op::Concat, vec![bit("2"), bit("1"), bit("0")])
    };
    assert_eq!(ev1(row("k"), &mut env), "0x6");
    // An unknown select gives x.
    assert_eq!(ev1(row("u"), &mut env), "x");
}

#[test]
fn comparisons_and_signedness() {
    let mut env = TestEnv::new(&[("a", "1111"), ("b", "0001")]);
    assert_eq!(ev1(op(Op::Gt, vec![sig("a"), sig("b")]), &mut env), "0x1");
    assert_eq!(ev1(op(Op::Le, vec![sig("a"), sig("b")]), &mut env), "0x0");
    assert_eq!(ev1(op(Op::Ge, vec![sig("a"), sig("a")]), &mut env), "0x1");
    // Comparison operands extend to the wider operand.
    assert_eq!(ev1(op(Op::Eq, vec![sig("a"), c("8'h0f")]), &mut env), "0x1");
    env.signed = vec!["a".into(), "b".into()];
    assert_eq!(ev1(op(Op::Lt, vec![sig("a"), sig("b")]), &mut env), "0x1");
    // Mixed signed/unsigned compares unsigned.
    assert_eq!(ev1(op(Op::Lt, vec![sig("a"), c("4'd1")]), &mut env), "0x0");
    // Signed operands sign-extend into a wider context.
    assert_eq!(ev_sized(op(Op::Add, vec![sig("a"), sig("b")]), &mut env, 8), "0x0");
    assert_eq!(ev_sized(sig("a"), &mut env, 8), "0xff");
    assert_eq!(ev_sized(op(Op::Bor, vec![sig("a"), sig("b")]), &mut env, 8), "0xff");
    assert_eq!(ev_sized(op(Op::Ashr, vec![sig("a"), c("2")]), &mut env, 4), "0xf");
    env.signed.clear();
    assert_eq!(ev_sized(op(Op::Ashr, vec![sig("a"), c("2")]), &mut env, 4), "0x3");
    assert_eq!(ev_sized(op(Op::Shl, vec![sig("b"), c("3")]), &mut env, 4), "0x8");
    assert_eq!(ev_sized(op(Op::Shl, vec![sig("b"), c("4")]), &mut env, 8), "0x10");
    assert_eq!(ev_sized(op(Op::Shr, vec![sig("a"), c("1")]), &mut env, 4), "0x7");
    assert_eq!(ev_sized(op(Op::Shr, vec![sig("a"), c("64'hffffffffffffffff")]), &mut env, 4), "0x0");
}

#[test]
fn concat_repl_select_fill() {
    let mut env = TestEnv::new(&[("a", "1010"), ("b", "01")]);
    assert_eq!(ev1(op(Op::Concat, vec![sig("a"), sig("b")]), &mut env), "0x29");
    assert_eq!(ev1(op(Op::Repl, vec![c("3"), sig("b")]), &mut env), "0x15");
    assert_eq!(ev1(op(Op::Concat, vec![bits("a", 3, 2), c("1'b1")]), &mut env), "0x5");
    assert_eq!(ev_sized(c("'1"), &mut env, 12), "0xfff");
    assert_eq!(ev_sized(c("'x"), &mut env, 3), "x");
    assert_eq!(ev_sized(op(Op::Cond, vec![sig("b"), c("'1"), c("'0")]), &mut env, 6), "0x3f");
    // A concatenation's parts are self-determined, but its result extends to the context.
    assert_eq!(ev_sized(op(Op::Add, vec![op(Op::Concat, vec![sig("b")]), c("2'b11")]), &mut env, 3), "0x4");
}

#[test]
fn not_evaluated_is_never_guessed() {
    let mut env = TestEnv::new(&[("a", "1")]);
    let opaque = Expr::Opaque { op: crate::graph::OpaqueTag::Opaque, text: "f(a)".into(), sources: vec!["a".into()] };
    assert_eq!(ev1(opaque.clone(), &mut env), "ERR opaque expression `f(a)`");
    assert_eq!(ev1(op(Op::Add, vec![sig("a"), opaque]), &mut env), "ERR opaque expression `f(a)`");
    assert!(ev1(op(Op::Bor, vec![sig("a"), sig("missing")]), &mut env).starts_with("ERR"));
    assert!(ev1(op(Op::Add, vec![sig("a")]), &mut env).starts_with("ERR"));
}

#[test]
fn expression_text() {
    let e = op(Op::Cond, vec![op(Op::Eq, vec![sig("sel"), c("2'd1")]), bits("a", 7, 0), op(Op::Concat, vec![sig("b"), bits("c", 3, 3)])]);
    assert_eq!(expr_text(&e), "(sel == 2'd1) ? a[7:0] : {b, c[3]}");
    assert_eq!(expr_text(&op(Op::Not, vec![sig("rst_n")])), "!rst_n");
}
