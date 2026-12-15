//! Text pages: diagrams that state their design in the text on the shapes,
//! with no Edit Data. A shape's first line says what it is (`module producer`,
//! `interface stream`, `input logic [7:0] sw`) and a connector's text says
//! what it carries (`stream`, `logic [3:0] level`). Format: `docs/text-pages.md`.
//!
//! [`apply`] turns that text into the shape data every other page carries, so
//! the loader's rules and everything after it are the same for both.

use super::{one_line, Cell, LoadError};
use crate::bind::iface::{
    default_modports, reset_active_from_name, role_from_name, Active, BundleDecl, Declarations, IfaceSignal, InterfaceType, Side,
    SignalDir, WireDecl,
};
use crate::graph::Direction;
use std::collections::BTreeMap;

const STARTS: &str = "module, sync, interface, input, output or omit";

/// What a shape's text declares.
#[derive(Debug, Clone, PartialEq)]
pub(super) enum Shape {
    /// `module NAME [INSTANCE]`, or `sync NAME [INSTANCE]`.
    Instance {
        sync: bool,
        module: String,
        inst: String,
        /// Note lines after the first line of the box.
        description: Vec<String>,
    },
    Interface(InterfaceType),
    /// `input logic [7:0] NAME` or `output ...`.
    Wire {
        dir: Direction,
        width: u32,
        name: String,
    },
    Omit {
        names: String,
        reason: String,
    },
}

/// What a connector's text says it carries.
#[derive(Debug, Clone, PartialEq)]
pub(super) enum Carries {
    Iface(String),
    Wire(u32),
}

/// One end of a connector.
pub(super) struct End {
    /// The module the port belongs to.
    pub module: String,
    /// The instance, or none for a port of the page's module.
    pub inst: Option<String>,
    pub name: String,
}

impl End {
    fn text(&self) -> String {
        match &self.inst {
            Some(i) => format!("{i}.{}", self.name),
            None => self.name.clone(),
        }
    }
}

/// If the page is a text page, writes the data its text stands for onto its
/// cells and returns what it declares. A page is a text page when it carries
/// no Circus data and a shape on it declares a module or an interface.
pub(super) fn apply(file: &str, page: &str, cells: &mut [Cell]) -> Result<Option<Declarations>, Vec<LoadError>> {
    let has_data = |c: &Cell| c.data.iter().any(|(k, _)| super::SHAPE_KEYS.contains(&k.as_str()) || super::PAGE_KEYS.contains(&k.as_str()));
    let declares = |c: &Cell| c.vertex && matches!(first_word(&c.label), "module" | "interface") && c.label.split_whitespace().count() > 1;
    if cells.iter().any(has_data) || !cells.iter().any(declares) {
        return Ok(None);
    }
    apply_forced(file, page, cells).map(Some)
}

/// Applies text-page rules unconditionally to `cells` (used by `apply` once
/// detected and by `sketch::validate`).
pub(super) fn apply_forced(file: &str, page: &str, cells: &mut [Cell]) -> Result<Declarations, Vec<LoadError>> {
    let mut errors = Vec::new();
    let mut err = |c: Option<&Cell>, message: String| {
        errors.push(LoadError {
            file: file.into(),
            page: Some(page.into()),
            cell: c.map(|c| c.id.clone()),
            label: c.map(|c| one_line(&c.label)),
            message,
        })
    };
    if let Err(e) = identifier(page) {
        err(None, format!("{e}; the page's name is the module it describes, so rename the page (soc)"));
    }

    // Shapes. Labels of connectors are cells too, whose parent is the connector.
    let edge_ids: Vec<String> = cells.iter().filter(|c| c.edge).map(|c| c.id.clone()).collect();
    let is_edge_label = |c: &Cell| c.parent.as_ref().is_some_and(|p| edge_ids.contains(p));
    let mut shapes: BTreeMap<String, Shape> = BTreeMap::new();
    let mut insts: BTreeMap<String, String> = BTreeMap::new();
    let mut ports: BTreeMap<String, String> = BTreeMap::new();
    let mut ifaces_seen: BTreeMap<String, String> = BTreeMap::new();
    for c in cells.iter().filter(|c| c.vertex && !is_edge_label(c)) {
        match shape(&c.label) {
            Ok(None) => {}
            Ok(Some(s)) => {
                let taken = match &s {
                    Shape::Instance { inst, module, .. } => insts
                        .insert(inst.clone(), c.id.clone())
                        .map(|_| format!("instance {inst} is drawn twice; name each one: module {module} {inst}_2")),
                    Shape::Wire { name, .. } => ports.insert(name.clone(), c.id.clone()).map(|_| format!("port {name} is drawn twice")),
                    Shape::Interface(t) => ifaces_seen
                        .insert(t.name.clone(), c.id.clone())
                        .map(|_| format!("interface {} is also declared on this page", t.name)),
                    _ => None,
                };
                if let Some(message) = taken {
                    err(Some(c), message);
                }
                shapes.insert(c.id.clone(), s);
            }
            Err(message) => err(Some(c), message),
        }
    }

    // Connectors.
    let mut out = Declarations { origin: format!("{file}#{page}"), ..Default::default() };
    let mut bundles: BTreeMap<(String, String), (Carries, Side)> = BTreeMap::new();
    // Each port in use: whether one more connector may start there (a wire fans out).
    let mut used: BTreeMap<String, bool> = BTreeMap::new();
    let mut edge_rtl: BTreeMap<String, String> = BTreeMap::new();
    for c in cells.iter().filter(|c| c.edge) {
        let end = |id: &Option<String>| id.as_ref().and_then(|id| cells.iter().find(|c| &c.id == id));
        let (Some(a), Some(b)) = (end(&c.source), end(&c.target)) else { continue };
        let (sa, sb) = (shapes.get(&a.id), shapes.get(&b.id));
        let block = |s: Option<&Shape>| matches!(s, Some(Shape::Instance { .. } | Shape::Wire { .. }));
        if !block(sa) && !block(sb) {
            continue; // An arrow between notes.
        }
        if let Some(other) = [(a, sa), (b, sb)].iter().find(|(_, s)| s.is_none()).map(|(o, _)| o) {
            err(Some(c), format!("ends on the shape \"{}\", whose text does not start with {STARTS}", one_line(&other.label)));
            continue;
        }
        if !block(sa) || !block(sb) {
            continue; // An arrow from an interface box or a note.
        }
        let mut label = c.label.clone();
        for l in cells.iter().filter(|l| l.parent.as_deref() == Some(c.id.as_str())) {
            label = format!("{label} {}", l.label);
        }
        match connector(page, (sa.expect("a block"), sb.expect("a block")), &label) {
            Err(message) => err(Some(c), message),
            Ok((carries, from, to, sides)) => {
                let mut clash = None;
                for (e, side, start) in [(&from, sides.0, true), (&to, sides.1, false)] {
                    let fans_out = start && matches!(carries, Carries::Wire(_));
                    let free = used.get(&e.text()).is_none_or(|again| *again && fans_out);
                    let key = (e.module.clone(), e.name.clone());
                    let same = bundles.get(&key).is_none_or(|b| *b == (carries.clone(), side));
                    if !free || !same {
                        let why = if free { "carries something else on another connector" } else { "is on two connectors" };
                        clash = clash.or(Some(format!(
                            "port {} of {} {why}; name the port at each end of the connector: {} out -> in",
                            e.name,
                            e.module,
                            match &carries {
                                Carries::Iface(i) => i.clone(),
                                Carries::Wire(_) => "logic".into(),
                            }
                        )));
                        continue;
                    }
                    used.insert(e.text(), fans_out);
                    bundles.insert(key, (carries.clone(), side));
                }
                match clash {
                    Some(message) => err(Some(c), message),
                    None => {
                        edge_rtl.insert(c.id.clone(), format!("{} {}", from.text(), to.text()));
                    }
                }
            }
        }
    }
    if !errors.is_empty() {
        return Err(errors);
    }
    let mut used_ifaces = Vec::new();
    for ((module, name), (carries, side)) in bundles {
        match carries {
            Carries::Iface(interface) => {
                used_ifaces.push(interface.clone());
                out.bundles.push(BundleDecl { module, name, interface, side, prefix: None });
            }
            Carries::Wire(width) => {
                let dir = if side == Side::Initiator { Direction::Out } else { Direction::In };
                out.wires.push(WireDecl { module, name, dir, width });
            }
        }
    }

    // The data the text stands for.
    for c in cells.iter_mut() {
        let mut set = |k: &str, v: &str| c.data.push((k.to_string(), v.to_string()));
        if c.parent.is_none() {
            set("module", page);
            set("level", "system");
        }
        if let Some(rtl) = edge_rtl.get(&c.id) {
            set("rtl", rtl);
        }
        match shapes.get(&c.id) {
            Some(Shape::Instance { sync, module, inst, .. }) => {
                set("kind", if *sync { "sync" } else { "module" });
                set("module", module);
                set("rtl", inst);
            }
            Some(Shape::Wire { name, .. }) => {
                set("kind", "port");
                set("rtl", name);
            }
            Some(Shape::Omit { names, reason }) => {
                set("kind", "omit");
                set("rtl", names);
                set("reason", reason);
            }
            // The box that names the clock and reset is why they are not drawn.
            Some(Shape::Interface(t)) if used_ifaces.contains(&t.name) => {
                set("kind", "omit");
                set("rtl", &format!("{} {}", t.clock, t.reset));
                set("reason", &format!("The clock and reset of interface {} reach every block.", t.name));
            }
            _ => {}
        }
    }
    out.interfaces = shapes
        .into_values()
        .filter_map(|s| match s {
            Shape::Interface(t) => Some(t),
            _ => None,
        })
        .collect();
    Ok(out)
}

/// Both ends of a connector between two blocks, what it carries, and the side
/// each end's module is on.
pub(super) fn connector(page: &str, (a, b): (&Shape, &Shape), label: &str) -> Result<(Carries, End, End, (Side, Side)), String> {
    let label = label.replace('\u{2192}', "->");
    let label = one_line(label.trim().trim_end_matches(';'));
    if let Shape::Wire { dir: Direction::Out, name, .. } = a {
        return Err(format!("starts at the output {name}; a connector points the way values flow"));
    }
    if let Shape::Wire { dir: Direction::In, name, .. } = b {
        return Err(format!("ends at the input {name}; a connector points the way values flow"));
    }
    // An input or output states the width; the text may name the instance's port.
    let port = |s: &Shape| match s {
        Shape::Wire { width, name, .. } => Some((Carries::Wire(*width), name.clone())),
        _ => None,
    };
    let (carries, from, to) = match (port(a), port(b)) {
        (Some((ca, na)), Some((cb, nb))) => {
            if ca != cb {
                return Err(format!("joins {na} and {nb}, which carry different things"));
            }
            (ca, na, nb)
        }
        (Some((c, n)), None) => (c, n.clone(), if label.is_empty() { n } else { identifier(&label)? }),
        (None, Some((c, n))) => (c, if label.is_empty() { n.clone() } else { identifier(&label)? }, n),
        (None, None) => {
            if label.is_empty() {
                return Err("has no text; write what it carries: an interface (stream) or a wire (logic [7:0] level)".into());
            }
            let (head, right) = match label.split_once("->") {
                Some((l, r)) => (l.trim(), Some(identifier(r.trim())?)),
                None => (label.as_str(), None),
            };
            let (carries, name) = if first_word(head) == "logic" {
                let (width, rest) = width(head["logic".len()..].trim())?;
                if rest.is_empty() {
                    return Err("a wire needs a name: logic [7:0] level".into());
                }
                (Carries::Wire(width), identifier(rest)?)
            } else {
                let mut words = head.split_whitespace();
                let iface = identifier(words.next().unwrap_or_default())?;
                let name = words.next().map(identifier).transpose()?.unwrap_or_else(|| iface.clone());
                if words.next().is_some() {
                    return Err(format!("cannot read \"{label}\"; write an interface (stream), with port names if needed (stream out -> in), or a wire (logic [7:0] level)"));
                }
                (Carries::Iface(iface), name)
            };
            let to = right.unwrap_or_else(|| name.clone());
            (carries, name, to)
        }
    };
    let end = |s: &Shape, name: String| match s {
        Shape::Instance { module, inst, .. } => End { module: module.clone(), inst: Some(inst.clone()), name },
        _ => End { module: page.to_string(), inst: None, name },
    };
    // A port of the page's module is on the side of the block inside it.
    let sides = (
        if matches!(a, Shape::Instance { .. }) { Side::Initiator } else { Side::Target },
        if matches!(b, Shape::Instance { .. }) { Side::Target } else { Side::Initiator },
    );
    Ok((carries, end(a, from), end(b, to), sides))
}

fn first_word(s: &str) -> &str {
    s.split_whitespace().next().unwrap_or_default()
}

/// Reads a shape's text. `None` is a note: text that starts with no keyword.
pub(super) fn shape(label: &str) -> Result<Option<Shape>, String> {
    let mut lines = label.lines().map(str::trim).filter(|l| !l.is_empty());
    let Some(first) = lines.next() else { return Ok(None) };
    let first = first.trim_end_matches(';').trim_end();
    let word = first_word(first);
    let rest = first[word.len()..].trim();
    let words: Vec<&str> = rest.split_whitespace().collect();
    Ok(Some(match word {
        "module" | "sync" => {
            let (module, inst) = match words.as_slice() {
                [m] => (identifier(m)?, format!("u_{m}")),
                [m, i] => (identifier(m)?, identifier(i)?),
                _ => return Err(format!("write {word} NAME, or {word} NAME INSTANCE ({word} fifo u_rx); describe it on the next line")),
            };
            let description: Vec<String> = lines.map(String::from).collect();
            Shape::Instance { sync: word == "sync", module, inst, description }
        }
        "interface" => {
            let [name] = words.as_slice() else {
                return Err("write interface NAME, then one signal per line (out logic [7:0] data)".into());
            };
            Shape::Interface(interface(identifier(name)?, lines)?)
        }
        "input" | "output" => {
            let (width, name) = width(rest.strip_prefix("logic").filter(|r| !r.starts_with(is_name)).unwrap_or(rest).trim())?;
            if name.is_empty() {
                return Err(format!("write {word} NAME, or {word} logic [7:0] NAME"));
            }
            Shape::Wire { dir: if word == "input" { Direction::In } else { Direction::Out }, width, name: identifier(name)? }
        }
        "omit" => {
            let reason = lines.collect::<Vec<_>>().join(" ");
            if rest.is_empty() || reason.is_empty() {
                return Err("write omit and the names left out, then the reason on the next line".into());
            }
            Shape::Omit { names: rest.to_string(), reason }
        }
        _ => return Ok(None),
    }))
}

/// The lines of an `interface` box: `clock clk`, `reset rst_n`, and signals.
fn interface<'a>(name: String, lines: impl Iterator<Item = &'a str>) -> Result<InterfaceType, String> {
    let mut t = InterfaceType {
        name,
        clock: "clk".into(),
        reset: "rst_n".into(),
        reset_active: Active::Low,
        signals: Vec::new(),
        modports: default_modports(),
    };
    for line in lines {
        let line = line.split("//").next().unwrap_or_default().trim().trim_end_matches([';', ',']).trim_end();
        if line.is_empty() {
            continue;
        }
        let word = first_word(line);
        let rest = line[word.len()..].trim();
        match word {
            "clock" => t.clock = identifier(rest)?,
            "reset" => {
                t.reset = identifier(rest)?;
                t.reset_active = reset_active_from_name(&t.reset);
            }
            "out" | "in" | "output" | "input" => {
                let dir = if word.starts_with("out") { SignalDir::Out } else { SignalDir::In };
                let (width, names) = width(rest.strip_prefix("logic").filter(|r| !r.starts_with(is_name)).unwrap_or(rest).trim())?;
                for n in names.split(',') {
                    let name = identifier(n.trim())?;
                    let role = role_from_name(&name);
                    t.signals.push(IfaceSignal { name, role, dir, width });
                }
            }
            _ => return Err(format!("interface line \"{line}\": start it with out, in, clock or reset (out logic [7:0] data)")),
        }
    }
    if t.signals.is_empty() {
        return Err(format!("interface {} has no signals; add one per line (out logic [7:0] data)", t.name));
    }
    Ok(t)
}

fn is_name(c: char) -> bool {
    c.is_ascii_alphanumeric() || c == '_' || c == '$'
}

/// An optional `[msb:0]`, and the text after it.
fn width(s: &str) -> Result<(u32, &str), String> {
    let Some(inner) = s.strip_prefix('[') else { return Ok((1, s)) };
    let bad = || format!("\"{s}\": write a width as [7:0], numbers only and ending at 0");
    let (range, rest) = inner.split_once(']').ok_or_else(bad)?;
    let (msb, lsb) = range.split_once(':').ok_or_else(bad)?;
    let msb: u32 = msb.trim().parse().map_err(|_| bad())?;
    if lsb.trim() != "0" || msb >= 1 << 16 {
        return Err(bad());
    }
    Ok((msb + 1, rest.trim()))
}

/// SystemVerilog keywords someone could plausibly use as a name.
const KEYWORDS: [&str; 64] = [
    "alias",
    "always",
    "and",
    "assert",
    "assign",
    "automatic",
    "begin",
    "bind",
    "bit",
    "break",
    "buf",
    "byte",
    "case",
    "checker",
    "class",
    "clocking",
    "config",
    "const",
    "context",
    "continue",
    "cover",
    "default",
    "disable",
    "do",
    "edge",
    "else",
    "end",
    "enum",
    "event",
    "export",
    "final",
    "for",
    "function",
    "generate",
    "global",
    "if",
    "import",
    "initial",
    "inout",
    "input",
    "int",
    "interface",
    "local",
    "logic",
    "module",
    "new",
    "not",
    "null",
    "or",
    "output",
    "package",
    "packed",
    "priority",
    "program",
    "property",
    "ref",
    "reg",
    "return",
    "signed",
    "static",
    "string",
    "table",
    "this",
    "wire",
];

fn identifier(s: &str) -> Result<String, String> {
    let ok = s.chars().all(is_name) && s.starts_with(|c: char| c.is_ascii_alphabetic() || c == '_');
    if !ok {
        return Err(format!("\"{s}\" is not a SystemVerilog name (letters, digits and _)"));
    }
    if KEYWORDS.contains(&s) {
        return Err(format!("\"{s}\" is a SystemVerilog keyword, so it cannot be a name"));
    }
    Ok(s.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::bind::iface::InterfaceSet;
    use crate::diagram::{load_all, Kind, Page};

    fn cell(id: &str, label: &str) -> String {
        let label = label.replace('<', "&lt;").replace('>', "&gt;").replace('\n', "&lt;br&gt;");
        format!(
            r#"<mxCell id="{id}" value="{label}" style="rounded=0;html=1;" vertex="1" parent="1"><mxGeometry width="100" height="60" as="geometry"/></mxCell>"#
        )
    }

    fn wire(id: &str, from: &str, to: &str, label: &str) -> String {
        let label = label.replace('>', "&gt;");
        format!(
            r#"<mxCell id="{id}" value="{label}" style="html=1;" edge="1" parent="1" source="{from}" target="{to}"><mxGeometry relative="1" as="geometry"/></mxCell>"#
        )
    }

    fn doc(page: &str, cells: &[String]) -> String {
        format!(
            r#"<mxfile><diagram id="p" name="{page}"><mxGraphModel><root><mxCell id="0"/><mxCell id="1" parent="0"/>{}</root></mxGraphModel></diagram></mxfile>"#,
            cells.concat()
        )
    }

    const STREAM: &str = "interface stream\nout valid\nin ready\nout logic [7:0] data, last; // one byte";

    fn pipe() -> Vec<String> {
        vec![
            cell("i", STREAM),
            cell("p", "module producer"),
            cell("f", "module filter u_f\nDrops zero bytes"),
            cell("c", "module consumer"),
            cell("sw", "input logic [3:0] sw"),
            cell("led", "output led"),
            cell("n", "Version 2 of the pipe"),
            wire("e1", "p", "f", "stream out -> in"),
            wire("e2", "f", "c", "stream out -> in"),
            wire("e3", "p", "c", "logic [2:0] level"),
            wire("e4", "sw", "p", ""),
            wire("e5", "c", "led", "done"),
        ]
    }

    fn ok(cells: &[String]) -> (Page, InterfaceSet) {
        let (mut pages, decls) = load_all("d.drawio", &doc("pipe", cells)).unwrap_or_else(|e| panic!("{e:?}"));
        let set = InterfaceSet::build(decls).unwrap_or_else(|e| panic!("{e:?}"));
        (pages.remove(0), set)
    }

    fn fails(page: &str, cells: &[String]) -> String {
        match load_all("d.drawio", &doc(page, cells)) {
            Err(e) => e.iter().map(|e| e.to_string()).collect::<Vec<_>>().join("\n"),
            Ok((_, decls)) => InterfaceSet::build(decls).expect_err("should fail").join("\n"),
        }
    }

    #[test]
    fn text_becomes_blocks_edges_and_types() {
        let (p, set) = ok(&pipe());
        assert_eq!(p.module, "pipe");
        let b = |id: &str| p.block(id).map(|b| (b.kind, b.rtl.join(" "), b.module.clone().unwrap_or_default()));
        assert_eq!(b("p"), Some((Kind::Module, "u_producer".into(), "producer".into())));
        assert_eq!(b("f"), Some((Kind::Module, "u_f".into(), "filter".into())));
        assert_eq!(b("sw"), Some((Kind::Port, "sw".into(), String::new())));
        let e: Vec<String> = p.edges.iter().map(|e| e.rtl.join(" ")).collect();
        assert_eq!(
            e,
            [
                "u_producer.out u_f.in",
                "u_f.out u_consumer.in",
                "u_producer.level u_consumer.level",
                "sw u_producer.sw",
                "u_consumer.done led",
            ]
        );
        // The interface box stands for the clock and reset; the note stays a note.
        assert_eq!(p.omissions[0].rtl, ["clk", "rst_n"]);
        assert_eq!(p.decorations.len(), 1);
        let t = &set.interfaces["stream"];
        let s: Vec<_> = t.signals.iter().map(|s| (s.name.as_str(), s.dir, s.width)).collect();
        assert_eq!(
            s,
            [("valid", SignalDir::Out, 1), ("ready", SignalDir::In, 1), ("data", SignalDir::Out, 8), ("last", SignalDir::Out, 8)]
        );
        let side = |m: &str, n: &str| set.bundle(m, n).unwrap().side;
        assert_eq!((side("filter", "in"), side("filter", "out")), (Side::Target, Side::Initiator));
        assert_eq!(set.wire("producer", "level"), Some((Direction::Out, 3)));
        assert_eq!(set.wire("pipe", "sw"), Some((Direction::In, 4)));
        assert_eq!(set.wire("pipe", "led"), Some((Direction::Out, 1)));
    }

    #[test]
    fn text_scaffolds() {
        let (p, set) = ok(&pipe());
        let s = crate::scaffold::scaffold(&p, &set, None).unwrap();
        let file = |n: &str| s.files.iter().find(|f| f.path == n).unwrap_or_else(|| panic!("no {n}")).text.clone();
        assert!(file("stream.sv").contains("logic [7:0] data;"), "{}", file("stream.sv"));
        let f = file("filter.sv");
        assert!(f.contains("stream.target in") && f.contains("stream.initiator out"), "{f}");
        let c = file("consumer.sv");
        assert!(c.contains("input  logic [2:0] level") && c.contains("output logic done"), "{c}");
        let top = file("pipe.sv");
        assert!(top.contains("input  logic [3:0] sw"), "{top}");
        assert!(s.notes.is_empty(), "{:?}", s.notes);
    }

    #[test]
    fn a_page_without_declarations_stays_a_note() {
        let (pages, decls) = load_all("d.drawio", &doc("Page-1", &[cell("a", "Meeting notes"), cell("b", "module")])).unwrap();
        assert!(pages.is_empty() && decls.is_empty());
    }

    /// One mistake each, and the words that name it.
    #[test]
    fn mistakes_are_named() {
        let two = || vec![cell("i", STREAM), cell("a", "module a"), cell("b", "module b")];
        let with = |extra: String| two().into_iter().chain([extra]).collect::<Vec<_>>();
        for (cells, words) in [
            (with(wire("e", "a", "b", "")), "has no text"),
            (with(wire("e", "a", "b", "strm")), "unknown interface strm; declared interfaces: stream"),
            (with(wire("e", "a", "b", "logic [7:0]")), "a wire needs a name"),
            (with(wire("e", "a", "b", "logic [W-1:0] x")), "numbers only"),
            (with(wire("e", "a", "b", "logic x y")), "\"x y\" is not a SystemVerilog name"),
            (with(wire("e", "a", "b", "stream a b c")), "cannot read"),
            (with(cell("x", "module a")), "instance u_a is drawn twice"),
            (with(cell("x", "module my block name")), "write module NAME"),
            (with(cell("x", "interface bus\ndata 8")), "start it with out, in, clock or reset"),
            (with(cell("x", "interface bus")), "has no signals"),
            (with(cell("x", "module reg")), "is a SystemVerilog keyword"),
            (with(cell("x", "omit u_dbg")), "then the reason"),
            (with(cell("x", STREAM)), "interface stream is also declared"),
        ] {
            let e = fails("pipe", &cells);
            assert!(e.contains(words), "expected {words:?} in {e}");
        }
        let e = fails("Page-1", &two());
        assert!(e.contains("the page's name is the module"), "{e}");
        let more = |extra: Vec<String>| two().into_iter().chain(extra).collect::<Vec<_>>();
        let e = fails("pipe", &more(vec![wire("e1", "a", "b", "stream"), wire("e2", "a", "b", "stream")]));
        assert!(e.contains("port stream of a is on two connectors") && e.contains("stream out -> in"), "{e}");
        let e = fails("pipe", &more(vec![cell("x", "modul c"), wire("e", "a", "x", "stream")]));
        assert!(e.contains("ends on the shape \"modul c\""), "{e}");
        let e = fails("pipe", &more(vec![cell("x", "output led"), wire("e", "x", "a", "")]));
        assert!(e.contains("starts at the output led"), "{e}");
    }

    /// A chain of one module needs a name at each end; a wire may fan out.
    #[test]
    fn repeated_modules_and_fan_out() {
        let cells = [
            cell("i", STREAM),
            cell("a", "module pe u_pe0"),
            cell("b", "module pe u_pe1"),
            cell("c", "module pe u_pe2"),
            wire("e1", "a", "b", "stream out -> in"),
            wire("e2", "b", "c", "stream out -> in"),
            wire("e3", "a", "b", "logic go -> start"),
            wire("e4", "a", "c", "logic go -> start"),
        ];
        let (p, set) = ok(&cells);
        assert_eq!(p.edges.len(), 4);
        assert_eq!(set.bundles.len(), 2);
    }
}
