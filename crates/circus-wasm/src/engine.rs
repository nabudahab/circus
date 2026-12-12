//! The session logic behind the WebAssembly API, free of wasm-bindgen types.

use circus_core::graph::{self, Edge, ImplGraph};
use circus_core::trace::{self, waveform_name};
use circus_core::waves::Waves;
use serde::Serialize;
use serde_json::{json, Value as Json};

pub use circus_core::view::SCHEMA as VIEW_SCHEMA;

pub struct Engine {
    graph: ImplGraph,
    waves: Option<Waves>,
    file_name: String,
    scope: Option<String>,
    candidates: Vec<String>,
}

#[derive(Serialize)]
#[cfg_attr(test, derive(schemars::JsonSchema))]
pub(crate) struct Opened<'a> {
    scopes: &'a [String],
    scope: Option<&'a str>,
    start: u64,
    end: u64,
    timescale: Option<String>,
    /// Why a candidate was not chosen: ports recorded with another width.
    #[serde(skip_serializing_if = "<[String]>::is_empty")]
    conflicts: &'a [String],
}

#[derive(Serialize)]
#[cfg_attr(test, derive(schemars::JsonSchema))]
pub(crate) struct ClockOut {
    path: String,
    waveform: Option<String>,
}

/// One sample of a design path. `waveform` is the variable looked up (the
/// attempted name when it is missing), `range` its declared bit range and
/// `recorded_width` its width in the waveform; `width` is the design's. The
/// value is the recorded bits as they are: a width that differs from the
/// design's is reported through the two widths, never padded or cut.
/// `missing` says why there is no value.
#[derive(Serialize)]
#[cfg_attr(test, derive(schemars::JsonSchema))]
pub(crate) struct ValueOut {
    path: String,
    waveform: Option<String>,
    value: String,
    width: Option<u32>,
    range: Option<String>,
    recorded_width: Option<u32>,
    missing: Option<String>,
}

/// The changes of a path around a time: the last at or before it, the first after it.
#[derive(Serialize)]
#[cfg_attr(test, derive(schemars::JsonSchema))]
pub(crate) struct ChangesOut {
    path: String,
    waveform: Option<String>,
    last: Option<u64>,
    next: Option<u64>,
    missing: Option<String>,
}

fn to_json<T: Serialize>(v: &T) -> Result<String, String> {
    serde_json::to_string(v).map_err(|e| format!("internal error: cannot serialize the result: {e}"))
}

impl Engine {
    /// Parses a `circus-view/2` bundle and keeps its implementation graph.
    pub fn new(view_json: &str) -> Result<Engine, String> {
        let bundle: Json = serde_json::from_str(view_json).map_err(|e| format!("the view bundle is not valid JSON: {e}"))?;
        match bundle.get("schema").and_then(Json::as_str) {
            Some(VIEW_SCHEMA) => {}
            Some(other) => return Err(format!("the view bundle has schema `{other}`; this engine reads `{VIEW_SCHEMA}`")),
            None => return Err(format!("the view bundle has no `schema`; expected `{VIEW_SCHEMA}`")),
        }
        let g = bundle.get("graph").ok_or("the view bundle has no `graph`")?;
        match g.get("schema").and_then(Json::as_str) {
            Some(graph::SCHEMA) => {}
            other => {
                return Err(format!(
                    "the bundle's implementation graph has schema {}; this engine reads `{}`",
                    other.map(|s| format!("`{s}`")).unwrap_or_else(|| "none".into()),
                    graph::SCHEMA
                ))
            }
        }
        let graph: ImplGraph =
            serde_json::from_value(g.clone()).map_err(|e| format!("the bundle's implementation graph is malformed: {e}"))?;
        if !graph.modules.contains_key(&graph.top) {
            return Err(format!("the implementation graph has no module for its top `{}`", graph.top));
        }
        Ok(Engine { graph, waves: None, file_name: String::new(), scope: None, candidates: Vec::new() })
    }

    pub fn graph(&self) -> &ImplGraph {
        &self.graph
    }

    /// Opens a waveform and derives the scope of the design top.
    pub fn open_waveform(&mut self, bytes: Vec<u8>, file_name: &str) -> Result<String, String> {
        if bytes.is_empty() {
            return Err(format!("{file_name}: the file is empty"));
        }
        let waves = Waves::open(bytes).map_err(|e| format!("{file_name}: cannot read the waveform: {e}"))?;
        let choice = trace::derive_scope(&self.graph, &waves)?;
        self.waves = Some(waves);
        self.file_name = file_name.to_string();
        self.scope = choice.scope;
        self.candidates = choice.candidates;
        let w = self.waves.as_ref().unwrap();
        to_json(&Opened {
            scopes: &self.candidates,
            scope: self.scope.as_deref(),
            start: w.start(),
            end: w.end(),
            timescale: w.timescale(),
            conflicts: &choice.conflicts,
        })
    }

    pub fn scope(&self) -> Option<&str> {
        self.scope.as_deref()
    }

    /// Sets the scope; it must be a scope of the open waveform.
    pub fn set_scope(&mut self, scope: &str) -> Result<(), String> {
        let w = self.waves.as_ref().ok_or("no waveform is open")?;
        if !w.has_scope(scope) {
            let hint = if self.candidates.is_empty() {
                format!("no scope of {} holds every port of `{}`", self.file_name, self.graph.top)
            } else {
                format!("candidates: {}", self.candidates.join(", "))
            };
            return Err(format!("`{scope}` is not a scope of {}; {hint}", self.file_name));
        }
        self.scope = Some(scope.to_string());
        Ok(())
    }

    fn ready(&mut self) -> Result<(&mut Waves, &str), String> {
        let w = self.waves.as_mut().ok_or("no waveform is open")?;
        let s = self.scope.as_deref().ok_or_else(|| {
            format!(
                "no scope is set; choose one of: {}",
                if self.candidates.is_empty() { "(none found)".to_string() } else { self.candidates.join(", ") }
            )
        })?;
        Ok((w, s))
    }

    fn wf(&self, path: &str) -> Option<String> {
        self.scope.as_deref().map(|s| waveform_name(s, &self.graph.top, path))
    }

    pub fn clocks(&self) -> Result<String, String> {
        let out: Vec<ClockOut> =
            trace::clocks(&self.graph)?.into_iter().map(|c| ClockOut { waveform: self.wf(&c.path), path: c.path }).collect();
        to_json(&out)
    }

    /// Active edges of a clock in `[start, end]`: rising, falling, or both,
    /// as the registers on it use them.
    pub fn edges(&mut self, clock_path: &str, start: u64, end: u64) -> Result<String, String> {
        let clock = trace::clocks(&self.graph)?
            .into_iter()
            .find(|c| c.path == clock_path)
            .ok_or_else(|| format!("`{clock_path}` is not a clock of `{}`", self.graph.top))?;
        let wf = self.wf(clock_path);
        let (waves, _) = self.ready()?;
        let wf = wf.expect("scope is set");
        let mut times = Vec::new();
        if clock.pos {
            times.extend(waves.edges(&wf, start, end, Edge::Pos)?);
        }
        if clock.neg {
            times.extend(waves.edges(&wf, start, end, Edge::Neg)?);
        }
        times.sort_unstable();
        times.dedup();
        to_json(&times)
    }

    /// Values of design paths at `time`. A path the design or the waveform
    /// does not have is `no-data`, with the reason in `missing`.
    pub fn values(&mut self, paths_json: &str, time: u64) -> Result<String, String> {
        let paths: Vec<String> =
            serde_json::from_str(paths_json).map_err(|e| format!("values: expected a JSON array of path strings: {e}"))?;
        self.ready()?;
        let mut out = Vec::with_capacity(paths.len());
        for path in paths {
            let width = trace::locate(&self.graph, &path).ok().and_then(|l| l.frame().module.signal_width(&l.signal));
            let wf = self.wf(&path);
            let waves = self.waves.as_mut().unwrap();
            let (value, missing) = match (&wf, width) {
                (_, None) => (None, Some(format!("the design has no signal `{path}`"))),
                (None, _) => (None, Some("no scope is set".to_string())),
                (Some(w), Some(_)) => match waves.value_at(w, time) {
                    Ok(v) => (Some(v.display()), None),
                    Err(e) => (None, Some(e)),
                },
            };
            let (range, recorded_width) = match (&wf, width) {
                (Some(w), Some(_)) => (waves.range(w), waves.width(w)),
                _ => (None, None),
            };
            out.push(ValueOut {
                path,
                waveform: wf,
                value: value.unwrap_or_else(|| trace::NO_DATA.into()),
                width,
                range,
                recorded_width,
                missing,
            });
        }
        to_json(&out)
    }

    /// The last change of a design path at or before `time` and its first
    /// change after `time`, for stepping a signal through its own history.
    pub fn changes(&mut self, path: &str, time: u64) -> Result<String, String> {
        self.ready()?;
        let wf = self.wf(path);
        let waves = self.waves.as_mut().unwrap();
        let mut out = ChangesOut { path: path.to_string(), waveform: wf.clone(), last: None, next: None, missing: None };
        if trace::locate(&self.graph, path).is_err() {
            out.missing = Some(format!("the design has no signal `{path}`"));
        } else if let Some(w) = &wf {
            match waves.last_change(w, time).and_then(|last| Ok((last, waves.next_change(w, time)?))) {
                Ok((last, next)) => (out.last, out.next) = (last, next),
                Err(e) => out.missing = Some(e),
            }
        }
        to_json(&out)
    }

    pub fn trace(&mut self, path: &str, time: u64) -> Result<String, String> {
        let graph = &self.graph;
        let waves = self.waves.as_mut().ok_or("no waveform is open")?;
        let scope = self.scope.as_deref().ok_or("no scope is set")?;
        let step = trace::trace(graph, waves, scope, path, time)?;
        to_json(&step)
    }
}

/// A minimal `circus-view/2` bundle around a graph (for tests and tools).
pub fn bundle(graph: &ImplGraph) -> String {
    json!({
        "schema": VIEW_SCHEMA,
        "graph": graph,
        "diagrams": { "schema": circus_core::diagram::SCHEMA, "pages": [] },
        "check": { "schema": circus_core::check::SCHEMA, "bindings": {}, "findings": [], "not_checked": [] },
        "manifest": { "top": graph.top },
    })
    .to_string()
}
