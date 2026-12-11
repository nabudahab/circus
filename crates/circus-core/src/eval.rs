//! Four-state values and evaluation of implementation-graph expressions.
//!
//! Values are bit vectors of any width whose bits are `0`, `1`, `x` or `z`.
//! Evaluation follows SystemVerilog sizing: an expression is evaluated at the
//! width of its context (the assignment target), operands of arithmetic and
//! bitwise operators take that width, and comparison, logical, reduction,
//! concatenation and select operands are self-determined. An `x` or `z` in an
//! arithmetic operand makes the whole result `x`; bitwise and logical
//! operators keep known results (`0 & x` is `0`). Opaque expressions are never
//! evaluated: the caller gets the reason instead of a guess.

use crate::graph::{Expr, Op};

/// One four-state bit.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Bit {
    Zero,
    One,
    X,
    Z,
}

impl Bit {
    pub fn as_char(self) -> char {
        match self {
            Bit::Zero => '0',
            Bit::One => '1',
            Bit::X => 'x',
            Bit::Z => 'z',
        }
    }

    fn known(self) -> bool {
        matches!(self, Bit::Zero | Bit::One)
    }
}

/// A four-state bit vector. Bit 0 is the least significant bit.
///
/// Encoding per bit: `unk = 0` → `val` is the bit; `unk = 1` → `val = 0` is
/// `x`, `val = 1` is `z`.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Value {
    width: u32,
    val: Vec<u64>,
    unk: Vec<u64>,
}

/// Widths above this are rejected as malformed rather than allocated.
pub const MAX_WIDTH: u32 = 1 << 20;

fn words(width: u32) -> usize {
    (width as usize).div_ceil(64)
}

impl Value {
    /// A value of `width` bits, every bit `fill`.
    pub fn filled(width: u32, fill: Bit) -> Value {
        let n = words(width);
        let (v, u) = match fill {
            Bit::Zero => (0, 0),
            Bit::One => (!0, 0),
            Bit::X => (0, !0),
            Bit::Z => (!0, !0),
        };
        let mut out = Value { width, val: vec![v; n], unk: vec![u; n] };
        out.mask_top();
        out
    }

    pub fn zero(width: u32) -> Value {
        Value::filled(width, Bit::Zero)
    }

    pub fn x(width: u32) -> Value {
        Value::filled(width, Bit::X)
    }

    pub fn from_u64(v: u64, width: u32) -> Value {
        let mut out = Value::zero(width);
        if let Some(w) = out.val.first_mut() {
            *w = v;
        }
        out.mask_top();
        out
    }

    pub fn from_bool(b: bool) -> Value {
        Value::from_u64(b as u64, 1)
    }

    pub fn from_bit(b: Bit) -> Value {
        Value::filled(1, b)
    }

    /// Builds a value from bits, least significant first.
    pub fn from_bits_lsb(bits: &[Bit]) -> Value {
        let mut out = Value::zero(bits.len() as u32);
        for (i, b) in bits.iter().enumerate() {
            out.set_bit(i as u32, *b);
        }
        out
    }

    /// Parses `0`/`1`/`x`/`z` digits, most significant first (test helper).
    pub fn from_bin(s: &str) -> Value {
        let bits: Vec<Bit> = s
            .chars()
            .rev()
            .filter(|c| *c != '_')
            .map(|c| match c {
                '0' => Bit::Zero,
                '1' => Bit::One,
                'z' | 'Z' => Bit::Z,
                _ => Bit::X,
            })
            .collect();
        Value::from_bits_lsb(&bits)
    }

    pub fn width(&self) -> u32 {
        self.width
    }

    pub fn bit(&self, i: u32) -> Bit {
        if i >= self.width {
            return Bit::X;
        }
        let (w, m) = ((i / 64) as usize, 1u64 << (i % 64));
        match (self.val[w] & m != 0, self.unk[w] & m != 0) {
            (false, false) => Bit::Zero,
            (true, false) => Bit::One,
            (false, true) => Bit::X,
            (true, true) => Bit::Z,
        }
    }

    pub fn set_bit(&mut self, i: u32, b: Bit) {
        if i >= self.width {
            return;
        }
        let (w, m) = ((i / 64) as usize, 1u64 << (i % 64));
        let (v, u) = match b {
            Bit::Zero => (false, false),
            Bit::One => (true, false),
            Bit::X => (false, true),
            Bit::Z => (true, true),
        };
        self.val[w] = if v { self.val[w] | m } else { self.val[w] & !m };
        self.unk[w] = if u { self.unk[w] | m } else { self.unk[w] & !m };
    }

    fn mask_top(&mut self) {
        let rem = self.width % 64;
        if rem != 0 {
            let m = (1u64 << rem) - 1;
            if let Some(v) = self.val.last_mut() {
                *v &= m;
            }
            if let Some(u) = self.unk.last_mut() {
                *u &= m;
            }
        }
    }

    /// True when no bit is `x` or `z`.
    pub fn is_known(&self) -> bool {
        self.unk.iter().all(|u| *u == 0)
    }

    /// The value as an unsigned integer, when every bit is known and it fits.
    pub fn to_u64(&self) -> Option<u64> {
        if !self.is_known() || self.val.iter().skip(1).any(|w| *w != 0) {
            return None;
        }
        Some(self.val.first().copied().unwrap_or(0))
    }

    fn msb(&self) -> Bit {
        if self.width == 0 {
            Bit::Zero
        } else {
            self.bit(self.width - 1)
        }
    }

    /// Truncates or extends to `width`. Extension repeats the top bit when
    /// `signed` (an `x` or `z` sign extends as itself), else fills `0`.
    pub fn resize(&self, width: u32, signed: bool) -> Value {
        if width == self.width {
            return self.clone();
        }
        let mut out = Value::zero(width);
        let n = words(width).min(self.val.len());
        out.val[..n].copy_from_slice(&self.val[..n]);
        out.unk[..n].copy_from_slice(&self.unk[..n]);
        if width > self.width {
            // Clear anything past self.width in the shared top word.
            let rem = self.width % 64;
            if rem != 0 && n > 0 && (self.width as usize) < n * 64 {
                let m = (1u64 << rem) - 1;
                out.val[n - 1] &= m;
                out.unk[n - 1] &= m;
            }
            let fill = if signed { self.msb() } else { Bit::Zero };
            if fill != Bit::Zero {
                for i in self.width..width {
                    out.set_bit(i, fill);
                }
            }
        }
        out.mask_top();
        out
    }

    /// Bits `msb..=lsb`; positions outside the value read as `x`.
    pub fn slice(&self, msb: u32, lsb: u32) -> Value {
        let (hi, lo) = if msb >= lsb { (msb, lsb) } else { (lsb, msb) };
        let mut out = Value::zero(hi - lo + 1);
        for i in lo..=hi {
            out.set_bit(i - lo, self.bit(i));
        }
        out
    }

    /// Logical truth: `1` when any bit is `1`, `0` when all bits are `0`, else `x`.
    pub fn truth(&self) -> Bit {
        let any_one = self.val.iter().zip(&self.unk).any(|(v, u)| v & !u != 0);
        if any_one {
            Bit::One
        } else if self.is_known() {
            Bit::Zero
        } else {
            Bit::X
        }
    }

    /// Contract text: `0x1f` when every bit is known, `x` or `z` when every
    /// bit is that, else binary digits (`0b1x0z`), most significant first.
    pub fn display(&self) -> String {
        if self.width == 0 {
            return "0x0".into();
        }
        if self.is_known() {
            let mut s = String::new();
            let nibbles = self.width.div_ceil(4);
            for k in (0..nibbles).rev() {
                let mut d = 0u32;
                for j in 0..4 {
                    if self.bit(k * 4 + j) == Bit::One {
                        d |= 1 << j;
                    }
                }
                if d != 0 || !s.is_empty() {
                    s.push(char::from_digit(d, 16).unwrap());
                }
            }
            if s.is_empty() {
                s.push('0');
            }
            return format!("0x{s}");
        }
        let first = self.bit(0);
        if (first == Bit::X || first == Bit::Z) && (0..self.width).all(|i| self.bit(i) == first) {
            return first.as_char().to_string();
        }
        let mut s = String::from("0b");
        for i in (0..self.width).rev() {
            s.push(self.bit(i).as_char());
        }
        s
    }

    fn known_zero(&self, w: usize) -> u64 {
        !self.val[w] & !self.unk[w]
    }

    fn known_one(&self, w: usize) -> u64 {
        self.val[w] & !self.unk[w]
    }

    fn from_masks(width: u32, ones: Vec<u64>, zeros: Vec<u64>) -> Value {
        let unk = ones.iter().zip(&zeros).map(|(o, z)| !(o | z)).collect();
        let mut out = Value { width, val: ones, unk };
        out.mask_top();
        out
    }

    pub fn bnot(&self) -> Value {
        let n = self.val.len();
        let ones = (0..n).map(|w| self.known_zero(w)).collect();
        let zeros = (0..n).map(|w| self.known_one(w)).collect();
        Value::from_masks(self.width, ones, zeros)
    }

    /// Bitwise `&`, `|`, `^` of equal-width values.
    fn bitwise(&self, o: &Value, op: Op) -> Value {
        debug_assert_eq!(self.width, o.width);
        let n = self.val.len();
        let mut ones = Vec::with_capacity(n);
        let mut zeros = Vec::with_capacity(n);
        for w in 0..n {
            let (a0, a1, b0, b1) = (self.known_zero(w), self.known_one(w), o.known_zero(w), o.known_one(w));
            let (r1, r0) = match op {
                Op::Band => (a1 & b1, a0 | b0),
                Op::Bor => (a1 | b1, a0 & b0),
                _ => ((a1 & b0) | (a0 & b1), (a0 & b0) | (a1 & b1)),
            };
            ones.push(r1);
            zeros.push(r0);
        }
        Value::from_masks(self.width, ones, zeros)
    }

    fn add_words(a: &[u64], b: &[u64], carry_in: bool) -> Vec<u64> {
        let mut carry = carry_in as u64;
        a.iter()
            .zip(b)
            .map(|(x, y)| {
                let (s1, c1) = x.overflowing_add(*y);
                let (s2, c2) = s1.overflowing_add(carry);
                carry = (c1 as u64) + (c2 as u64);
                s2
            })
            .collect()
    }

    fn arith(&self, o: &Value, op: Op) -> Value {
        debug_assert_eq!(self.width, o.width);
        if !self.is_known() || !o.is_known() {
            return Value::x(self.width);
        }
        let n = self.val.len();
        let val = match op {
            Op::Add => Value::add_words(&self.val, &o.val, false),
            Op::Sub => {
                let inv: Vec<u64> = o.val.iter().map(|w| !w).collect();
                Value::add_words(&self.val, &inv, true)
            }
            _ => {
                let mut r = vec![0u64; n];
                for i in 0..n {
                    let mut carry: u128 = 0;
                    for j in 0..(n - i) {
                        let cur = r[i + j] as u128 + (self.val[i] as u128) * (o.val[j] as u128) + carry;
                        r[i + j] = cur as u64;
                        carry = cur >> 64;
                    }
                }
                r
            }
        };
        let mut out = Value { width: self.width, val, unk: vec![0; n] };
        out.mask_top();
        out
    }

    pub fn neg(&self) -> Value {
        Value::zero(self.width).arith(self, Op::Sub)
    }

    /// Unsigned or two's complement ordering of equal-width known values.
    fn cmp_known(&self, o: &Value, signed: bool) -> std::cmp::Ordering {
        if signed && self.width > 0 {
            let (sa, sb) = (self.msb() == Bit::One, o.msb() == Bit::One);
            if sa != sb {
                return if sa { std::cmp::Ordering::Less } else { std::cmp::Ordering::Greater };
            }
        }
        for w in (0..self.val.len()).rev() {
            match self.val[w].cmp(&o.val[w]) {
                std::cmp::Ordering::Equal => continue,
                ord => return ord,
            }
        }
        std::cmp::Ordering::Equal
    }

    /// `==`: `0` when a known bit pair differs, else `x` when any bit is unknown.
    fn logic_eq(&self, o: &Value) -> Bit {
        let n = self.val.len();
        let mut unknown = false;
        for w in 0..n {
            let known = !self.unk[w] & !o.unk[w];
            if (self.val[w] ^ o.val[w]) & known != 0 {
                return Bit::Zero;
            }
            if self.unk[w] | o.unk[w] != 0 {
                unknown = true;
            }
        }
        if unknown {
            Bit::X
        } else {
            Bit::One
        }
    }

    fn shift(&self, amount: &Value, op: Op, signed: bool) -> Value {
        let w = self.width;
        let Some(n) = (if amount.is_known() { Some(amount.to_u64().unwrap_or(u64::MAX)) } else { None }) else {
            return Value::x(w);
        };
        let fill = if op == Op::Ashr && signed { self.msb() } else { Bit::Zero };
        let mut out = Value::filled(w, fill);
        for i in 0..w {
            let src = match op {
                Op::Shl => (i as u64).checked_sub(n),
                _ => (i as u64).checked_add(n).filter(|s| *s < w as u64),
            };
            match src {
                Some(s) => out.set_bit(i, self.bit(s as u32)),
                None if op == Op::Shl => out.set_bit(i, Bit::Zero),
                None => {}
            }
        }
        out
    }

    fn concat(parts: &[Value]) -> Value {
        let width: u32 = parts.iter().map(|p| p.width).sum();
        let mut out = Value::zero(width);
        let mut pos = 0;
        for p in parts.iter().rev() {
            for i in 0..p.width {
                out.set_bit(pos + i, p.bit(i));
            }
            pos += p.width;
        }
        out
    }

    fn reduce(&self, op: Op) -> Bit {
        let bits = (0..self.width).map(|i| self.bit(i));
        match op {
            Op::Redand => {
                let mut r = Bit::One;
                for b in bits {
                    match b {
                        Bit::Zero => return Bit::Zero,
                        Bit::One => {}
                        _ => r = Bit::X,
                    }
                }
                r
            }
            Op::Redor => {
                let mut r = Bit::Zero;
                for b in bits {
                    match b {
                        Bit::One => return Bit::One,
                        Bit::Zero => {}
                        _ => r = Bit::X,
                    }
                }
                r
            }
            _ => {
                let mut r = false;
                for b in bits {
                    match b {
                        Bit::One => r = !r,
                        Bit::Zero => {}
                        _ => return Bit::X,
                    }
                }
                if r {
                    Bit::One
                } else {
                    Bit::Zero
                }
            }
        }
    }

    /// `?:` with an unknown condition: bits where both sides agree and are known, else `x`.
    fn merge(&self, o: &Value) -> Value {
        let mut out = Value::x(self.width);
        for i in 0..self.width {
            let (a, b) = (self.bit(i), o.bit(i));
            if a == b && a.known() {
                out.set_bit(i, a);
            }
        }
        out
    }
}

/// A parsed SystemVerilog literal.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Literal {
    pub value: Value,
    pub signed: bool,
    /// Unbased unsized literal (`'0`, `'1`, `'x`, `'z`): fills its context width.
    pub fill: Option<Bit>,
}

fn digit_bits(c: char, bits_per: u32) -> Option<Vec<Bit>> {
    let all = |b: Bit| Some(vec![b; bits_per as usize]);
    match c {
        'x' | 'X' => all(Bit::X),
        'z' | 'Z' | '?' => all(Bit::Z),
        _ => {
            let d = c.to_digit(16)?;
            if d >= (1 << bits_per) {
                return None;
            }
            Some((0..bits_per).map(|i| if d >> i & 1 == 1 { Bit::One } else { Bit::Zero }).collect())
        }
    }
}

/// Decimal digits to bits, least significant first.
fn decimal_bits(digits: &str) -> Option<Vec<Bit>> {
    let mut limbs: Vec<u64> = vec![0];
    for c in digits.chars() {
        let d = c.to_digit(10)? as u128;
        let mut carry = d;
        for l in limbs.iter_mut() {
            let cur = (*l as u128) * 10 + carry;
            *l = cur as u64;
            carry = cur >> 64;
        }
        if carry != 0 {
            limbs.push(carry as u64);
        }
    }
    let mut bits: Vec<Bit> =
        (0..limbs.len() * 64).map(|i| if limbs[i / 64] >> (i % 64) & 1 == 1 { Bit::One } else { Bit::Zero }).collect();
    while bits.len() > 1 && bits.last() == Some(&Bit::Zero) {
        bits.pop();
    }
    Some(bits)
}

/// Parses SystemVerilog integer literal text: `32'h4`, `8'sb1x0z`, `'hff`,
/// `'0`, `'1`, `'x`, `'z`, `12`. Underscores and spaces are ignored.
pub fn parse_literal(text: &str) -> Result<Literal, String> {
    let bad = || format!("`{text}` is not a SystemVerilog integer literal");
    let s: String = text.chars().filter(|c| !c.is_whitespace() && *c != '_').collect();
    let Some(q) = s.find('\'') else {
        // Unsized decimal: signed, at least 32 bits.
        let bits = decimal_bits(&s).filter(|_| !s.is_empty()).ok_or_else(bad)?;
        let width = (bits.len() as u32).max(32);
        return Ok(Literal { value: Value::from_bits_lsb(&bits).resize(width, false), signed: true, fill: None });
    };
    let (size_text, rest) = (&s[..q], &s[q + 1..]);
    if size_text.is_empty() && rest.len() == 1 {
        let fill = match rest {
            "0" => Bit::Zero,
            "1" => Bit::One,
            "x" | "X" => Bit::X,
            "z" | "Z" | "?" => Bit::Z,
            _ => return Err(bad()),
        };
        return Ok(Literal { value: Value::filled(1, fill), signed: false, fill: Some(fill) });
    }
    let size: Option<u32> = if size_text.is_empty() {
        None
    } else {
        let n: u32 = size_text.parse().map_err(|_| bad())?;
        if n == 0 || n > MAX_WIDTH {
            return Err(format!("`{text}`: size must be between 1 and {MAX_WIDTH}"));
        }
        Some(n)
    };
    let mut chars = rest.chars();
    let mut base = chars.next().ok_or_else(bad)?;
    let signed = matches!(base, 's' | 'S');
    if signed {
        base = chars.next().ok_or_else(bad)?;
    }
    let digits: String = chars.collect();
    if digits.is_empty() {
        return Err(bad());
    }
    let mut bits: Vec<Bit> = match base.to_ascii_lowercase() {
        'b' | 'o' | 'h' => {
            let per = match base.to_ascii_lowercase() {
                'b' => 1,
                'o' => 3,
                _ => 4,
            };
            let mut out = Vec::new();
            for c in digits.chars().rev() {
                out.extend(digit_bits(c, per).ok_or_else(bad)?);
            }
            out
        }
        'd' => match digits.as_str() {
            "x" | "X" => vec![Bit::X],
            "z" | "Z" | "?" => vec![Bit::Z],
            _ => decimal_bits(&digits).ok_or_else(bad)?,
        },
        _ => return Err(bad()),
    };
    let width = size.unwrap_or_else(|| (bits.len() as u32).max(32));
    // A leading x or z extends as itself; anything else extends with 0.
    let top = *bits.last().unwrap();
    let ext = if matches!(top, Bit::X | Bit::Z) { top } else { Bit::Zero };
    bits.resize(width as usize, ext);
    Ok(Literal { value: Value::from_bits_lsb(&bits), signed, fill: None })
}

/// What evaluation needs from the design and the waveform: module-local
/// signal values at one time, declared widths and signedness.
pub trait Env {
    /// The signal's value, or why there is none (`no data ...`).
    fn value(&mut self, name: &str) -> Result<Value, String>;
    fn width(&self, name: &str) -> Option<u32>;
    fn signed(&self, name: &str) -> bool;
}

fn arg(args: &[Expr], i: usize, op: Op) -> Result<&Expr, String> {
    args.get(i).ok_or_else(|| format!("`{}` needs operand {}", op_name(op), i + 1))
}

/// Self-determined width of `e` (IEEE 1800 table 11-21).
pub fn self_width(e: &Expr, env: &dyn Env) -> Result<u32, String> {
    let w = match e {
        Expr::Sig { sig, bits: Some([m, l]) } => {
            let _ = sig;
            m.abs_diff(*l) + 1
        }
        Expr::Sig { sig, bits: None } => env.width(sig).ok_or_else(|| format!("unknown signal `{sig}`"))?,
        Expr::Const { value } => parse_literal(value)?.value.width(),
        Expr::Opaque { text, .. } => return Err(format!("opaque expression `{text}`")),
        Expr::Op { op, args } => match op {
            Op::Not | Op::And | Op::Or | Op::Eq | Op::Ne | Op::Ceq | Op::Cne | Op::Lt | Op::Le | Op::Gt | Op::Ge => 1,
            Op::Redand | Op::Redor | Op::Redxor | Op::Index => 1,
            Op::Bnot | Op::Neg | Op::Shl | Op::Shr | Op::Ashr => self_width(arg(args, 0, *op)?, env)?,
            Op::Band | Op::Bor | Op::Bxor | Op::Add | Op::Sub | Op::Mul => {
                self_width(arg(args, 0, *op)?, env)?.max(self_width(arg(args, 1, *op)?, env)?)
            }
            Op::Cond => self_width(arg(args, 1, *op)?, env)?.max(self_width(arg(args, 2, *op)?, env)?),
            Op::Concat => {
                let mut sum = 0u32;
                for a in args {
                    sum = sum.saturating_add(self_width(a, env)?);
                }
                sum
            }
            Op::Repl => {
                let count = repl_count(arg(args, 0, *op)?)?;
                let mut sum = 0u32;
                for a in &args[1..] {
                    sum = sum.saturating_add(self_width(a, env)?);
                }
                sum.saturating_mul(count)
            }
        },
    };
    if w > MAX_WIDTH {
        return Err(format!("expression width {w} exceeds {MAX_WIDTH} bits"));
    }
    Ok(w)
}

fn repl_count(e: &Expr) -> Result<u32, String> {
    match e {
        Expr::Const { value } => {
            let lit = parse_literal(value)?;
            lit.value
                .to_u64()
                .filter(|n| *n <= MAX_WIDTH as u64)
                .map(|n| n as u32)
                .ok_or_else(|| format!("replication count `{value}` is not a known constant"))
        }
        _ => Err("replication count is not a constant".into()),
    }
}

/// Whether `e` is a signed expression (all operands of the operator signed).
pub fn is_signed(e: &Expr, env: &dyn Env) -> bool {
    match e {
        Expr::Sig { sig, bits: None } => env.signed(sig),
        Expr::Sig { .. } | Expr::Opaque { .. } => false,
        Expr::Const { value } => parse_literal(value).map(|l| l.signed).unwrap_or(false),
        Expr::Op { op, args } => match op {
            Op::Bnot | Op::Neg | Op::Band | Op::Bor | Op::Bxor | Op::Add | Op::Sub | Op::Mul => {
                !args.is_empty() && args.iter().all(|a| is_signed(a, env))
            }
            Op::Cond => args.len() == 3 && is_signed(&args[1], env) && is_signed(&args[2], env),
            Op::Shl | Op::Shr | Op::Ashr => args.first().is_some_and(|a| is_signed(a, env)),
            _ => false,
        },
    }
}

/// Evaluates `e` in its own (self-determined) width.
pub fn eval(e: &Expr, env: &mut dyn Env) -> Result<Value, String> {
    let w = self_width(e, env)?;
    let s = is_signed(e, env);
    ev(e, env, w, s)
}

/// Evaluates `e` as the right-hand side of an assignment to a `width`-bit target.
pub fn eval_sized(e: &Expr, env: &mut dyn Env, width: u32) -> Result<Value, String> {
    let w = self_width(e, env)?.max(width);
    let s = is_signed(e, env);
    Ok(ev(e, env, w, s)?.resize(width, false))
}

/// Evaluates a condition to its truth value.
pub fn eval_truth(e: &Expr, env: &mut dyn Env) -> Result<Bit, String> {
    Ok(eval(e, env)?.truth())
}

/// Evaluates `e` in a context of width `w` and signedness `s`.
fn ev(e: &Expr, env: &mut dyn Env, w: u32, s: bool) -> Result<Value, String> {
    match e {
        Expr::Sig { sig, bits } => {
            let v = env.value(sig)?;
            let v = match bits {
                Some([m, l]) => v.slice(*m, *l),
                None => v,
            };
            Ok(v.resize(w, s))
        }
        Expr::Const { value } => {
            let lit = parse_literal(value)?;
            Ok(match lit.fill {
                Some(b) => Value::filled(w, b),
                None => lit.value.resize(w, s),
            })
        }
        Expr::Opaque { text, .. } => Err(format!("opaque expression `{text}`")),
        Expr::Op { op, args } => {
            let op = *op;
            let a0 = || arg(args, 0, op);
            let bit = |b: Bit| Value::from_bit(b).resize(w, false);
            Ok(match op {
                Op::Not => {
                    let t = eval(a0()?, env)?.truth();
                    bit(match t {
                        Bit::Zero => Bit::One,
                        Bit::One => Bit::Zero,
                        _ => Bit::X,
                    })
                }
                Op::And | Op::Or => {
                    // Every argument counts, should a graph hold more than two.
                    arg(args, 1, op)?;
                    let (dom, other) = if op == Op::And { (Bit::Zero, Bit::One) } else { (Bit::One, Bit::Zero) };
                    let mut all_other = true;
                    let mut any_dom = false;
                    for a in args {
                        let t = eval(a, env)?.truth();
                        any_dom |= t == dom;
                        all_other &= t == other;
                    }
                    bit(if any_dom {
                        dom
                    } else if all_other {
                        other
                    } else {
                        Bit::X
                    })
                }
                Op::Bnot => ev(a0()?, env, w, s)?.bnot(),
                Op::Neg => ev(a0()?, env, w, s)?.neg(),
                Op::Band | Op::Bor | Op::Bxor => {
                    let a = ev(a0()?, env, w, s)?;
                    let b = ev(arg(args, 1, op)?, env, w, s)?;
                    a.bitwise(&b, op)
                }
                Op::Add | Op::Sub | Op::Mul => {
                    let a = ev(a0()?, env, w, s)?;
                    let b = ev(arg(args, 1, op)?, env, w, s)?;
                    a.arith(&b, op)
                }
                Op::Eq | Op::Ne | Op::Ceq | Op::Cne | Op::Lt | Op::Le | Op::Gt | Op::Ge => {
                    let (ea, eb) = (a0()?, arg(args, 1, op)?);
                    let ow = self_width(ea, env)?.max(self_width(eb, env)?);
                    let os = is_signed(ea, env) && is_signed(eb, env);
                    let a = ev(ea, env, ow, os)?;
                    let b = ev(eb, env, ow, os)?;
                    let r = match op {
                        Op::Eq => a.logic_eq(&b),
                        Op::Ceq => bool_bit(a == b),
                        Op::Cne => bool_bit(a != b),
                        Op::Ne => match a.logic_eq(&b) {
                            Bit::One => Bit::Zero,
                            Bit::Zero => Bit::One,
                            _ => Bit::X,
                        },
                        _ if !a.is_known() || !b.is_known() => Bit::X,
                        _ => {
                            use std::cmp::Ordering::*;
                            let ord = a.cmp_known(&b, os);
                            let holds = match op {
                                Op::Lt => ord == Less,
                                Op::Le => ord != Greater,
                                Op::Gt => ord == Greater,
                                _ => ord != Less,
                            };
                            if holds {
                                Bit::One
                            } else {
                                Bit::Zero
                            }
                        }
                    };
                    bit(r)
                }
                Op::Shl | Op::Shr | Op::Ashr => {
                    let a = ev(a0()?, env, w, s)?;
                    let n = eval(arg(args, 1, op)?, env)?;
                    a.shift(&n, op, s)
                }
                Op::Concat => {
                    let parts = args.iter().map(|a| eval(a, env)).collect::<Result<Vec<_>, _>>()?;
                    Value::concat(&parts).resize(w, false)
                }
                Op::Repl => {
                    let count = repl_count(a0()?)?;
                    let parts = args[1..].iter().map(|a| eval(a, env)).collect::<Result<Vec<_>, _>>()?;
                    let one = Value::concat(&parts);
                    let all: Vec<Value> = (0..count).map(|_| one.clone()).collect();
                    Value::concat(&all).resize(w, false)
                }
                Op::Cond => {
                    let c = eval(a0()?, env)?.truth();
                    match c {
                        Bit::One => ev(arg(args, 1, op)?, env, w, s)?,
                        Bit::Zero => ev(arg(args, 2, op)?, env, w, s)?,
                        _ => {
                            let a = ev(arg(args, 1, op)?, env, w, s)?;
                            let b = ev(arg(args, 2, op)?, env, w, s)?;
                            a.merge(&b)
                        }
                    }
                }
                Op::Redand | Op::Redor | Op::Redxor => bit(eval(a0()?, env)?.reduce(op)),
                Op::Index => {
                    let v = eval(a0()?, env)?;
                    let i = eval(arg(args, 1, op)?, env)?;
                    bit(match i.to_u64() {
                        Some(i) if i < v.width() as u64 => v.bit(i as u32),
                        _ => Bit::X,
                    })
                }
            })
        }
    }
}

fn bool_bit(b: bool) -> Bit {
    if b {
        Bit::One
    } else {
        Bit::Zero
    }
}

pub fn op_name(op: Op) -> &'static str {
    match op {
        Op::Not => "!",
        Op::Bnot => "~",
        Op::Neg => "-",
        Op::And => "&&",
        Op::Or => "||",
        Op::Band => "&",
        Op::Bor => "|",
        Op::Bxor => "^",
        Op::Eq => "==",
        Op::Ne => "!=",
        Op::Ceq => "===",
        Op::Cne => "!==",
        Op::Lt => "<",
        Op::Le => "<=",
        Op::Gt => ">",
        Op::Ge => ">=",
        Op::Add => "+",
        Op::Sub => "-",
        Op::Mul => "*",
        Op::Shl => "<<",
        Op::Shr => ">>",
        Op::Ashr => ">>>",
        Op::Concat => "{}",
        Op::Repl => "{{}}",
        Op::Cond => "?:",
        Op::Redand => "&",
        Op::Redor => "|",
        Op::Redxor => "^",
        Op::Index => "[]",
    }
}

/// SystemVerilog-like text of an expression, for trace output.
pub fn expr_text(e: &Expr) -> String {
    fn wrap(e: &Expr) -> String {
        match e {
            Expr::Op { op, .. } if !matches!(op, Op::Concat | Op::Repl | Op::Index) => format!("({})", expr_text(e)),
            _ => expr_text(e),
        }
    }
    match e {
        Expr::Sig { sig, bits: None } => sig.clone(),
        Expr::Sig { sig, bits: Some([m, l]) } if m == l => format!("{sig}[{m}]"),
        Expr::Sig { sig, bits: Some([m, l]) } => format!("{sig}[{m}:{l}]"),
        Expr::Const { value } => value.clone(),
        Expr::Opaque { text, .. } => text.clone(),
        Expr::Op { op, args } => {
            let a: Vec<String> = args.iter().map(wrap).collect();
            let get = |i: usize| a.get(i).cloned().unwrap_or_else(|| "?".into());
            match op {
                Op::Not | Op::Bnot | Op::Neg | Op::Redand | Op::Redor | Op::Redxor => {
                    format!("{}{}", op_name(*op), get(0))
                }
                Op::Concat => format!("{{{}}}", args.iter().map(expr_text).collect::<Vec<_>>().join(", ")),
                Op::Repl => format!(
                    "{{{}{{{}}}}}",
                    args.first().map(expr_text).unwrap_or_default(),
                    args.iter().skip(1).map(expr_text).collect::<Vec<_>>().join(", ")
                ),
                Op::Cond => format!("{} ? {} : {}", get(0), get(1), get(2)),
                Op::Index => format!("{}[{}]", get(0), args.get(1).map(expr_text).unwrap_or_default()),
                _ => format!("{} {} {}", get(0), op_name(*op), get(1)),
            }
        }
    }
}

#[cfg(test)]
mod tests;
