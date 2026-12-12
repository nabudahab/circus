//! The checker: binds every page to the implementation graph and reports
//! static diagram-versus-RTL findings. Output contract: `circus-check/2` in
//! `docs/contracts.md`; rules: `docs/foundation.md` section 8.
//!
//! Coverage (`undrawn`) is computed over every page of a module at one
//! level, so checking a subset of pages reports the same findings for each
//! selected page as a full run.

mod crossing;
pub(crate) mod register;
pub(crate) mod system;

use crate::bind::iface::InterfaceSet;
use crate::bind::net::Nets;
use crate::diagram::{Level, Page};
use crate::graph::{ImplGraph, Source};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::fmt;

pub const SCHEMA: &str = "circus-check/2";

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
#[serde(rename_all = "lowercase")]
pub enum Rule {
    Unbound,
    Module,
    Unconnected,
    Undrawn,
    Stage,
    Direction,
    Width,
    Crossing,
}

/// Rules order by name, so findings sort by the rule name the JSON shows.
impl Ord for Rule {
    fn cmp(&self, other: &Self) -> std::cmp::Ordering {
        self.name().cmp(other.name())
    }
}

impl PartialOrd for Rule {
    fn partial_cmp(&self, other: &Self) -> Option<std::cmp::Ordering> {
        Some(self.cmp(other))
    }
}

impl Rule {
    pub fn name(self) -> &'static str {
        match self {
            Rule::Unbound => "unbound",
            Rule::Module => "module",
            Rule::Unconnected => "unconnected",
            Rule::Undrawn => "undrawn",
            Rule::Stage => "stage",
            Rule::Direction => "direction",
            Rule::Width => "width",
            Rule::Crossing => "crossing",
        }
    }
}

impl fmt::Display for Rule {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(self.name())
    }
}

/// A source line given as evidence.
#[derive(Debug, Clone, PartialEq, Eq, PartialOrd, Ord, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct SourceRef {
    pub file: String,
    pub line: u32,
}

impl From<&Source> for SourceRef {
    fn from(s: &Source) -> Self {
        SourceRef { file: s.file.clone(), line: s.line }
    }
}

#[derive(Debug, Clone, PartialEq, Eq, PartialOrd, Ord, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Finding {
    pub file: String,
    pub page: String,
    /// Cell id of the block, edge or omission; empty for the page itself.
    pub element: String,
    pub rule: Rule,
    pub message: String,
    pub rtl: Vec<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub source: Option<SourceRef>,
}

/// A check that could not run, with the reason. Never counted as passed.
#[derive(Debug, Clone, PartialEq, Eq, PartialOrd, Ord, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct NotChecked {
    pub file: String,
    pub page: String,
    /// Cell id, or empty when the whole page was not checked for `rule`.
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub element: String,
    pub rule: Rule,
    pub reason: String,
}

/// Elements a rule does not apply to on one page, for one reason: the rule
/// has nothing to compare there. Neither passed nor not checked.
#[derive(Debug, Clone, PartialEq, Eq, PartialOrd, Ord, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct NotApplicable {
    pub file: String,
    pub page: String,
    pub rule: Rule,
    pub reason: String,
    /// Cell ids, sorted.
    pub elements: Vec<String>,
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct BlockBinding {
    /// System level: the instance the block stands for.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub instance: Option<String>,
    /// System level: the module of that instance.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub module: Option<String>,
    /// Register level: bound signals and registers.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub signals: Vec<String>,
    /// Register level: bound child instances.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub instances: Vec<String>,
    /// `port` blocks: ports of the page module.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub ports: Vec<String>,
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct EdgeBinding {
    pub from: String,
    pub to: String,
    /// System level: each pair of ports the edge connects, source side first.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub pairs: Vec<[String; 2]>,
    /// True when the edge had no `rtl` data and the binder derived it.
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub derived: bool,
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct PageBindings {
    pub blocks: BTreeMap<String, BlockBinding>,
    pub edges: BTreeMap<String, EdgeBinding>,
    /// Omission id to the RTL names it resolves to.
    #[serde(default, skip_serializing_if = "BTreeMap::is_empty")]
    pub omissions: BTreeMap<String, Vec<String>>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct Report {
    pub schema: String,
    /// Keyed by `file#page`.
    pub bindings: BTreeMap<String, PageBindings>,
    pub findings: Vec<Finding>,
    pub not_checked: Vec<NotChecked>,
    /// Per page and rule, the elements the rule does not apply to.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub not_applicable: Vec<NotApplicable>,
}

impl Report {
    /// Keeps only the pages whose `file#page` key is in `keys`.
    pub fn retain_pages(&mut self, keys: &[String]) {
        self.bindings.retain(|k, _| keys.contains(k));
        self.findings.retain(|f| keys.contains(&format!("{}#{}", f.file, f.page)));
        self.not_checked.retain(|n| keys.contains(&format!("{}#{}", n.file, n.page)));
        self.not_applicable.retain(|n| keys.contains(&format!("{}#{}", n.file, n.page)));
    }

    /// The findings as text, one per line, then the checks that did not run.
    pub fn to_text(&self) -> String {
        let mut out = String::new();
        for f in &self.findings {
            let element = if f.element.is_empty() { String::new() } else { format!(" {}", f.element) };
            out.push_str(&format!("{}#{}{}: {}: {}", f.file, f.page, element, f.rule, f.message));
            if let Some(s) = &f.source {
                out.push_str(&format!(" ({}:{})", s.file, s.line));
            }
            out.push('\n');
        }
        if !self.not_checked.is_empty() {
            out.push_str(&format!("not checked ({}):\n", self.not_checked.len()));
            for n in &self.not_checked {
                let element = if n.element.is_empty() { String::new() } else { format!(" {}", n.element) };
                out.push_str(&format!("  {}#{}{}: {}: {}\n", n.file, n.page, element, n.rule, n.reason));
            }
        }
        if !self.not_applicable.is_empty() {
            let count: usize = self.not_applicable.iter().map(|n| n.elements.len()).sum();
            out.push_str(&format!("not applicable ({count}):\n"));
            for n in &self.not_applicable {
                out.push_str(&format!("  {}#{} {}: {}: {}\n", n.file, n.page, n.elements.join(" "), n.rule, n.reason));
            }
        }
        let pages = self.bindings.len();
        out.push_str(&format!(
            "{} finding{} on {} page{}\n",
            self.findings.len(),
            if self.findings.len() == 1 { "" } else { "s" },
            pages,
            if pages == 1 { "" } else { "s" }
        ));
        out
    }
}

/// Accumulates one page's results.
pub(crate) struct Sink<'p> {
    pub page: &'p Page,
    pub bindings: PageBindings,
    pub findings: Vec<Finding>,
    pub not_checked: Vec<NotChecked>,
    /// (rule, reason) to the elements.
    pub not_applicable: BTreeMap<(Rule, String), Vec<String>>,
}

impl<'p> Sink<'p> {
    fn new(page: &'p Page) -> Self {
        Sink { page, bindings: PageBindings::default(), findings: Vec::new(), not_checked: Vec::new(), not_applicable: BTreeMap::new() }
    }

    /// Adds the findings, unrun checks and inapplicable elements of the same
    /// page checked against parameterization `key` that this sink lacks,
    /// naming `key`.
    fn add_variant(&mut self, key: &str, v: Sink) {
        let note = format!(" (in parameterization {key})");
        for mut f in v.findings {
            if !self.findings.iter().any(|b| (&b.element, b.rule, &b.message) == (&f.element, f.rule, &f.message)) {
                f.message.push_str(&note);
                self.findings.push(f);
            }
        }
        for mut n in v.not_checked {
            if !self.not_checked.iter().any(|b| (&b.element, b.rule, &b.reason) == (&n.element, n.rule, &n.reason)) {
                n.reason.push_str(&note);
                self.not_checked.push(n);
            }
        }
        for ((rule, reason), elements) in v.not_applicable {
            let base = self.not_applicable.get(&(rule, reason.clone()));
            let new: Vec<String> = elements.into_iter().filter(|e| base.is_none_or(|b| !b.contains(e))).collect();
            if !new.is_empty() {
                self.not_applicable.insert((rule, reason + &note), new);
            }
        }
    }

    /// `rule` has nothing to compare at `element`.
    pub fn not_applicable(&mut self, element: &str, rule: Rule, reason: &str) {
        self.not_applicable.entry((rule, reason.to_string())).or_default().push(element.to_string());
    }

    pub fn finding(&mut self, element: &str, rule: Rule, message: String, rtl: Vec<String>, source: Option<&Source>) {
        self.findings.push(Finding {
            file: self.page.file.clone(),
            page: self.page.page.clone(),
            element: element.to_string(),
            rule,
            message,
            rtl,
            source: source.map(SourceRef::from),
        });
    }

    pub fn not_checked(&mut self, element: &str, rule: Rule, reason: String) {
        self.not_checked.push(NotChecked {
            file: self.page.file.clone(),
            page: self.page.page.clone(),
            element: element.to_string(),
            rule,
            reason,
        });
    }

    /// A label for messages: `"PC" (pc)` or just the id.
    pub fn name(&self, id: &str) -> String {
        match self.page.block(id) {
            Some(b) if !b.label.is_empty() && b.label != id => format!("\"{}\" ({id})", crate::diagram::one_line(&b.label)),
            _ => id.to_string(),
        }
    }
}

/// Context shared by both levels.
pub(crate) struct Ctx<'a> {
    pub graph: &'a ImplGraph,
    pub ifaces: &'a InterfaceSet,
    pub nets: Nets,
}

/// Checks every page against the graph. `pages` should be every loaded page
/// (coverage spans all pages of a module); filter the report afterwards with
/// [`Report::retain_pages`] to show a subset.
pub fn check(pages: &[Page], graph: &ImplGraph, ifaces: &InterfaceSet) -> Report {
    let ctx = Ctx { graph, ifaces, nets: Nets::new(graph) };
    let mut sorted: Vec<&Page> = pages.iter().collect();
    sorted.sort_by(|a, b| (&a.file, &a.page).cmp(&(&b.file, &b.page)));

    let mut report = Report {
        schema: SCHEMA.into(),
        bindings: BTreeMap::new(),
        findings: Vec::new(),
        not_checked: Vec::new(),
        not_applicable: Vec::new(),
    };
    // Group pages by (module, level) for coverage.
    let mut groups: BTreeMap<(String, Level), Vec<&Page>> = BTreeMap::new();
    for p in &sorted {
        groups.entry((p.module.clone(), p.level)).or_default().push(p);
    }
    for ((module, level), group) in groups {
        let mut sinks: Vec<Sink> = group.iter().map(|p| Sink::new(p)).collect();
        // Every parameterization of the declared module: the one keyed by
        // its name (its first instance's) binds the page, then each other
        // adds what the first lacks.
        let mut keys: Vec<&String> = ctx.graph.modules.keys().filter(|k| ctx.graph.definition(k) == module).collect();
        keys.sort_by_key(|k| (**k != module, *k));
        let run = |key: &str, sinks: &mut [Sink]| match level {
            Level::System => system::check(&ctx, key, sinks),
            Level::Register => register::check(&ctx, key, sinks),
        };
        match keys.split_first() {
            None => {
                let mut known: Vec<&String> = ctx.graph.modules.keys().collect();
                known.sort();
                let hint = crate::bind::net::suggest(&module, known.iter().copied());
                for s in &mut sinks {
                    s.finding(
                        "",
                        Rule::Unbound,
                        format!(
                            "page module {module} is not in this elaboration{}",
                            if hint.is_empty() { String::new() } else { format!("; similar modules: {}", hint.join(", ")) }
                        ),
                        vec![module.clone()],
                        None,
                    );
                }
            }
            Some((base, others)) => {
                run(base, &mut sinks);
                for key in others {
                    let mut variant: Vec<Sink> = group.iter().map(|p| Sink::new(p)).collect();
                    run(key, &mut variant);
                    for (s, v) in sinks.iter_mut().zip(variant) {
                        s.add_variant(key, v);
                    }
                }
            }
        }
        for s in sinks {
            report.bindings.insert(s.page.key(), s.bindings);
            report.findings.extend(s.findings);
            report.not_checked.extend(s.not_checked);
            for ((rule, reason), mut elements) in s.not_applicable {
                elements.sort();
                elements.dedup();
                report.not_applicable.push(NotApplicable { file: s.page.file.clone(), page: s.page.page.clone(), rule, reason, elements });
            }
        }
    }
    report.findings.sort();
    report.findings.dedup();
    report.not_checked.sort();
    report.not_checked.dedup();
    report.not_applicable.sort();
    report
}

#[cfg(test)]
pub(crate) mod fixture;
#[cfg(test)]
pub(crate) mod tests;
