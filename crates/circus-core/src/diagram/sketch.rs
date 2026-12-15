//! Structured model of a text page (the editor's file format).
//!
//! Reads and writes draw.io text pages (`docs/text-pages.md`) without
//! duplicating the text-page grammar in [`super::text`].

use super::text::{self, Carries as TextCarries, Shape};
use super::xml::escape_attr;
use super::{abs_rects, cell_origin, one_line, parse_raw_pages, read_cells, split_names, Cell, LoadError, PAGE_KEYS, SHAPE_KEYS};
use crate::bind::iface::{InterfaceType, SignalDir};
use crate::graph::Direction;
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;

/// A structured text page: one module, its blocks, wires and free-text notes.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Sketch {
    /// Page name, which is also the top module name.
    pub page: String,
    pub blocks: Vec<Block>,
    pub wires: Vec<Wire>,
    pub notes: Vec<Note>,
}

/// Position and size of a box in page units.
#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Geom {
    pub x: f64,
    pub y: f64,
    pub w: f64,
    pub h: f64,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
#[serde(tag = "kind", rename_all = "lowercase")]
pub enum BlockKind {
    /// `module NAME INSTANCE` (written short when `instance == format!("u_{module}")`).
    Module { module: String, instance: String },
    /// `sync NAME INSTANCE` (written short when `instance == format!("u_{module}")`).
    Sync { module: String, instance: String },
    /// `input logic [w-1:0] NAME` (or `input NAME` when `width == 1`).
    Input { name: String, width: u32 },
    /// `output logic [w-1:0] NAME` (or `output NAME` when `width == 1`).
    Output { name: String, width: u32 },
    /// `omit NAMES` with the reason on the next line.
    Omit { names: Vec<String>, reason: String },
    /// Legacy `interface` box, kept so older text pages round-trip.
    Interface { iface: InterfaceType },
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Block {
    pub id: String,
    #[serde(flatten)]
    pub kind: BlockKind,
    pub geom: Geom,
    /// Note lines after the first line of a `module` or `sync` box.
    #[serde(default)]
    pub description: Vec<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
#[serde(tag = "type", rename_all = "lowercase")]
pub enum Carries {
    /// `stream out -> in`; written `stream NAME` when `from == to`, `stream` when both equal `interface`.
    Interface { interface: String, from: String, to: String },
    /// `logic [w-1:0] from -> to` (or `logic from -> to` when `width == 1`).
    Signal { width: u32, from: String, to: String },
    /// Connector to or from an `input` or `output` box: empty or the instance-side port name.
    Pin { port: Option<String> },
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Wire {
    pub id: String,
    pub source: String,
    pub target: String,
    pub carries: Carries,
    #[serde(default)]
    pub points: Vec<[f64; 2]>,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Note {
    pub id: String,
    pub text: String,
    pub geom: Geom,
}

const BLOCK_STYLE: &str = "rounded=1;whiteSpace=wrap;html=0;";
const WIRE_STYLE: &str = "endArrow=block;html=0;edgeStyle=orthogonalEdgeStyle;";

/// Reads page `page` of a draw.io file (`.drawio` or `.drawio.svg`, compressed
/// or uncompressed) as a structured [`Sketch`]. Rejects pages that carry
/// Circus shape data.
pub fn read(xml: &str, page: &str) -> Result<Sketch, Vec<LoadError>> {
    let raw_pages = parse_raw_pages("", xml)?;
    let available: Vec<String> = raw_pages.iter().map(|(n, _, _)| n.clone()).collect();
    let Some((_, _, model)) = raw_pages.into_iter().find(|(n, _, _)| n == page) else {
        let list = if available.is_empty() { "none".to_string() } else { available.join(", ") };
        return Err(vec![LoadError {
            file: String::new(),
            page: Some(page.to_string()),
            cell: None,
            label: None,
            message: format!("no page named {page}; pages: {list}"),
        }]);
    };
    let cells = read_cells(&model);
    let has_data = |c: &Cell| c.data.iter().any(|(k, _)| SHAPE_KEYS.contains(&k.as_str()) || PAGE_KEYS.contains(&k.as_str()));
    if cells.iter().any(has_data) {
        return Err(vec![LoadError {
            file: String::new(),
            page: Some(page.to_string()),
            cell: None,
            label: None,
            message: format!("page {page} uses shape data; open it in draw.io"),
        }]);
    }

    let by_id: BTreeMap<&str, &Cell> = cells.iter().map(|c| (c.id.as_str(), c)).collect();
    let abs = abs_rects(&cells, &by_id);
    let edge_ids: Vec<String> = cells.iter().filter(|c| c.edge).map(|c| c.id.clone()).collect();
    let is_edge_label = |c: &Cell| c.parent.as_ref().is_some_and(|p| edge_ids.contains(p));

    let mut errors = Vec::new();
    let mut err = |c: Option<&Cell>, message: String| {
        errors.push(LoadError {
            file: String::new(),
            page: Some(page.to_string()),
            cell: c.map(|c| c.id.clone()),
            label: c.map(|c| one_line(&c.label)),
            message,
        });
    };

    let mut shapes: BTreeMap<String, Shape> = BTreeMap::new();
    let mut blocks = Vec::new();
    let mut notes = Vec::new();

    for c in cells.iter().filter(|c| c.vertex && !is_edge_label(c)) {
        let rect = abs.get(&c.id).copied().unwrap_or(super::Rect { x: c.geo.x, y: c.geo.y, w: c.geo.w, h: c.geo.h });
        let geom = Geom { x: rect.x, y: rect.y, w: rect.w, h: rect.h };
        match text::shape(&c.label) {
            Ok(None) => {
                notes.push(Note { id: c.id.clone(), text: c.label.clone(), geom });
            }
            Ok(Some(s)) => {
                let (kind, description) = match &s {
                    Shape::Instance { sync, module, inst, description } => {
                        let k = if *sync {
                            BlockKind::Sync { module: module.clone(), instance: inst.clone() }
                        } else {
                            BlockKind::Module { module: module.clone(), instance: inst.clone() }
                        };
                        (k, description.clone())
                    }
                    Shape::Wire { dir: Direction::In, width, name } => (BlockKind::Input { name: name.clone(), width: *width }, vec![]),
                    Shape::Wire { dir: Direction::Out | Direction::Inout, width, name } => {
                        (BlockKind::Output { name: name.clone(), width: *width }, vec![])
                    }
                    Shape::Omit { names, reason } => (BlockKind::Omit { names: split_names(names), reason: reason.clone() }, vec![]),
                    Shape::Interface(iface) => (BlockKind::Interface { iface: iface.clone() }, vec![]),
                };
                blocks.push(Block { id: c.id.clone(), kind, geom, description });
                shapes.insert(c.id.clone(), s);
            }
            Err(message) => err(Some(c), message),
        }
    }

    let mut wires = Vec::new();
    for c in cells.iter().filter(|c| c.edge) {
        let end = |id: &Option<String>| id.as_ref().and_then(|id| by_id.get(id.as_str()).copied());
        let (Some(a), Some(b)) = (end(&c.source), end(&c.target)) else {
            let touches_block = [&c.source, &c.target]
                .iter()
                .filter_map(|id| id.as_ref())
                .any(|id| matches!(shapes.get(id), Some(Shape::Instance { .. } | Shape::Wire { .. })));
            if touches_block {
                err(Some(c), "connector is not glued to a block at both ends".into());
            }
            continue;
        };
        let (sa, sb) = (shapes.get(&a.id), shapes.get(&b.id));
        let is_block = |s: Option<&Shape>| matches!(s, Some(Shape::Instance { .. } | Shape::Wire { .. }));
        if !is_block(sa) && !is_block(sb) {
            continue;
        }
        if let Some(other) = [(a, sa), (b, sb)].iter().find(|(_, s)| s.is_none()).map(|(o, _)| o) {
            err(
                Some(c),
                format!(
                    "ends on the shape \"{}\", whose text does not start with module, sync, interface, input, output or omit",
                    one_line(&other.label)
                ),
            );
            continue;
        }
        if !is_block(sa) || !is_block(sb) {
            continue;
        }
        let mut label = c.label.clone();
        for l in cells.iter().filter(|l| l.parent.as_deref() == Some(c.id.as_str())) {
            if !label.is_empty() && !l.label.is_empty() {
                label.push(' ');
            }
            label.push_str(&l.label);
        }
        let (sa, sb) = (sa.expect("checked"), sb.expect("checked"));
        match text::connector(page, (sa, sb), &label) {
            Err(message) => err(Some(c), message),
            Ok((tc, from, to, _sides)) => {
                let carries = match (sa, sb) {
                    (Shape::Wire { .. }, Shape::Wire { .. }) => Carries::Pin { port: None },
                    (Shape::Wire { .. }, Shape::Instance { .. }) => {
                        let port = if label.trim().trim_end_matches(';').is_empty() { None } else { Some(to.name) };
                        Carries::Pin { port }
                    }
                    (Shape::Instance { .. }, Shape::Wire { .. }) => {
                        let port = if label.trim().trim_end_matches(';').is_empty() { None } else { Some(from.name) };
                        Carries::Pin { port }
                    }
                    _ => match tc {
                        TextCarries::Iface(interface) => Carries::Interface { interface, from: from.name, to: to.name },
                        TextCarries::Wire(width) => Carries::Signal { width, from: from.name, to: to.name },
                    },
                };
                let o = c.parent.as_deref().map(|p| cell_origin(p, &by_id, 0)).unwrap_or([0.0, 0.0]);
                let points: Vec<[f64; 2]> = c.geo.points.iter().map(|p| [p[0] + o[0], p[1] + o[1]]).collect();
                wires.push(Wire { id: c.id.clone(), source: a.id.clone(), target: b.id.clone(), carries, points });
            }
        }
    }

    if !errors.is_empty() {
        errors.sort();
        errors.dedup();
        return Err(errors);
    }

    Ok(Sketch { page: page.to_string(), blocks, wires, notes })
}

fn block_text(b: &Block) -> String {
    match &b.kind {
        BlockKind::Module { module, instance } => {
            let head = if *instance == format!("u_{module}") { format!("module {module}") } else { format!("module {module} {instance}") };
            if b.description.is_empty() {
                head
            } else {
                format!("{head}\n{}", b.description.join("\n"))
            }
        }
        BlockKind::Sync { module, instance } => {
            let head = if *instance == format!("u_{module}") { format!("sync {module}") } else { format!("sync {module} {instance}") };
            if b.description.is_empty() {
                head
            } else {
                format!("{head}\n{}", b.description.join("\n"))
            }
        }
        BlockKind::Input { name, width } => {
            if *width <= 1 {
                format!("input {name}")
            } else {
                format!("input logic [{}:0] {name}", width - 1)
            }
        }
        BlockKind::Output { name, width } => {
            if *width <= 1 {
                format!("output {name}")
            } else {
                format!("output logic [{}:0] {name}", width - 1)
            }
        }
        BlockKind::Omit { names, reason } => format!("omit {}\n{reason}", names.join(" ")),
        BlockKind::Interface { iface } => {
            let mut lines = vec![format!("interface {}", iface.name)];
            if iface.clock != "clk" {
                lines.push(format!("clock {}", iface.clock));
            }
            if iface.reset != "rst_n" {
                lines.push(format!("reset {}", iface.reset));
            }
            for sig in &iface.signals {
                let dir = match sig.dir {
                    SignalDir::Out => "out",
                    SignalDir::In => "in",
                };
                if sig.width <= 1 {
                    lines.push(format!("{dir} {}", sig.name));
                } else {
                    lines.push(format!("{dir} logic [{}:0] {}", sig.width - 1, sig.name));
                }
            }
            lines.join("\n")
        }
    }
}

fn wire_text(c: &Carries) -> String {
    match c {
        Carries::Interface { interface, from, to } => {
            if from == to && from == interface {
                interface.clone()
            } else if from == to {
                format!("{interface} {from}")
            } else {
                format!("{interface} {from} -> {to}")
            }
        }
        Carries::Signal { width, from, to } => {
            let ty = if *width <= 1 { "logic".to_string() } else { format!("logic [{}:0]", width - 1) };
            if from == to {
                format!("{ty} {from}")
            } else {
                format!("{ty} {from} -> {to}")
            }
        }
        Carries::Pin { port } => port.clone().unwrap_or_default(),
    }
}

/// Writes `s` as a complete one-page `.drawio` XML text page. Output is
/// deterministic and opens in draw.io as well as Circus.
pub fn write(s: &Sketch) -> String {
    let mut cells = String::new();
    for b in &s.blocks {
        let text = block_text(b);
        cells.push_str(&format!(
            "        <mxCell id=\"{id}\" value=\"{val}\" style=\"{BLOCK_STYLE}\" vertex=\"1\" parent=\"1\">\n          <mxGeometry x=\"{x}\" y=\"{y}\" width=\"{w}\" height=\"{h}\" as=\"geometry\" />\n        </mxCell>\n",
            id = escape_attr(&b.id),
            val = escape_attr(&text),
            x = b.geom.x,
            y = b.geom.y,
            w = b.geom.w,
            h = b.geom.h,
        ));
    }
    for n in &s.notes {
        cells.push_str(&format!(
            "        <mxCell id=\"{id}\" value=\"{val}\" style=\"{BLOCK_STYLE}\" vertex=\"1\" parent=\"1\">\n          <mxGeometry x=\"{x}\" y=\"{y}\" width=\"{w}\" height=\"{h}\" as=\"geometry\" />\n        </mxCell>\n",
            id = escape_attr(&n.id),
            val = escape_attr(&n.text),
            x = n.geom.x,
            y = n.geom.y,
            w = n.geom.w,
            h = n.geom.h,
        ));
    }
    for w in &s.wires {
        let label = wire_text(&w.carries);
        if w.points.is_empty() {
            cells.push_str(&format!(
                "        <mxCell id=\"{id}\" value=\"{val}\" style=\"{WIRE_STYLE}\" edge=\"1\" parent=\"1\" source=\"{src}\" target=\"{dst}\">\n          <mxGeometry relative=\"1\" as=\"geometry\" />\n        </mxCell>\n",
                id = escape_attr(&w.id),
                val = escape_attr(&label),
                src = escape_attr(&w.source),
                dst = escape_attr(&w.target),
            ));
        } else {
            let mut pts = String::new();
            for p in &w.points {
                pts.push_str(&format!("              <mxPoint x=\"{}\" y=\"{}\" />\n", p[0], p[1]));
            }
            cells.push_str(&format!(
                "        <mxCell id=\"{id}\" value=\"{val}\" style=\"{WIRE_STYLE}\" edge=\"1\" parent=\"1\" source=\"{src}\" target=\"{dst}\">\n          <mxGeometry relative=\"1\" as=\"geometry\">\n            <Array as=\"points\">\n{pts}            </Array>\n          </mxGeometry>\n        </mxCell>\n",
                id = escape_attr(&w.id),
                val = escape_attr(&label),
                src = escape_attr(&w.source),
                dst = escape_attr(&w.target),
            ));
        }
    }
    let page = escape_attr(&s.page);
    format!(
        "<mxfile>\n  <diagram id=\"{page}\" name=\"{page}\">\n    <mxGraphModel>\n      <root>\n        <mxCell id=\"0\" />\n        <mxCell id=\"1\" parent=\"0\" />\n{cells}      </root>\n    </mxGraphModel>\n  </diagram>\n</mxfile>\n"
    )
}

/// Validates `s` by running its written text page through the normal loader
/// (`text::apply` and `load_page` rules). Returns error messages (empty when
/// valid).
pub fn validate(s: &Sketch) -> Vec<String> {
    let xml = write(s);
    let raw = match parse_raw_pages("", &xml) {
        Ok(pages) => pages,
        Err(errs) => return errs.into_iter().map(|e| e.to_string().trim_start_matches(": ").to_string()).collect(),
    };
    let Some((name, id, model)) = raw.into_iter().next() else {
        return vec!["sketch produced no diagram page".into()];
    };
    match super::load_page_with("", &name, &id, &model, true) {
        Ok(_) => Vec::new(),
        Err(errs) => errs.into_iter().map(|e| e.to_string().trim_start_matches(": ").to_string()).collect(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::bind::iface::{default_modports, Active, IfaceSignal, Role};
    use crate::diagram::{compress, load_all, Page};

    /// Strips visual-only fields (`style`, `outline`, routed `points`, `labels`,
    /// `width`, `height`, `page_id`) so semantic equality of two loaded pages
    /// can be asserted.
    fn semantic(mut p: Page) -> Page {
        p.page_id.clear();
        p.width = 0.0;
        p.height = 0.0;
        for b in &mut p.blocks {
            b.style.clear();
            b.outline.clear();
        }
        for e in &mut p.edges {
            e.style.clear();
            e.points.clear();
            e.labels.clear();
        }
        for o in &mut p.omissions {
            o.style.clear();
        }
        for d in &mut p.decorations {
            d.style.clear();
            d.points.clear();
        }
        p
    }

    #[test]
    fn round_trips_pipe_example_and_matches_loader() {
        let pipe_xml = include_str!("../../../../examples/pipe/diagrams/pipe.drawio");
        let s1 = read(pipe_xml, "pipe").unwrap();
        assert_eq!(s1.page, "pipe");
        assert_eq!(s1.blocks.len(), 4);
        assert_eq!(s1.wires.len(), 3);
        assert!(s1.notes.is_empty());
        assert_eq!(s1.blocks[1].description, vec!["Passes even bytes".to_string()]);
        assert!(validate(&s1).is_empty(), "{:?}", validate(&s1));

        let written = write(&s1);
        let s2 = read(&written, "pipe").unwrap();
        assert_eq!(s1, s2);

        // JSON round-trip.
        let json = serde_json::to_string_pretty(&s1).unwrap();
        let from_json: Sketch = serde_json::from_str(&json).unwrap();
        assert_eq!(s1, from_json);

        // load_all on original and written produce identical semantic Page and Declarations.
        let (pages_a, decls_a) = load_all("diagrams/pipe.drawio", pipe_xml).unwrap();
        let (pages_b, decls_b) = load_all("diagrams/pipe.drawio", &written).unwrap();
        assert_eq!(decls_a, decls_b);
        assert_eq!(pages_a.len(), 1);
        assert_eq!(pages_b.len(), 1);
        assert_eq!(semantic(pages_a[0].clone()), semantic(pages_b[0].clone()));
    }

    #[test]
    fn round_trips_all_block_and_wire_variants_and_compressed_pages() {
        let s = Sketch {
            page: "soc".into(),
            blocks: vec![
                Block {
                    id: "b_prod".into(),
                    kind: BlockKind::Module { module: "producer".into(), instance: "u_producer".into() },
                    geom: Geom { x: 40.0, y: 60.0, w: 160.0, h: 100.0 },
                    description: vec!["Generates bytes".into(), "Line 2".into()],
                },
                Block {
                    id: "b_sync".into(),
                    kind: BlockKind::Sync { module: "sync2".into(), instance: "u_cdc".into() },
                    geom: Geom { x: 260.0, y: 60.0, w: 120.0, h: 80.0 },
                    description: vec![],
                },
                Block {
                    id: "b_cons".into(),
                    kind: BlockKind::Module { module: "consumer".into(), instance: "u_c0".into() },
                    geom: Geom { x: 440.0, y: 60.0, w: 160.0, h: 100.0 },
                    description: vec![],
                },
                Block {
                    id: "p_in".into(),
                    kind: BlockKind::Input { name: "sw".into(), width: 4 },
                    geom: Geom { x: 0.0, y: 0.0, w: 100.0, h: 40.0 },
                    description: vec![],
                },
                Block {
                    id: "p_out".into(),
                    kind: BlockKind::Output { name: "led".into(), width: 1 },
                    geom: Geom { x: 660.0, y: 80.0, w: 100.0, h: 40.0 },
                    description: vec![],
                },
                Block {
                    id: "o_dbg".into(),
                    kind: BlockKind::Omit { names: vec!["u_dbg".into(), "irq".into()], reason: "Debug only.".into() },
                    geom: Geom { x: 40.0, y: 240.0, w: 200.0, h: 60.0 },
                    description: vec![],
                },
                Block {
                    id: "i_stream".into(),
                    kind: BlockKind::Interface {
                        iface: InterfaceType {
                            name: "stream".into(),
                            clock: "aclk".into(),
                            reset: "arst".into(),
                            reset_active: Active::High,
                            signals: vec![
                                IfaceSignal { name: "valid".into(), role: Role::Valid, dir: SignalDir::Out, width: 1 },
                                IfaceSignal { name: "ready".into(), role: Role::Ready, dir: SignalDir::In, width: 1 },
                                IfaceSignal { name: "data".into(), role: Role::Data, dir: SignalDir::Out, width: 8 },
                            ],
                            modports: default_modports(),
                        },
                    },
                    geom: Geom { x: 280.0, y: 240.0, w: 220.0, h: 120.0 },
                    description: vec![],
                },
            ],
            wires: vec![
                Wire {
                    id: "w1".into(),
                    source: "b_prod".into(),
                    target: "b_sync".into(),
                    carries: Carries::Interface { interface: "stream".into(), from: "stream".into(), to: "stream".into() },
                    points: vec![[220.0, 100.0], [220.0, 110.0]],
                },
                Wire {
                    id: "w2".into(),
                    source: "b_sync".into(),
                    target: "b_cons".into(),
                    carries: Carries::Interface { interface: "stream".into(), from: "bytes".into(), to: "bytes".into() },
                    points: vec![],
                },
                Wire {
                    id: "w3".into(),
                    source: "b_prod".into(),
                    target: "b_cons".into(),
                    carries: Carries::Signal { width: 3, from: "lvl".into(), to: "level".into() },
                    points: vec![],
                },
                Wire {
                    id: "w4".into(),
                    source: "p_in".into(),
                    target: "b_prod".into(),
                    carries: Carries::Pin { port: None },
                    points: vec![],
                },
                Wire {
                    id: "w5".into(),
                    source: "b_cons".into(),
                    target: "p_out".into(),
                    carries: Carries::Pin { port: Some("done".into()) },
                    points: vec![],
                },
            ],
            notes: vec![Note {
                id: "n1".into(),
                text: "Design note\nSecond line".into(),
                geom: Geom { x: 40.0, y: 380.0, w: 200.0, h: 60.0 },
            }],
        };

        assert!(validate(&s).is_empty(), "{:?}", validate(&s));
        let xml = write(&s);
        // Short-form text conventions.
        assert!(xml.contains("value=\"module producer&#10;Generates bytes&#10;Line 2\""), "{xml}");
        assert!(xml.contains("value=\"sync sync2 u_cdc\""), "{xml}");
        assert!(xml.contains("value=\"stream\""), "{xml}");
        assert!(xml.contains("value=\"stream bytes\""), "{xml}");
        assert!(xml.contains("value=\"logic [2:0] lvl -&gt; level\""), "{xml}");
        assert_eq!(read(&xml, "soc").unwrap(), s);

        // Compressed page round-trip.
        let model_start = xml.find("<mxGraphModel>").unwrap();
        let model_end = xml.find("</mxGraphModel>").unwrap() + "</mxGraphModel>".len();
        let compressed = format!("<mxfile><diagram id=\"p\" name=\"soc\">{}</diagram></mxfile>", compress(&xml[model_start..model_end]));
        assert_eq!(read(&compressed, "soc").unwrap(), s);
    }

    #[test]
    fn rejects_shape_data_pages_and_validates_errors() {
        let shape_xml = r#"<mxfile><diagram id="p" name="soc"><mxGraphModel><root>
            <object label="" module="soc" level="system" id="0"><mxCell/></object>
            <mxCell id="1" parent="0"/>
        </root></mxGraphModel></diagram></mxfile>"#;
        let errs = read(shape_xml, "soc").unwrap_err();
        assert_eq!(errs.len(), 1);
        assert_eq!(errs[0].message, "page soc uses shape data; open it in draw.io");

        // validate catches bad page names, duplicate instances and bad wires.
        let bad = Sketch {
            page: "Page-1".into(),
            blocks: vec![
                Block {
                    id: "a1".into(),
                    kind: BlockKind::Module { module: "a".into(), instance: "u_a".into() },
                    geom: Geom { x: 0.0, y: 0.0, w: 100.0, h: 60.0 },
                    description: vec![],
                },
                Block {
                    id: "a2".into(),
                    kind: BlockKind::Module { module: "a".into(), instance: "u_a".into() },
                    geom: Geom { x: 200.0, y: 0.0, w: 100.0, h: 60.0 },
                    description: vec![],
                },
            ],
            wires: vec![],
            notes: vec![],
        };
        let v = validate(&bad);
        assert!(v.iter().any(|m| m.contains("the page's name is the module")), "{v:?}");
        assert!(v.iter().any(|m| m.contains("instance u_a is drawn twice")), "{v:?}");
    }
}
