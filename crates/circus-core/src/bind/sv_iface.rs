//! SystemVerilog `interface` subset reader and writer.
//!
//! Reads and writes the editable subset of SystemVerilog `interface`
//! declarations (WASM-safe: no slang, no process, no filesystem):
//!
//! ```systemverilog
//! interface stream (input logic clk, input logic rst_n);
//!   logic valid;
//!   logic ready;
//!   logic [7:0] data;
//!   modport initiator (input clk, rst_n, output valid, input ready, output data);
//!   modport target (input clk, rst_n, input valid, output ready, input data);
//! endinterface
//! ```

use crate::bind::iface::{reset_active_from_name, role_from_name, IfaceSignal, InterfaceType, SignalDir};
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, BTreeSet};
use std::fmt;
use std::ops::Range;

/// One SystemVerilog `interface` accepted by the editable subset.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct SvInterface {
    pub iface: InterfaceType,
    pub modports: [String; 2],
    /// Byte range from `interface` to the end of `endinterface` (plus an
    /// optional `: name` label).
    pub span: Range<usize>,
}

/// An `interface ... endinterface` block outside the editable subset.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct SvIfaceError {
    pub name: String,
    pub span: Range<usize>,
    pub message: String,
}

impl fmt::Display for SvIfaceError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.message)
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
enum TokKind<'a> {
    Ident(&'a str),
    Number(&'a str),
    Directive(&'a str),
    String,
    Punct(char),
}

#[derive(Debug, Clone)]
struct Tok<'a> {
    kind: TokKind<'a>,
    span: Range<usize>,
    line: u32,
}

impl<'a> Tok<'a> {
    fn ident(&self) -> Option<&'a str> {
        match self.kind {
            TokKind::Ident(s) => Some(s),
            _ => None,
        }
    }

    fn is_punct(&self, c: char) -> bool {
        self.kind == TokKind::Punct(c)
    }

    fn text<'t>(&self, src: &'t str) -> &'t str {
        &src[self.span.clone()]
    }
}

fn is_ident_start(b: u8) -> bool {
    b.is_ascii_alphabetic() || b == b'_'
}

fn is_ident_cont(b: u8) -> bool {
    b.is_ascii_alphanumeric() || b == b'_' || b == b'$'
}

/// Tokenizes `text`, skipping `//` and `/* */` comments.
fn lex(text: &str) -> Vec<Tok<'_>> {
    let bytes = text.as_bytes();
    let len = bytes.len();
    let mut i = 0;
    let mut line: u32 = 1;
    let mut out = Vec::new();
    while i < len {
        let b = bytes[i];
        if b.is_ascii_whitespace() {
            if b == b'\n' {
                line += 1;
            }
            i += 1;
            continue;
        }
        // Line comment.
        if b == b'/' && i + 1 < len && bytes[i + 1] == b'/' {
            i += 2;
            while i < len && bytes[i] != b'\n' {
                i += 1;
            }
            continue;
        }
        // Block comment.
        if b == b'/' && i + 1 < len && bytes[i + 1] == b'*' {
            i += 2;
            while i < len {
                if bytes[i] == b'\n' {
                    line += 1;
                }
                if bytes[i] == b'*' && i + 1 < len && bytes[i + 1] == b'/' {
                    i += 2;
                    break;
                }
                i += 1;
            }
            continue;
        }
        // String literal.
        if b == b'"' {
            let start = i;
            let start_line = line;
            i += 1;
            while i < len {
                if bytes[i] == b'\\' && i + 1 < len {
                    if bytes[i + 1] == b'\n' {
                        line += 1;
                    }
                    i += 2;
                    continue;
                }
                if bytes[i] == b'\n' {
                    line += 1;
                }
                if bytes[i] == b'"' {
                    i += 1;
                    break;
                }
                i += 1;
            }
            out.push(Tok { kind: TokKind::String, span: start..i, line: start_line });
            continue;
        }
        // Compiler directive (`timescale, `ifdef, ...).
        if b == b'`' {
            let start = i;
            let start_line = line;
            i += 1;
            while i < len && is_ident_cont(bytes[i]) {
                i += 1;
            }
            out.push(Tok { kind: TokKind::Directive(&text[start..i]), span: start..i, line: start_line });
            continue;
        }
        // Identifier or keyword.
        if is_ident_start(b) {
            let start = i;
            i += 1;
            while i < len && is_ident_cont(bytes[i]) {
                i += 1;
            }
            out.push(Tok { kind: TokKind::Ident(&text[start..i]), span: start..i, line });
            continue;
        }
        // Number literal.
        if b.is_ascii_digit() {
            let start = i;
            i += 1;
            while i < len && (bytes[i].is_ascii_alphanumeric() || bytes[i] == b'_' || bytes[i] == b'\'') {
                i += 1;
            }
            out.push(Tok { kind: TokKind::Number(&text[start..i]), span: start..i, line });
            continue;
        }
        // Single-character punctuation (UTF-8 safe).
        let ch = text[i..].chars().next().expect("i < len");
        let start = i;
        i += ch.len_utf8();
        out.push(Tok { kind: TokKind::Punct(ch), span: start..i, line });
    }
    out
}

/// Skips tokens belonging to a top-level compiler directive line (including `\`
/// line continuations for `` `define ``).
fn skip_directive_line(tokens: &[Tok<'_>], text: &str, mut idx: usize) -> usize {
    let dir_line = tokens[idx].line;
    let is_define = tokens[idx].kind == TokKind::Directive("`define");
    idx += 1;
    let mut cur_line = dir_line;
    while idx < tokens.len() {
        if tokens[idx].line > cur_line {
            if is_define {
                // Check whether the previous line ended with a backslash continuation.
                let prev_end = tokens[idx - 1].span.end;
                let between = &text[prev_end..tokens[idx].span.start];
                let mut lines_iter = between.split('\n');
                let rest_of_prev = lines_iter.next().unwrap_or("");
                if rest_of_prev.trim_end().ends_with('\\') {
                    cur_line = tokens[idx].line;
                    idx += 1;
                    continue;
                }
            }
            break;
        }
        idx += 1;
    }
    idx
}

/// Finds every `interface ... endinterface` in `text`. Comments, strings,
/// compiler directives and non-interface blocks (such as modules) are skipped.
pub fn read(text: &str) -> Vec<Result<SvInterface, SvIfaceError>> {
    let tokens = lex(text);
    let mut out = Vec::new();
    let mut skip_stack: Vec<&str> = Vec::new();
    let mut i = 0;
    while i < tokens.len() {
        if matches!(tokens[i].kind, TokKind::Directive(_)) {
            i = skip_directive_line(&tokens, text, i);
            continue;
        }
        let prev_ident = if i > 0 { tokens[i - 1].ident() } else { None };
        let non_def_prefix = matches!(prev_ident, Some("extern" | "virtual" | "typedef"));
        if let Some(word) = tokens[i].ident() {
            if let Some(&expected_end) = skip_stack.last() {
                if word == expected_end {
                    skip_stack.pop();
                    i += 1;
                    continue;
                }
                if !non_def_prefix {
                    match word {
                        "module" | "macromodule" => skip_stack.push("endmodule"),
                        "class" => skip_stack.push("endclass"),
                        "package" => skip_stack.push("endpackage"),
                        "program" => skip_stack.push("endprogram"),
                        "checker" => skip_stack.push("endchecker"),
                        _ => {}
                    }
                }
                i += 1;
                continue;
            }
            if !non_def_prefix {
                match word {
                    "module" | "macromodule" => {
                        skip_stack.push("endmodule");
                        i += 1;
                        continue;
                    }
                    "class" => {
                        skip_stack.push("endclass");
                        i += 1;
                        continue;
                    }
                    "package" => {
                        skip_stack.push("endpackage");
                        i += 1;
                        continue;
                    }
                    "program" => {
                        skip_stack.push("endprogram");
                        i += 1;
                        continue;
                    }
                    "checker" => {
                        skip_stack.push("endchecker");
                        i += 1;
                        continue;
                    }
                    "interface" => {
                        // `interface class ... endclass` is an OOP interface class, not an SV interface.
                        if tokens.get(i + 1).and_then(Tok::ident) == Some("class") {
                            skip_stack.push("endclass");
                            i += 2;
                            continue;
                        }
                        let start_idx = i;
                        let start_byte = tokens[i].span.start;
                        let start_line = tokens[i].line;
                        let mut end_idx = None;
                        let mut j = i + 1;
                        while j < tokens.len() {
                            if tokens[j].ident() == Some("endinterface") {
                                end_idx = Some(j);
                                break;
                            }
                            j += 1;
                        }
                        match end_idx {
                            None => {
                                let name = tokens.get(start_idx + 1).and_then(Tok::ident).unwrap_or("").to_string();
                                let label = if name.is_empty() { String::new() } else { format!("{name} ") };
                                out.push(Err(SvIfaceError {
                                    name,
                                    span: start_byte..text.len(),
                                    message: format!("interface {label}line {start_line}: missing endinterface; edit it as text"),
                                }));
                                break;
                            }
                            Some(ej) => {
                                let mut end_byte = tokens[ej].span.end;
                                let mut next_i = ej + 1;
                                // Optional `: label` after `endinterface`.
                                if tokens.get(ej + 1).is_some_and(|t| t.is_punct(':')) && tokens.get(ej + 2).and_then(Tok::ident).is_some()
                                {
                                    end_byte = tokens[ej + 2].span.end;
                                    next_i = ej + 3;
                                }
                                out.push(parse_interface(text, &tokens[start_idx..=ej], start_byte..end_byte));
                                i = next_i;
                                continue;
                            }
                        }
                    }
                    _ => {}
                }
            }
        }
        i += 1;
    }
    out
}

/// True when `text` contains at least one top-level `module` (or `macromodule`)
/// declaration outside comments, strings, directives and interfaces.
pub fn has_modules(text: &str) -> bool {
    let tokens = lex(text);
    let mut skip_stack: Vec<&str> = Vec::new();
    let mut i = 0;
    while i < tokens.len() {
        if matches!(tokens[i].kind, TokKind::Directive(_)) {
            i = skip_directive_line(&tokens, text, i);
            continue;
        }
        let prev_ident = if i > 0 { tokens[i - 1].ident() } else { None };
        let non_def_prefix = matches!(prev_ident, Some("extern" | "virtual" | "typedef"));
        if let Some(word) = tokens[i].ident() {
            if let Some(&expected_end) = skip_stack.last() {
                if word == expected_end {
                    skip_stack.pop();
                }
                i += 1;
                continue;
            }
            if !non_def_prefix {
                match word {
                    "module" | "macromodule" => return true,
                    "interface" => {
                        if tokens.get(i + 1).and_then(Tok::ident) == Some("class") {
                            skip_stack.push("endclass");
                            i += 2;
                            continue;
                        }
                        skip_stack.push("endinterface");
                    }
                    "class" => skip_stack.push("endclass"),
                    "package" => skip_stack.push("endpackage"),
                    "program" => skip_stack.push("endprogram"),
                    "checker" => skip_stack.push("endchecker"),
                    _ => {}
                }
            }
        }
        i += 1;
    }
    false
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum MpDir {
    In,
    Out,
}

struct Modport {
    name: String,
    line: u32,
    entries: BTreeMap<String, MpDir>,
}

fn parse_interface(text: &str, toks: &[Tok<'_>], span: Range<usize>) -> Result<SvInterface, SvIfaceError> {
    let start_line = toks[0].line;
    let body_end = toks.len() - 1; // index of `endinterface`
    let mut pos = 1;

    let mk_err = |name: &str, line: u32, msg: String| -> SvIfaceError {
        let label = if name.is_empty() { String::new() } else { format!("{name} ") };
        SvIfaceError { name: name.to_string(), span: span.clone(), message: format!("interface {label}line {line}: {msg}") }
    };

    // Interface name.
    if pos >= body_end {
        return Err(mk_err("", start_line, "missing interface name".into()));
    }
    let name = match toks[pos].ident() {
        Some(kw @ ("automatic" | "static")) => {
            return Err(mk_err("", toks[pos].line, format!("lifetime qualifier `{kw}` is not supported in the editor; edit it as text")));
        }
        Some(n) => {
            pos += 1;
            n
        }
        None => {
            return Err(mk_err("", toks[pos].line, format!("expected interface name, found `{}`", toks[pos].text(text))));
        }
    };

    // Optional parameter list `#(...)` is rejected.
    if pos < body_end && toks[pos].is_punct('#') {
        return Err(mk_err(name, toks[pos].line, "parameters are not supported in the editor; edit it as text".into()));
    }

    // Optional header port list `(...)`.
    let (clock, reset, has_header_ports) = if pos < body_end && toks[pos].is_punct('(') {
        let open_line = toks[pos].line;
        pos += 1;
        let mut ports: Vec<(String, u32)> = Vec::new();
        let mut saw_input = false;
        while pos < body_end && !toks[pos].is_punct(')') {
            let port_line = toks[pos].line;
            match toks[pos].ident() {
                Some("input") => {
                    saw_input = true;
                    pos += 1;
                }
                Some(d @ ("output" | "inout" | "ref")) => {
                    return Err(mk_err(
                        name,
                        port_line,
                        format!(
                            "header port direction `{d}` is not supported in the editor (only `input` clock and reset); edit it as text"
                        ),
                    ));
                }
                _ if !saw_input => {
                    return Err(mk_err(
                        name,
                        port_line,
                        "header ports must declare `input logic|wire|bit NAME` (clock and reset); edit it as text".into(),
                    ));
                }
                _ => {}
            }
            // Optional type: `logic | wire | bit`.
            if pos < body_end {
                match toks[pos].ident() {
                    Some("logic" | "wire" | "bit") => pos += 1,
                    Some(t @ ("signed" | "unsigned")) => {
                        return Err(mk_err(
                            name,
                            toks[pos].line,
                            format!("header port qualifier `{t}` is not supported in the editor; edit it as text"),
                        ));
                    }
                    _ => {}
                }
            }
            if pos < body_end && toks[pos].is_punct('[') {
                return Err(mk_err(name, toks[pos].line, "ranged header ports are not supported in the editor; edit it as text".into()));
            }
            let Some(pname) = toks.get(pos).and_then(Tok::ident) else {
                let l = toks.get(pos).map_or(open_line, |t| t.line);
                return Err(mk_err(name, l, "expected port name in interface header; edit it as text".into()));
            };
            if matches!(pname, "logic" | "wire" | "bit" | "input" | "output" | "inout" | "ref") {
                return Err(mk_err(name, toks[pos].line, format!("expected port name, found `{pname}`; edit it as text")));
            }
            ports.push((pname.to_string(), toks[pos].line));
            pos += 1;
            if pos < body_end && toks[pos].is_punct('[') {
                return Err(mk_err(name, toks[pos].line, "array header ports are not supported in the editor; edit it as text".into()));
            }
            if pos < body_end && toks[pos].is_punct('=') {
                return Err(mk_err(
                    name,
                    toks[pos].line,
                    "default header port values are not supported in the editor; edit it as text".into(),
                ));
            }
            if pos < body_end && toks[pos].is_punct(',') {
                pos += 1;
                if pos < body_end && toks[pos].is_punct(')') {
                    return Err(mk_err(name, toks[pos].line, "trailing comma in header port list; edit it as text".into()));
                }
            } else if pos < body_end && !toks[pos].is_punct(')') {
                return Err(mk_err(
                    name,
                    toks[pos].line,
                    format!("unexpected `{}` in interface header; edit it as text", toks[pos].text(text)),
                ));
            }
        }
        if pos >= body_end || !toks[pos].is_punct(')') {
            return Err(mk_err(name, open_line, "unclosed interface header port list; edit it as text".into()));
        }
        pos += 1;
        match ports.as_slice() {
            [] => ("clk".to_string(), "rst_n".to_string(), false),
            [(c, _), (r, rl)] => {
                if c == r {
                    return Err(mk_err(name, *rl, format!("clock and reset have the same name `{c}`")));
                }
                (c.clone(), r.clone(), true)
            }
            _ => {
                return Err(mk_err(
                    name,
                    open_line,
                    format!(
                        "header has {} port{}; expected either no ports or exactly two inputs (clock and reset); edit it as text",
                        ports.len(),
                        if ports.len() == 1 { "" } else { "s" }
                    ),
                ));
            }
        }
    } else {
        ("clk".to_string(), "rst_n".to_string(), false)
    };

    if pos >= body_end || !toks[pos].is_punct(';') {
        let l = toks.get(pos).map_or(start_line, |t| t.line);
        return Err(mk_err(name, l, "expected `;` after interface header; edit it as text".into()));
    }
    pos += 1;

    // Body items: signal declarations and modports.
    let mut signals: Vec<(String, u32)> = Vec::new();
    let mut signal_names: BTreeSet<String> = BTreeSet::new();
    let mut body_cr_declared: BTreeSet<String> = BTreeSet::new();
    let mut modports: Vec<Modport> = Vec::new();

    while pos < body_end {
        let line = toks[pos].line;
        match &toks[pos].kind {
            TokKind::Directive(d) => {
                return Err(mk_err(name, line, format!("preprocessor directive `{d}` is not supported in the editor; edit it as text")));
            }
            TokKind::Ident("logic" | "wire" | "bit") => {
                pos += 1;
                if pos < body_end && matches!(toks[pos].ident(), Some("signed" | "unsigned")) {
                    return Err(mk_err(
                        name,
                        toks[pos].line,
                        format!("`{}` signals are not supported in the editor; edit it as text", toks[pos].text(text)),
                    ));
                }
                // Optional `[msb:0]`.
                let width = if pos < body_end && toks[pos].is_punct('[') {
                    let w_line = toks[pos].line;
                    pos += 1;
                    let msb_tok = toks.get(pos);
                    let colon_tok = toks.get(pos + 1);
                    let lsb_tok = toks.get(pos + 2);
                    let close_tok = toks.get(pos + 3);
                    let msb = match (msb_tok, colon_tok, lsb_tok, close_tok) {
                        (Some(Tok { kind: TokKind::Number(m), .. }), Some(c), Some(Tok { kind: TokKind::Number("0"), .. }), Some(cl))
                            if c.is_punct(':') && cl.is_punct(']') =>
                        {
                            match m.parse::<u32>() {
                                Ok(v) if v < (1 << 16) => {
                                    pos += 4;
                                    v
                                }
                                _ => {
                                    return Err(mk_err(name, w_line, "width must be a numeric range [msb:0]; edit it as text".into()));
                                }
                            }
                        }
                        _ => {
                            return Err(mk_err(name, w_line, "width must be a numeric range [msb:0]; edit it as text".into()));
                        }
                    };
                    if pos < body_end && toks[pos].is_punct('[') {
                        return Err(mk_err(
                            name,
                            toks[pos].line,
                            "multi-dimensional signals are not supported in the editor; edit it as text".into(),
                        ));
                    }
                    msb + 1
                } else {
                    1
                };

                // One or more comma-separated signal names, ending with `;`.
                let mut count = 0;
                loop {
                    let Some(sig) = toks.get(pos).and_then(Tok::ident) else {
                        let l = toks.get(pos).map_or(line, |t| t.line);
                        return Err(mk_err(name, l, "expected signal name; edit it as text".into()));
                    };
                    let sig_line = toks[pos].line;
                    pos += 1;
                    if pos < body_end && toks[pos].is_punct('[') {
                        return Err(mk_err(
                            name,
                            toks[pos].line,
                            "unpacked arrays are not supported in the editor; edit it as text".into(),
                        ));
                    }
                    if pos < body_end && toks[pos].is_punct('=') {
                        return Err(mk_err(
                            name,
                            toks[pos].line,
                            "signal initializers are not supported in the editor; edit it as text".into(),
                        ));
                    }
                    if !has_header_ports && width == 1 && (sig == clock || sig == reset) {
                        if !body_cr_declared.insert(sig.to_string()) {
                            return Err(mk_err(name, sig_line, format!("signal `{sig}` is declared twice")));
                        }
                    } else if sig == clock || sig == reset {
                        return Err(mk_err(name, sig_line, format!("signal `{sig}` clashes with interface clock or reset")));
                    } else {
                        if !signal_names.insert(sig.to_string()) {
                            return Err(mk_err(name, sig_line, format!("signal `{sig}` is declared twice")));
                        }
                        signals.push((sig.to_string(), width));
                    }
                    count += 1;
                    if pos < body_end && toks[pos].is_punct(',') {
                        pos += 1;
                        continue;
                    }
                    break;
                }
                if count == 0 || pos >= body_end || !toks[pos].is_punct(';') {
                    let l = toks.get(pos).map_or(line, |t| t.line);
                    return Err(mk_err(name, l, "expected `;` after signal declaration; edit it as text".into()));
                }
                pos += 1;
            }
            TokKind::Ident("modport") => {
                pos += 1;
                let Some(mp_name) = toks.get(pos).and_then(Tok::ident) else {
                    return Err(mk_err(name, line, "expected modport name; edit it as text".into()));
                };
                let mp_line = toks[pos].line;
                pos += 1;
                if pos >= body_end || !toks[pos].is_punct('(') {
                    return Err(mk_err(name, mp_line, format!("expected `(` after modport `{mp_name}`; edit it as text")));
                }
                pos += 1;
                let mut entries: BTreeMap<String, MpDir> = BTreeMap::new();
                let mut cur_dir: Option<MpDir> = None;
                while pos < body_end && !toks[pos].is_punct(')') {
                    let eline = toks[pos].line;
                    match toks[pos].ident() {
                        Some("input") => {
                            cur_dir = Some(MpDir::In);
                            pos += 1;
                        }
                        Some("output") => {
                            cur_dir = Some(MpDir::Out);
                            pos += 1;
                        }
                        Some(bad @ ("inout" | "ref" | "clocking" | "import" | "export")) => {
                            return Err(mk_err(name, eline, format!("modport `{bad}` is not supported in the editor; edit it as text")));
                        }
                        _ => {}
                    }
                    if pos < body_end && toks[pos].is_punct('.') {
                        return Err(mk_err(
                            name,
                            toks[pos].line,
                            "modport port expressions are not supported in the editor; edit it as text".into(),
                        ));
                    }
                    let Some(dir) = cur_dir else {
                        return Err(mk_err(
                            name,
                            eline,
                            format!("modport `{mp_name}` signal must start with `input` or `output`; edit it as text"),
                        ));
                    };
                    let Some(sig) = toks.get(pos).and_then(Tok::ident) else {
                        let l = toks.get(pos).map_or(eline, |t| t.line);
                        return Err(mk_err(name, l, format!("expected signal name in modport `{mp_name}`; edit it as text")));
                    };
                    let sig_line = toks[pos].line;
                    pos += 1;
                    if entries.insert(sig.to_string(), dir).is_some() {
                        return Err(mk_err(name, sig_line, format!("modport `{mp_name}` lists `{sig}` twice")));
                    }
                    if pos < body_end && toks[pos].is_punct(',') {
                        pos += 1;
                        if pos < body_end && toks[pos].is_punct(')') {
                            return Err(mk_err(name, toks[pos].line, format!("trailing comma in modport `{mp_name}`; edit it as text")));
                        }
                    } else if pos < body_end && !toks[pos].is_punct(')') {
                        return Err(mk_err(
                            name,
                            toks[pos].line,
                            format!("unexpected `{}` in modport `{mp_name}`; edit it as text", toks[pos].text(text)),
                        ));
                    }
                }
                if pos >= body_end || !toks[pos].is_punct(')') {
                    return Err(mk_err(name, mp_line, format!("unclosed modport `{mp_name}`; edit it as text")));
                }
                pos += 1;
                if pos >= body_end || !toks[pos].is_punct(';') {
                    return Err(mk_err(name, mp_line, format!("expected `;` after modport `{mp_name}`; edit it as text")));
                }
                pos += 1;
                modports.push(Modport { name: mp_name.to_string(), line: mp_line, entries });
            }
            TokKind::Ident("parameter" | "localparam" | "defparam") => {
                return Err(mk_err(name, line, "parameters are not supported in the editor; edit it as text".into()));
            }
            TokKind::Ident(kw @ ("always" | "always_ff" | "always_comb" | "always_latch" | "initial" | "final" | "assign")) => {
                return Err(mk_err(name, line, format!("`{kw}` blocks are not supported in the editor; edit it as text")));
            }
            TokKind::Ident(kw @ ("function" | "task")) => {
                return Err(mk_err(name, line, format!("`{kw}` declarations are not supported in the editor; edit it as text")));
            }
            TokKind::Ident("clocking") => {
                return Err(mk_err(name, line, "clocking blocks are not supported in the editor; edit it as text".into()));
            }
            TokKind::Ident(kw @ ("generate" | "genvar" | "for" | "if")) => {
                return Err(mk_err(name, line, format!("generate constructs (`{kw}`) are not supported in the editor; edit it as text")));
            }
            TokKind::Ident(kw @ ("typedef" | "struct" | "enum" | "union" | "import" | "export")) => {
                return Err(mk_err(name, line, format!("`{kw}` is not supported in the editor; edit it as text")));
            }
            TokKind::Ident(kw @ ("assert" | "property" | "sequence" | "cover")) => {
                return Err(mk_err(name, line, format!("assertions (`{kw}`) are not supported in the editor; edit it as text")));
            }
            _ => {
                return Err(mk_err(name, line, format!("unsupported construct `{}`; edit it as text", toks[pos].text(text))));
            }
        }
    }

    if signals.is_empty() {
        return Err(mk_err(name, start_line, "interface has no signals".into()));
    }
    if modports.len() != 2 {
        return Err(mk_err(name, start_line, format!("expected exactly 2 modports, found {}; edit it as text", modports.len())));
    }
    if modports[0].name == modports[1].name {
        return Err(mk_err(name, modports[1].line, format!("modport `{}` is declared twice", modports[1].name)));
    }

    // Validate clock & reset in both modports.
    for cr in [&clock, &reset] {
        let required = has_header_ports || body_cr_declared.contains(cr);
        let d0 = modports[0].entries.get(cr).copied();
        let d1 = modports[1].entries.get(cr).copied();
        for (mp, d) in [(&modports[0], d0), (&modports[1], d1)] {
            if d == Some(MpDir::Out) {
                return Err(mk_err(name, mp.line, format!("modport `{}` must list `{cr}` as `input`, not `output`", mp.name)));
            }
            if required && d.is_none() {
                return Err(mk_err(name, mp.line, format!("modport `{}` must list `{cr}` as `input`", mp.name)));
            }
        }
        if d0 != d1 {
            return Err(mk_err(
                name,
                modports[1].line,
                format!("modports `{}` and `{}` disagree on `{cr}`", modports[0].name, modports[1].name),
            ));
        }
    }

    // Validate signals in both modports: no unknown signals, every signal listed once, complementary directions.
    for mp in &modports {
        for sig in mp.entries.keys() {
            if sig != &clock && sig != &reset && !signal_names.contains(sig) {
                return Err(mk_err(name, mp.line, format!("modport `{}` lists undeclared signal `{sig}`", mp.name)));
            }
        }
    }
    let mut iface_signals = Vec::with_capacity(signals.len());
    for (sig, width) in signals {
        let Some(&d0) = modports[0].entries.get(&sig) else {
            return Err(mk_err(name, modports[0].line, format!("modport `{}` does not list signal `{sig}`", modports[0].name)));
        };
        let Some(&d1) = modports[1].entries.get(&sig) else {
            return Err(mk_err(name, modports[1].line, format!("modport `{}` does not list signal `{sig}`", modports[1].name)));
        };
        if d0 == d1 {
            return Err(mk_err(
                name,
                modports[1].line,
                format!("modports `{}` and `{}` are not complementary on `{sig}`", modports[0].name, modports[1].name),
            ));
        }
        let dir = match d0 {
            MpDir::Out => SignalDir::Out,
            MpDir::In => SignalDir::In,
        };
        iface_signals.push(IfaceSignal { role: role_from_name(&sig), name: sig, dir, width });
    }

    let mp_names = [modports[0].name.clone(), modports[1].name.clone()];
    let iface = InterfaceType {
        name: name.to_string(),
        clock,
        reset: reset.clone(),
        reset_active: reset_active_from_name(&reset),
        signals: iface_signals,
        modports: mp_names.clone(),
    };
    Ok(SvInterface { iface, modports: mp_names, span })
}

/// Writes `iface` as SystemVerilog in the editable subset (2-space indent,
/// one signal per line, no timescale or file header comment).
pub fn write(iface: &InterfaceType, modports: &[String; 2]) -> String {
    let mut s = format!("interface {} (input logic {}, input logic {});\n", iface.name, iface.clock, iface.reset);
    for sig in &iface.signals {
        let ty = if sig.width <= 1 { "logic".to_string() } else { format!("logic [{}:0]", sig.width - 1) };
        s.push_str(&format!("  {ty} {};\n", sig.name));
    }
    for (idx, mp) in modports.iter().enumerate() {
        let is_initiator = idx == 0;
        let mut groups: Vec<String> = vec![format!("input {}, {}", iface.clock, iface.reset)];
        for sig in &iface.signals {
            let drives = (sig.dir == SignalDir::Out) == is_initiator;
            groups.push(format!("{} {}", if drives { "output" } else { "input" }, sig.name));
        }
        s.push_str(&format!("  modport {mp} ({});\n", groups.join(", ")));
    }
    s.push_str("endinterface\n");
    s
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::bind::iface::{Active, Role};

    const STREAM: &str = "\
interface stream (input logic clk, input logic rst_n);
  logic valid;
  logic ready;
  logic [7:0] data;
  modport initiator (input clk, rst_n, output valid, input ready, output data);
  modport target (input clk, rst_n, input valid, output ready, input data);
endinterface
";

    #[test]
    fn round_trip_canonical() {
        let res = read(STREAM);
        assert_eq!(res.len(), 1);
        let sv = res[0].as_ref().unwrap();
        assert_eq!(sv.iface.name, "stream");
        assert_eq!(sv.iface.clock, "clk");
        assert_eq!(sv.iface.reset, "rst_n");
        assert_eq!(sv.iface.reset_active, Active::Low);
        assert_eq!(sv.modports, ["initiator", "target"]);
        assert_eq!(sv.iface.modports, ["initiator", "target"]);
        assert_eq!(
            sv.iface.signals,
            vec![
                IfaceSignal { name: "valid".into(), role: Role::Valid, dir: SignalDir::Out, width: 1 },
                IfaceSignal { name: "ready".into(), role: Role::Ready, dir: SignalDir::In, width: 1 },
                IfaceSignal { name: "data".into(), role: Role::Data, dir: SignalDir::Out, width: 8 },
            ]
        );
        assert_eq!(&STREAM[sv.span.clone()], STREAM.trim_end());
        let written = write(&sv.iface, &sv.modports);
        assert_eq!(written, STREAM);
        let again = read(&written);
        assert_eq!(again.len(), 1);
        assert_eq!(again[0].as_ref().unwrap(), sv);
    }

    #[test]
    fn custom_modports_multi_decl_types_and_active_high_reset() {
        let src = "\
`timescale 1ns/1ps
/* block comment with interface fake; endinterface */
interface bus (input wire aclk, input bit arst);
  // line comment
  wire valid, ready;
  bit [31:0] addr, rdata;
  modport manager (input aclk, arst, output valid, addr, input ready, rdata);
  modport subordinate (input aclk, arst, input valid, addr, output ready, rdata);
endinterface : bus
";
        let res = read(src);
        assert_eq!(res.len(), 1);
        let sv = res[0].as_ref().unwrap();
        assert_eq!(sv.iface.name, "bus");
        assert_eq!(sv.iface.clock, "aclk");
        assert_eq!(sv.iface.reset, "arst");
        assert_eq!(sv.iface.reset_active, Active::High);
        assert_eq!(sv.modports, ["manager", "subordinate"]);
        assert_eq!(sv.iface.signals.len(), 4);
        assert_eq!(sv.iface.signals[2], IfaceSignal { name: "addr".into(), role: Role::Data, dir: SignalDir::Out, width: 32 });
        assert_eq!(sv.iface.signals[3], IfaceSignal { name: "rdata".into(), role: Role::Data, dir: SignalDir::In, width: 32 });
        assert!(src[sv.span.clone()].starts_with("interface bus"));
        assert!(src[sv.span.clone()].ends_with("endinterface : bus"));
        // Round-trip through write keeps custom modports and signals.
        let written = write(&sv.iface, &sv.modports);
        let again = read(&written).remove(0).unwrap();
        assert_eq!(again.iface, sv.iface);
        assert_eq!(again.modports, sv.modports);
    }

    #[test]
    fn accepts_portless_interface() {
        let src = "\
interface simple;
  logic valid;
  logic [3:0] payload;
  modport source (output valid, output payload);
  modport sink (input valid, input payload);
endinterface
";
        let sv = read(src).remove(0).unwrap();
        assert_eq!((sv.iface.clock.as_str(), sv.iface.reset.as_str(), sv.iface.reset_active), ("clk", "rst_n", Active::Low));
        assert_eq!(sv.modports, ["source", "sink"]);
        assert_eq!(sv.iface.signals.len(), 2);

        // Portless with internal clk/rst_n signals.
        let src2 = "\
interface simple2 ();
  logic clk, rst_n;
  logic valid;
  modport source (input clk, rst_n, output valid);
  modport sink (input clk, rst_n, input valid);
endinterface
";
        let sv2 = read(src2).remove(0).unwrap();
        assert_eq!(sv2.iface.signals.len(), 1);
        assert_eq!(sv2.iface.signals[0].name, "valid");
    }

    #[test]
    fn two_interfaces_plus_module_and_strings_preserve_spans() {
        let src = "\
`timescale 1ns/1ps
module helper (input logic clk, interface generic_bus);
  initial $display(\"interface not_real; endinterface\");
endmodule

interface a (input logic clk, input logic rstn);
  logic go;
  modport tx (input clk, rstn, output go);
  modport rx (input clk, rstn, input go);
endinterface

interface b (input logic clk, input logic resetn);
  logic [1:0] kind;
  modport m (input clk, resetn, output kind);
  modport s (input clk, resetn, input kind);
endinterface : b
";
        assert!(has_modules(src));
        assert!(!has_modules(STREAM));
        let res = read(src);
        assert_eq!(res.len(), 2, "{res:?}");
        let a = res[0].as_ref().unwrap();
        let b = res[1].as_ref().unwrap();
        assert_eq!(a.iface.name, "a");
        assert_eq!(a.iface.reset_active, Active::Low);
        assert!(src[a.span.clone()].starts_with("interface a"));
        assert!(src[a.span.clone()].ends_with("endinterface"));
        assert_eq!(b.iface.name, "b");
        assert_eq!(b.iface.reset_active, Active::Low);
        assert!(src[b.span.clone()].starts_with("interface b"));
        assert!(src[b.span.clone()].ends_with("endinterface : b"));
        // Replacing span a in-place produces valid SV with updated interface a and untouched b.
        let mut updated = a.iface.clone();
        updated.signals[0].width = 4;
        let replacement = write(&updated, &a.modports);
        let replaced = format!("{}{}{}", &src[..a.span.start], replacement.trim_end(), &src[a.span.end..]);
        let after = read(&replaced);
        assert_eq!(after.len(), 2);
        assert_eq!(after[0].as_ref().unwrap().iface.signals[0].width, 4);
        assert_eq!(after[1].as_ref().unwrap().iface, b.iface);
    }

    #[test]
    fn rejects_unsupported_constructs_with_line_and_reason() {
        let cases: &[(&str, &str)] = &[
            (
                "interface axi #(parameter int W = 8) (input logic clk, input logic rst_n);\n  logic [W-1:0] data;\n  modport m (input clk, rst_n, output data);\n  modport s (input clk, rst_n, input data);\nendinterface\n",
                "parameters are not supported",
            ),
            (
                "interface bad (input logic clk, input logic rst_n);\n  parameter W = 8;\n  logic valid;\n  modport m (input clk, rst_n, output valid);\n  modport s (input clk, rst_n, input valid);\nendinterface\n",
                "parameters are not supported",
            ),
            (
                "interface bad (input logic clk);\n  logic valid;\n  modport m (input clk, output valid);\n  modport s (input clk, input valid);\nendinterface\n",
                "header has 1 port",
            ),
            (
                "interface bad (output logic clk, input logic rst_n);\n  logic valid;\n  modport m (input clk, rst_n, output valid);\n  modport s (input clk, rst_n, input valid);\nendinterface\n",
                "header port direction `output`",
            ),
            (
                "interface bad (input logic [1:0] clk, input logic rst_n);\n  logic valid;\n  modport m (input clk, rst_n, output valid);\n  modport s (input clk, rst_n, input valid);\nendinterface\n",
                "ranged header ports",
            ),
            (
                "interface bad (input logic clk, input logic rst_n);\n  logic [7:1] data;\n  modport m (input clk, rst_n, output data);\n  modport s (input clk, rst_n, input data);\nendinterface\n",
                "numeric range [msb:0]",
            ),
            (
                "interface bad (input logic clk, input logic rst_n);\n  logic [W-1:0] data;\n  modport m (input clk, rst_n, output data);\n  modport s (input clk, rst_n, input data);\nendinterface\n",
                "numeric range [msb:0]",
            ),
            (
                "interface bad (input logic clk, input logic rst_n);\n  logic valid;\n  assign valid = 1'b0;\n  modport m (input clk, rst_n, output valid);\n  modport s (input clk, rst_n, input valid);\nendinterface\n",
                "`assign` blocks are not supported",
            ),
            (
                "interface bad (input logic clk, input logic rst_n);\n  logic valid;\n  modport m (input clk, rst_n, output valid);\nendinterface\n",
                "expected exactly 2 modports, found 1",
            ),
            (
                "interface bad (input logic clk, input logic rst_n);\n  logic valid;\n  modport m (input clk, rst_n, output valid);\n  modport s (input clk, rst_n, output valid);\nendinterface\n",
                "not complementary on `valid`",
            ),
            (
                "interface bad (input logic clk, input logic rst_n);\n  logic valid;\n  logic ready;\n  modport m (input clk, rst_n, output valid);\n  modport s (input clk, rst_n, input valid, output ready);\nendinterface\n",
                "does not list signal `ready`",
            ),
            (
                "interface bad (input logic clk, input logic rst_n);\n  logic valid;\n  modport m (output valid);\n  modport s (input valid);\nendinterface\n",
                "must list `clk` as `input`",
            ),
            (
                "interface bad (input logic clk, input logic rst_n);\n  logic valid;\n  modport m (output clk, input rst_n, output valid);\n  modport s (input clk, rst_n, input valid);\nendinterface\n",
                "must list `clk` as `input`, not `output`",
            ),
            (
                "interface bad (input logic clk, input logic rst_n);\n  logic valid;\n  modport m (input clk, rst_n, inout valid);\n  modport s (input clk, rst_n, inout valid);\nendinterface\n",
                "modport `inout` is not supported",
            ),
            (
                "interface bad (input logic clk, input logic rst_n);\n  modport m (input clk, rst_n);\n  modport s (input clk, rst_n);\nendinterface\n",
                "interface has no signals",
            ),
            (
                "interface unclosed (input logic clk, input logic rst_n);\n  logic valid;\n",
                "missing endinterface",
            ),
        ];
        for (src, needle) in cases {
            let res = read(src);
            assert_eq!(res.len(), 1, "case {needle}: {res:?}");
            let err = res[0].as_ref().unwrap_err();
            assert!(err.message.contains(needle), "expected {needle:?} in {:?}", err.message);
            assert!(err.message.contains("line "), "expected line number in {:?}", err.message);
        }
    }
}
