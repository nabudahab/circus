//! The draw.io loader: reads `.drawio` and `.drawio.svg` files into the
//! diagram intent model (`circus-diagram/2`, see `docs/contracts.md`) and
//! applies the load-time rules of `docs/foundation.md` section 5.
//!
//! Meaning comes from shape data (`kind`, `rtl`, `module`, `reason`) and page
//! data (`module`, `level`), or on a text page from the text ([`text`]);
//! styles are carried for drawing only.

mod decode;
pub mod outline;
mod route;
pub mod sketch;
pub mod styles;
mod text;
pub mod xml;

pub use decode::{compress, decompress};
pub use route::{route, Rect, Term};

use crate::bind::iface::Declarations;
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, BTreeSet};
use std::fmt;
use xml::Element;

pub const SCHEMA: &str = "circus-diagram/2";

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
#[serde(rename_all = "lowercase")]
pub enum Level {
    System,
    Register,
}

impl Level {
    pub fn name(self) -> &'static str {
        match self {
            Level::System => "system",
            Level::Register => "register",
        }
    }

    pub fn parse(s: &str) -> Option<Level> {
        match s {
            "system" => Some(Level::System),
            "register" => Some(Level::Register),
            _ => None,
        }
    }

    /// Legal block kinds at this level, in documentation order.
    pub fn kinds(self) -> &'static [Kind] {
        use Kind::*;
        match self {
            Level::System => &[Module, Port, Sync, Omit],
            Level::Register => &[Reg, Bar, Mux, Add, Alu, Logic, Mem, Port, Sync, Omit],
        }
    }
}

impl fmt::Display for Level {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(self.name())
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
#[serde(rename_all = "lowercase")]
pub enum Kind {
    Module,
    Port,
    Sync,
    Omit,
    Reg,
    Bar,
    Mux,
    Add,
    Alu,
    Logic,
    Mem,
}

impl Kind {
    pub const ALL: [Kind; 11] =
        [Kind::Module, Kind::Port, Kind::Sync, Kind::Omit, Kind::Reg, Kind::Bar, Kind::Mux, Kind::Add, Kind::Alu, Kind::Logic, Kind::Mem];

    pub fn name(self) -> &'static str {
        match self {
            Kind::Module => "module",
            Kind::Port => "port",
            Kind::Sync => "sync",
            Kind::Omit => "omit",
            Kind::Reg => "reg",
            Kind::Bar => "bar",
            Kind::Mux => "mux",
            Kind::Add => "add",
            Kind::Alu => "alu",
            Kind::Logic => "logic",
            Kind::Mem => "mem",
        }
    }

    pub fn parse(s: &str) -> Option<Kind> {
        Kind::ALL.into_iter().find(|k| k.name() == s)
    }
}

impl fmt::Display for Kind {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(self.name())
    }
}

/// The intent model: every loaded page.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Diagrams {
    pub schema: String,
    pub pages: Vec<Page>,
}

impl Default for Diagrams {
    fn default() -> Self {
        Diagrams { schema: SCHEMA.to_string(), pages: Vec::new() }
    }
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Page {
    pub file: String,
    pub page: String,
    pub page_id: String,
    pub module: String,
    pub level: Level,
    pub width: f64,
    pub height: f64,
    pub blocks: Vec<Block>,
    pub edges: Vec<DiagramEdge>,
    pub omissions: Vec<Omission>,
    pub decorations: Vec<Decoration>,
}

impl Page {
    /// `file#page`, the key of this page in the bound model.
    pub fn key(&self) -> String {
        format!("{}#{}", self.file, self.page)
    }

    pub fn block(&self, id: &str) -> Option<&Block> {
        self.blocks.iter().find(|b| b.id == id)
    }
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Block {
    pub id: String,
    pub kind: Kind,
    pub label: String,
    pub rtl: Vec<String>,
    pub module: Option<String>,
    pub x: f64,
    pub y: f64,
    pub w: f64,
    pub h: f64,
    /// Id of the enclosing group or container cell, if any.
    pub parent: Option<String>,
    pub style: BTreeMap<String, String>,
    /// The outline drawn for the block's style, corner points in page units.
    /// Wires end on it.
    #[serde(default)]
    pub outline: Vec<[f64; 2]>,
}

impl Block {
    pub fn rect(&self) -> Rect {
        Rect { x: self.x, y: self.y, w: self.w, h: self.h }
    }
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct DiagramEdge {
    pub id: String,
    pub source: String,
    pub target: String,
    pub rtl: Vec<String>,
    /// Full routed polyline, from the source's outline to the target's.
    pub points: Vec<[f64; 2]>,
    pub label: String,
    #[serde(default)]
    pub style: BTreeMap<String, String>,
    /// Each drawn label of the edge with the centre draw.io places it at.
    #[serde(default)]
    pub labels: Vec<EdgeLabel>,
}

/// A label drawn on an edge: its text and its centre in page units.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct EdgeLabel {
    pub text: String,
    pub x: f64,
    pub y: f64,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Omission {
    pub id: String,
    pub rtl: Vec<String>,
    pub reason: String,
    #[serde(default)]
    pub label: String,
    #[serde(default)]
    pub x: f64,
    #[serde(default)]
    pub y: f64,
    #[serde(default)]
    pub w: f64,
    #[serde(default)]
    pub h: f64,
    #[serde(default)]
    pub style: BTreeMap<String, String>,
}

/// A shape or connector without Circus meaning. Shown, never checked.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Decoration {
    pub id: String,
    pub label: String,
    pub x: f64,
    pub y: f64,
    pub w: f64,
    pub h: f64,
    pub style: BTreeMap<String, String>,
    /// For connectors: the routed polyline. Empty for shapes.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub points: Vec<[f64; 2]>,
}

/// A load-time rule violation, naming where it is.
#[derive(Debug, Clone, PartialEq, Eq, PartialOrd, Ord, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct LoadError {
    pub file: String,
    pub page: Option<String>,
    pub cell: Option<String>,
    pub label: Option<String>,
    pub message: String,
}

impl fmt::Display for LoadError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}", self.file)?;
        if let Some(p) = &self.page {
            write!(f, ": page \"{p}\"")?;
        }
        if let Some(c) = &self.cell {
            write!(f, ": cell \"{c}\"")?;
            if let Some(l) = self.label.as_deref().filter(|l| !l.is_empty()) {
                write!(f, " (\"{l}\")")?;
            }
        }
        write!(f, ": {}", self.message)
    }
}

/// Data keys draw.io itself writes on shapes and pages. Accepted and ignored.
pub const DRAWIO_KEYS: [&str; 5] = ["label", "tooltip", "placeholders", "link", "id"];
/// Circus's shape data keys.
pub const SHAPE_KEYS: [&str; 4] = ["kind", "rtl", "module", "reason"];
/// Circus's page data keys.
pub const PAGE_KEYS: [&str; 2] = ["module", "level"];

/// Splits a draw.io style string (`rounded=0;whiteSpace=wrap;ellipse;`) into
/// key/value pairs. A bare word such as `ellipse` is stored with an empty value.
pub fn parse_style(style: &str) -> BTreeMap<String, String> {
    style
        .split(';')
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(|s| match s.split_once('=') {
            Some((k, v)) => (k.to_string(), v.to_string()),
            None => (s.to_string(), String::new()),
        })
        .collect()
}

/// Splits `rtl` data into names, separated by whitespace or commas.
pub fn split_names(s: &str) -> Vec<String> {
    s.split(|c: char| c.is_whitespace() || c == ',').filter(|t| !t.is_empty()).map(String::from).collect()
}

/// Turns a draw.io label into plain text, one line per line of the label.
/// An HTML label (style `html=1`) starts a line at a line feed, `<br>`,
/// `<div>`, `<p>` or `<li>`, resolves entities, collapses spaces and drops
/// empty lines. A plain label keeps its text, spaces and inner empty lines,
/// less trailing spaces and leading or trailing empty lines.
pub fn plain_label(s: &str, html: bool) -> String {
    if !html {
        let lines: Vec<&str> = s.lines().map(str::trim_end).collect();
        let first = lines.iter().position(|l| !l.is_empty()).unwrap_or(lines.len());
        let last = lines.iter().rposition(|l| !l.is_empty()).map_or(first, |i| i + 1);
        return lines[first..last].join("\n");
    }
    let mut out = String::new();
    let mut in_tag = false;
    let mut tag = String::new();
    for c in s.chars() {
        match (in_tag, c) {
            (false, '<') => {
                in_tag = true;
                tag.clear();
            }
            (true, '>') => {
                in_tag = false;
                let t = tag.trim_start_matches('/').to_ascii_lowercase();
                let name: String = t.chars().take_while(|c| c.is_ascii_alphanumeric()).collect();
                if matches!(name.as_str(), "br" | "div" | "p" | "li") {
                    out.push('\n');
                }
            }
            (true, c) => tag.push(c),
            (false, c) => out.push(c),
        }
    }
    let out = out
        .replace("&nbsp;", " ")
        .replace("&#160;", " ")
        .replace("&lt;", "<")
        .replace("&gt;", ">")
        .replace("&quot;", "\"")
        .replace("&#39;", "'")
        .replace("&amp;", "&");
    out.lines().map(one_line).filter(|l| !l.is_empty()).collect::<Vec<_>>().join("\n")
}

/// Whether a label holds HTML markup even though its style lacks `html=1`.
fn looks_html(s: &str) -> bool {
    const TAGS: [&str; 15] = ["br", "div", "p", "b", "i", "u", "span", "font", "li", "ul", "ol", "sub", "sup", "strong", "em"];
    s.match_indices('<').any(|(i, _)| {
        let rest = s[i + 1..].trim_start_matches('/');
        let name: String = rest.chars().take_while(|c| c.is_ascii_alphanumeric()).collect::<String>().to_ascii_lowercase();
        let after = rest[name.len()..].chars().next();
        TAGS.contains(&name.as_str()) && matches!(after, Some('>' | ' ' | '/'))
    })
}

/// A label on one line, for messages: line breaks become spaces.
pub fn one_line(s: &str) -> String {
    s.split_whitespace().collect::<Vec<_>>().join(" ")
}

/// Loads one draw.io file (`.drawio` XML or `.drawio.svg`). `file` is the
/// path used in the model and in errors. Pages without any Circus data are
/// skipped. Returns every load-time violation, sorted, when any is found.
pub fn load(file: &str, text: &str) -> Result<Vec<Page>, Vec<LoadError>> {
    load_all(file, text).map(|(pages, _)| pages)
}

/// Parses a `.drawio` or `.drawio.svg` document into `(name, id, mxGraphModel)`
/// entries, decompressing compressed pages as needed.
fn parse_raw_pages(file: &str, text: &str) -> Result<Vec<(String, String, Element)>, Vec<LoadError>> {
    let err = |m: String| vec![LoadError { file: file.to_string(), page: None, cell: None, label: None, message: m }];
    let root = xml::parse(text).map_err(err)?;
    let mxfile = match root.name.as_str() {
        "svg" => {
            let content = root.attr("content").ok_or_else(|| {
                err("SVG file has no draw.io content attribute; export it from draw.io as an editable SVG (.drawio.svg)".into())
            })?;
            let content = content.trim();
            let content = if content.starts_with('<') { content.to_string() } else { decompress(content).map_err(err)? };
            xml::parse(&content).map_err(err)?
        }
        _ => root,
    };
    match mxfile.name.as_str() {
        "mxfile" => {
            let mut v = Vec::new();
            for (i, d) in mxfile.children.iter().filter(|c| c.name == "diagram").enumerate() {
                let name = d.attr("name").map(String::from).unwrap_or_else(|| format!("Page-{}", i + 1));
                let id = d.attr("id").map(String::from).unwrap_or_else(|| name.clone());
                let page_err =
                    |m: String| vec![LoadError { file: file.into(), page: Some(name.clone()), cell: None, label: None, message: m }];
                let model = match d.child("mxGraphModel") {
                    Some(m) => m.clone(),
                    None => {
                        let text = d.text.trim();
                        if text.is_empty() {
                            return Err(page_err(
                                "page has neither an <mxGraphModel> nor compressed content; save it again in draw.io".into(),
                            ));
                        }
                        let xml_text = decompress(text).map_err(page_err)?;
                        xml::parse(&xml_text).map_err(page_err)?
                    }
                };
                if model.name != "mxGraphModel" {
                    return Err(page_err(format!("page content is <{}>, expected <mxGraphModel>", model.name)));
                }
                if model.child("root").is_none() {
                    return Err(page_err("page has an <mxGraphModel> without <root>; save it again in draw.io".into()));
                }
                v.push((name, id, model));
            }
            Ok(v)
        }
        "mxGraphModel" => {
            if mxfile.child("root").is_none() {
                return Err(err("<mxGraphModel> has no <root>; save the file again in draw.io".into()));
            }
            Ok(vec![("Page-1".to_string(), "Page-1".to_string(), mxfile.clone())])
        }
        other => Err(err(format!("not a draw.io file: root element is <{other}>, expected <mxfile>"))),
    }
}

/// [`load`], with the interface types, bundles and wires its text pages declare.
pub fn load_all(file: &str, text: &str) -> Result<(Vec<Page>, Vec<Declarations>), Vec<LoadError>> {
    let raw_pages = parse_raw_pages(file, text)?;

    let mut pages = Vec::new();
    let mut declared = Vec::new();
    let mut errors = Vec::new();
    let mut names = BTreeSet::new();
    for (name, id, model) in raw_pages {
        if !names.insert(name.clone()) {
            errors.push(LoadError {
                file: file.into(),
                page: Some(name.clone()),
                cell: None,
                label: None,
                message: "two pages share this name; a page name is the diagram name, so rename one".into(),
            });
            continue;
        }
        match load_page(file, &name, &id, &model) {
            Ok(Some((p, d))) => {
                pages.push(p);
                declared.extend(d);
            }
            Ok(None) => {}
            Err(mut e) => errors.append(&mut e),
        }
    }
    if errors.is_empty() {
        Ok((pages, declared))
    } else {
        errors.sort();
        errors.dedup();
        Err(errors)
    }
}

#[derive(Debug, Clone, Default)]
struct Cell {
    id: String,
    parent: Option<String>,
    label: String,
    /// Data attributes from an `<object>`/`<UserObject>` wrapper, in file order.
    data: Vec<(String, String)>,
    style: BTreeMap<String, String>,
    vertex: bool,
    edge: bool,
    source: Option<String>,
    target: Option<String>,
    geo: Geo,
}

#[derive(Debug, Clone, Default)]
struct Geo {
    x: f64,
    y: f64,
    w: f64,
    h: f64,
    relative: bool,
    offset: Option<[f64; 2]>,
    source_point: Option<[f64; 2]>,
    target_point: Option<[f64; 2]>,
    points: Vec<[f64; 2]>,
}

impl Geo {
    /// A label's draw.io placement: `x` along the edge from -1 (source) to 1
    /// (target), `y` across it, plus the absolute offset. A label that is not
    /// relative sits at the middle.
    fn label_geometry(&self) -> route::LabelGeometry {
        if self.relative {
            route::LabelGeometry { along: self.x, across: self.y, offset: self.offset.unwrap_or([0.0, 0.0]) }
        } else {
            route::LabelGeometry { along: 0.0, across: 0.0, offset: self.offset.unwrap_or([0.0, 0.0]) }
        }
    }
}

fn f(el: &Element, key: &str) -> f64 {
    el.attr(key).and_then(|v| v.parse().ok()).unwrap_or(0.0)
}

fn point(el: &Element) -> [f64; 2] {
    [f(el, "x"), f(el, "y")]
}

fn geometry(cell: &Element) -> Geo {
    let Some(g) = cell.children.iter().find(|c| c.name == "mxGeometry") else {
        return Geo::default();
    };
    let mut geo = Geo {
        x: f(g, "x"),
        y: f(g, "y"),
        w: f(g, "width"),
        h: f(g, "height"),
        relative: g.attr("relative") == Some("1"),
        ..Default::default()
    };
    for c in &g.children {
        match (c.name.as_str(), c.attr("as")) {
            ("mxPoint", Some("sourcePoint")) => geo.source_point = Some(point(c)),
            ("mxPoint", Some("targetPoint")) => geo.target_point = Some(point(c)),
            ("mxPoint", Some("offset")) => geo.offset = Some(point(c)),
            ("Array", Some("points")) => geo.points = c.children.iter().filter(|p| p.name == "mxPoint").map(point).collect(),
            _ => {}
        }
    }
    geo
}

fn read_cells(model: &Element) -> Vec<Cell> {
    let Some(root) = model.child("root") else {
        return Vec::new();
    };
    let mut cells = Vec::new();
    for el in &root.children {
        let (wrapper, inner) = match el.name.as_str() {
            "mxCell" => (None, el),
            "object" | "UserObject" => match el.child("mxCell") {
                Some(c) => (Some(el), c),
                None => (Some(el), el),
            },
            _ => continue,
        };
        let id = wrapper.and_then(|w| w.attr("id")).or_else(|| inner.attr("id")).unwrap_or_default().to_string();
        let label = match wrapper {
            Some(w) => w.attr("label").unwrap_or_default(),
            None => inner.attr("value").unwrap_or_default(),
        };
        let data = wrapper.map(|w| w.attrs.clone()).unwrap_or_default();
        let style = parse_style(inner.attr("style").unwrap_or_default());
        let html = style.get("html").is_some_and(|v| v == "1") || looks_html(label);
        cells.push(Cell {
            id,
            parent: inner.attr("parent").map(String::from),
            label: plain_label(label, html),
            data,
            style,
            vertex: inner.attr("vertex") == Some("1"),
            edge: inner.attr("edge") == Some("1"),
            source: inner.attr("source").map(String::from),
            target: inner.attr("target").map(String::from),
            geo: geometry(inner),
        });
    }
    cells
}

struct PageCtx<'a> {
    file: &'a str,
    page: &'a str,
    errors: Vec<LoadError>,
}

impl PageCtx<'_> {
    fn error(&mut self, cell: Option<&Cell>, message: String) {
        self.errors.push(LoadError {
            file: self.file.to_string(),
            page: Some(self.page.to_string()),
            cell: cell.map(|c| c.id.clone()),
            label: cell.map(|c| one_line(&c.label)),
            message,
        });
    }
}

fn kinds_list(level: Level) -> String {
    level.kinds().iter().map(|k| k.name()).collect::<Vec<_>>().join(", ")
}

fn cell_origin(id: &str, by_id: &BTreeMap<&str, &Cell>, depth: usize) -> [f64; 2] {
    match by_id.get(id) {
        Some(c) if c.vertex && !c.geo.relative && depth < 64 => {
            let o = c.parent.as_deref().map(|p| cell_origin(p, by_id, depth + 1)).unwrap_or([0.0, 0.0]);
            [o[0] + c.geo.x, o[1] + c.geo.y]
        }
        _ => [0.0, 0.0],
    }
}

fn abs_rects(cells: &[Cell], by_id: &BTreeMap<&str, &Cell>) -> BTreeMap<String, Rect> {
    let mut abs: BTreeMap<String, Rect> = BTreeMap::new();
    for c in cells {
        if c.vertex && !c.geo.relative {
            let o = cell_origin(&c.id, by_id, 0);
            abs.insert(c.id.clone(), Rect { x: o[0], y: o[1], w: c.geo.w, h: c.geo.h });
        }
    }
    abs
}

fn load_page(file: &str, name: &str, page_id: &str, model: &Element) -> Result<Option<(Page, Option<Declarations>)>, Vec<LoadError>> {
    load_page_with(file, name, page_id, model, false)
}

fn load_page_with(
    file: &str,
    name: &str,
    page_id: &str,
    model: &Element,
    force_text: bool,
) -> Result<Option<(Page, Option<Declarations>)>, Vec<LoadError>> {
    let mut cells = read_cells(model);
    let declared = if force_text { Some(text::apply_forced(file, name, &mut cells)?) } else { text::apply(file, name, &mut cells)? };
    let mut ctx = PageCtx { file, page: name, errors: Vec::new() };
    let by_id: BTreeMap<&str, &Cell> = cells.iter().map(|c| (c.id.as_str(), c)).collect();

    // The root cell has no parent; layers are its children.
    let roots: Vec<&str> = cells.iter().filter(|c| c.parent.is_none()).map(|c| c.id.as_str()).collect();
    if roots.len() > 1 {
        let message = format!("page has {} root cells without a parent ({}); a page has one", roots.len(), roots.join(", "));
        return Err(vec![LoadError { file: file.into(), page: Some(name.into()), cell: None, label: None, message }]);
    }
    let root_id = roots.first().map(|r| r.to_string()).unwrap_or_else(|| "0".into());
    let is_layer = |c: &Cell| c.parent.as_deref() == Some(root_id.as_str());

    // Page data lives on the root cell's wrapper.
    let mut module = None;
    let mut level_text = None;
    if let Some(root) = by_id.get(root_id.as_str()) {
        for (k, v) in &root.data {
            match k.as_str() {
                "module" => module = Some(v.trim().to_string()).filter(|v| !v.is_empty()),
                "level" => level_text = Some(v.trim().to_string()),
                k if DRAWIO_KEYS.contains(&k) => {}
                other => ctx.error(
                    None,
                    format!("unknown page data \"{other}\"; page data is only module and level (Edit Data with nothing selected)"),
                ),
            }
        }
    }
    let any_kind = cells.iter().any(|c| c.data.iter().any(|(k, _)| k == "kind"));
    if module.is_none() && level_text.is_none() && !any_kind && ctx.errors.is_empty() {
        // A page with no Circus data at all, such as notes: not a diagram.
        return Ok(None);
    }
    let level = match level_text.as_deref() {
        Some(l) => match Level::parse(l) {
            Some(l) => Some(l),
            None => {
                ctx.error(None, format!("page data level is \"{l}\"; legal levels: system, register"));
                None
            }
        },
        None => {
            ctx.error(None, "page has no level data; set level to system or register (Edit Data with nothing selected)".into());
            None
        }
    };
    if module.is_none() {
        ctx.error(
            None,
            "page has no module data; set module to the module this diagram describes (Edit Data with nothing selected)".into(),
        );
    }

    // Absolute positions: vertices inside groups or containers are relative to their parent.
    let abs = abs_rects(&cells, &by_id);

    let mut blocks = Vec::new();
    let mut omissions = Vec::new();
    let mut decorations = Vec::new();
    let mut edge_cells = Vec::new();
    let mut edge_labels: BTreeMap<String, Vec<(String, Geo)>> = BTreeMap::new();
    let mut ids = BTreeSet::new();

    for c in &cells {
        if c.id == root_id || is_layer(c) {
            continue;
        }
        if !c.id.is_empty() && !ids.insert(c.id.clone()) {
            ctx.error(Some(c), "two cells share this id".into());
        }
        // Data keys.
        let mut data: BTreeMap<&str, &str> = BTreeMap::new();
        for (k, v) in &c.data {
            if DRAWIO_KEYS.contains(&k.as_str()) {
                continue;
            }
            if SHAPE_KEYS.contains(&k.as_str()) {
                data.insert(k, v);
            } else {
                ctx.error(Some(c), format!("unknown data key \"{k}\"; Circus reads kind, rtl, module and reason"));
            }
        }
        if c.edge {
            for k in ["kind", "module", "reason"] {
                if data.contains_key(k) {
                    ctx.error(Some(c), format!("a connector takes only rtl data, not {k}"));
                }
            }
            edge_cells.push((c, data.get("rtl").map(|v| split_names(v)).unwrap_or_default()));
            continue;
        }
        let parent_is_edge = c.parent.as_deref().and_then(|p| by_id.get(p)).is_some_and(|p| p.edge);
        if parent_is_edge {
            // An edge label.
            if !data.is_empty() {
                ctx.error(Some(c), "an edge label takes no Circus data; put rtl on the connector itself".into());
            }
            if !c.label.is_empty() {
                edge_labels.entry(c.parent.clone().unwrap_or_default()).or_default().push((c.label.clone(), c.geo.clone()));
            }
            continue;
        }
        let rect = abs.get(&c.id).copied().unwrap_or(Rect { x: c.geo.x, y: c.geo.y, w: c.geo.w, h: c.geo.h });
        let parent = c.parent.clone().filter(|p| p != &root_id && !by_id.get(p.as_str()).is_some_and(|p| is_layer(p)));
        let Some(kind_text) = data.get("kind") else {
            for k in ["rtl", "module", "reason"] {
                if data.contains_key(k) {
                    ctx.error(
                        Some(c),
                        format!(
                            "has {k} data but no kind; add kind (legal: {}) or remove {k}",
                            level.map(kinds_list).unwrap_or_else(|| "see the page level".into())
                        ),
                    );
                }
            }
            decorations.push(Decoration {
                id: c.id.clone(),
                label: c.label.clone(),
                x: rect.x,
                y: rect.y,
                w: rect.w,
                h: rect.h,
                style: c.style.clone(),
                points: Vec::new(),
            });
            continue;
        };
        let Some(kind) = Kind::parse(kind_text.trim()) else {
            ctx.error(
                Some(c),
                format!(
                    "unknown kind \"{kind_text}\"; legal kinds: {}",
                    level.map(kinds_list).unwrap_or_else(|| Kind::ALL.map(|k| k.name()).join(", "))
                ),
            );
            continue;
        };
        if let Some(level) = level {
            if !level.kinds().contains(&kind) {
                ctx.error(Some(c), format!("kind {kind} is not legal on a {level} page; legal kinds: {}", kinds_list(level)));
                continue;
            }
        }
        let rtl = data.get("rtl").map(|v| split_names(v)).unwrap_or_default();
        let module_data = data.get("module").map(|v| v.trim().to_string()).filter(|v| !v.is_empty());
        if module_data.is_some() && !(level == Some(Level::System) && matches!(kind, Kind::Module | Kind::Sync)) {
            ctx.error(Some(c), "module data applies only to blocks of kind module or sync on a system page".into());
        }
        if kind == Kind::Omit {
            let reason = data.get("reason").map(|r| r.trim().to_string()).unwrap_or_default();
            if rtl.is_empty() {
                ctx.error(Some(c), "an omission needs rtl data naming what it omits".into());
            }
            if reason.is_empty() {
                ctx.error(Some(c), "an omission needs reason data saying why".into());
            }
            omissions.push(Omission {
                id: c.id.clone(),
                rtl,
                reason,
                label: c.label.clone(),
                x: rect.x,
                y: rect.y,
                w: rect.w,
                h: rect.h,
                style: c.style.clone(),
            });
            continue;
        }
        if data.contains_key("reason") {
            ctx.error(Some(c), "reason data applies only to blocks of kind omit".into());
        }
        blocks.push(Block {
            id: c.id.clone(),
            kind,
            label: c.label.clone(),
            rtl,
            module: module_data,
            x: rect.x,
            y: rect.y,
            w: rect.w,
            h: rect.h,
            parent,
            outline: outline::outline(&c.style, rect),
            style: c.style.clone(),
        });
    }

    let block_ids: BTreeSet<&str> = blocks.iter().map(|b| b.id.as_str()).collect();
    let mut edges = Vec::new();
    for (c, rtl) in edge_cells {
        let src = c.source.as_deref().filter(|s| by_id.contains_key(s));
        let dst = c.target.as_deref().filter(|s| by_id.contains_key(s));
        let src_block = src.is_some_and(|s| block_ids.contains(s));
        let dst_block = dst.is_some_and(|s| block_ids.contains(s));
        // Waypoints are relative to the edge's parent.
        let o = c.parent.as_deref().map(|p| cell_origin(p, &by_id, 0)).unwrap_or([0.0, 0.0]);
        let shift = |p: [f64; 2]| [p[0] + o[0], p[1] + o[1]];
        let term = |glued: Option<&str>, free: Option<[f64; 2]>| match glued.and_then(|g| abs.get(g)) {
            Some(r) => Some(Term::Shape(*r)),
            None => free.map(|p| Term::Point(shift(p))),
        };
        let s_term = term(src, c.geo.source_point);
        let t_term = term(dst, c.geo.target_point);
        let waypoints: Vec<[f64; 2]> = c.geo.points.iter().map(|p| shift(*p)).collect();
        let shape_of =
            |glued: Option<&str>| glued.and_then(|g| blocks.iter().find(|b| b.id == g)).map(|b| (b.outline.as_slice(), b.rect()));
        let style_of = |glued: Option<&str>| glued.and_then(|g| by_id.get(g)).map(|cell| &cell.style);
        let style = route::anchor_style(&c.style, style_of(src), style_of(dst));
        let points = match (s_term, t_term) {
            (Some(s), Some(t)) => route::fit_ends(&style, route::route(&style, s, t, &waypoints), shape_of(src), shape_of(dst)),
            _ => waypoints.clone(),
        };
        let mut label = c.label.clone();
        let mut labels = Vec::new();
        if !c.label.is_empty() {
            if let Some(at) = route::label_point(&points, &c.geo.label_geometry()) {
                labels.push(EdgeLabel { text: c.label.clone(), x: at[0], y: at[1] });
            }
        }
        if let Some(extra) = edge_labels.get(&c.id) {
            for (l, geo) in extra {
                if !label.is_empty() {
                    label.push(' ');
                }
                label.push_str(l);
                if let Some(at) = route::label_point(&points, &geo.label_geometry()) {
                    labels.push(EdgeLabel { text: l.clone(), x: at[0], y: at[1] });
                }
            }
        }
        if src_block && dst_block {
            edges.push(DiagramEdge {
                id: c.id.clone(),
                source: src.unwrap_or_default().to_string(),
                target: dst.unwrap_or_default().to_string(),
                rtl,
                points,
                label,
                style: c.style.clone(),
                labels,
            });
            continue;
        }
        // A loose end lying on a block counts as touching it.
        let on_block = |p: Option<[f64; 2]>| p.map(shift).is_some_and(|p| blocks.iter().any(|b| b.rect().contains(p)));
        let loose_src = src.is_none();
        let loose_dst = dst.is_none();
        let touches = src_block || dst_block || (loose_src && on_block(c.geo.source_point)) || (loose_dst && on_block(c.geo.target_point));
        if touches && (loose_src || loose_dst) {
            let end = match (loose_src, loose_dst) {
                (true, true) => "both ends are",
                (true, false) => "its source end is",
                _ => "its target end is",
            };
            let cell = Cell { label: label.clone(), ..c.clone() };
            ctx.error(
                Some(&cell),
                format!("connector touches a block but {end} not glued; drag each end onto a block until it highlights"),
            );
            continue;
        }
        if !rtl.is_empty() {
            let cell = Cell { label: label.clone(), ..c.clone() };
            ctx.error(Some(&cell), "connector has rtl data but is not glued to a block at both ends".into());
            continue;
        }
        decorations.push(Decoration { id: c.id.clone(), label, x: 0.0, y: 0.0, w: 0.0, h: 0.0, style: c.style.clone(), points });
    }

    if !ctx.errors.is_empty() {
        return Err(ctx.errors);
    }
    let (Some(module), Some(level)) = (module, level) else { unreachable!("missing page data is reported above") };
    // Page size: the bounding box of everything drawn.
    let mut width: f64 = 0.0;
    let mut height: f64 = 0.0;
    let mut grow = |x: f64, y: f64| {
        width = width.max(x);
        height = height.max(y);
    };
    for b in &blocks {
        grow(b.x + b.w, b.y + b.h);
    }
    for o in &omissions {
        grow(o.x + o.w, o.y + o.h);
    }
    for d in &decorations {
        grow(d.x + d.w, d.y + d.h);
        for p in &d.points {
            grow(p[0], p[1]);
        }
    }
    for e in &edges {
        for p in &e.points {
            grow(p[0], p[1]);
        }
    }
    let sort_key = |id: &str| id.to_string();
    blocks.sort_by_key(|b| sort_key(&b.id));
    edges.sort_by_key(|e| sort_key(&e.id));
    omissions.sort_by_key(|o| sort_key(&o.id));
    decorations.sort_by_key(|d| sort_key(&d.id));
    let page = Page {
        file: file.to_string(),
        page: name.to_string(),
        page_id: page_id.to_string(),
        module,
        level,
        width,
        height,
        blocks,
        edges,
        omissions,
        decorations,
    };
    Ok(Some((page, declared)))
}

#[cfg(test)]
mod tests;
