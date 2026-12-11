//! The one place the CLI meets the elaborator and the manifest.
//!
//! The manifest is read and validated by `circus_elab::load_manifest`.
//! The manifest sections read here are `[diagrams] paths` (default
//! `diagrams/*.drawio*`) and `[interfaces] paths` (default none). Paths are
//! globs relative to the manifest's directory.

use circus_core::bind::iface::InterfaceSet;
use circus_core::diagram::{self, Page};
use circus_core::graph::ImplGraph;
use std::path::{Path, PathBuf};

pub struct Project {
    pub manifest: circus_elab::Manifest,
    /// The manifest's directory; every path in the model is relative to it.
    pub root: PathBuf,
}

impl Project {
    pub fn load(manifest: &Path) -> Result<Project, String> {
        let manifest = circus_elab::load_manifest(manifest).map_err(|e| e.to_string())?;
        let root = manifest.root.clone();
        Ok(Project { manifest, root })
    }

    /// Elaborates the design.
    pub fn graph(&self) -> Result<ImplGraph, String> {
        circus_elab::elaborate(&self.manifest).map_err(|e| e.to_string())
    }

    /// The design top.
    pub fn top(&self) -> &str {
        &self.manifest.design.top
    }

    /// True when `[design] sources` matches at least one file. `scaffold`
    /// starts a new design without elaborating when it matches none.
    pub fn has_sources(&self) -> Result<bool, String> {
        Ok(!self.expand(&self.manifest.design.sources)?.is_empty())
    }

    fn expand(&self, globs: &[String]) -> Result<Vec<(String, PathBuf)>, String> {
        let mut out = Vec::new();
        for g in globs {
            let pattern = self.root.join(g);
            let entries = glob::glob(&pattern.to_string_lossy())
                .map_err(|e| format!("{}: bad path pattern {g}: {e}", self.manifest.path.display()))?;
            for p in entries.flatten() {
                let rel = p.strip_prefix(&self.root).unwrap_or(&p).to_string_lossy().replace('\\', "/");
                out.push((rel, p));
            }
        }
        out.sort();
        out.dedup();
        Ok(out)
    }

    /// Every file the project reads: the manifest, the sources and the files
    /// they `include, the diagrams and the interface types.
    pub fn inputs(&self) -> Result<Vec<PathBuf>, String> {
        let mut out = vec![self.manifest.path.clone()];
        let sources: Vec<PathBuf> = self.expand(&self.manifest.design.sources)?.into_iter().map(|(_, p)| p).collect();
        out.extend(self.includes(&sources));
        out.extend(sources);
        for globs in [&self.manifest.diagrams.paths, &self.manifest.interfaces.paths] {
            out.extend(self.expand(globs)?.into_iter().map(|(_, p)| p));
        }
        Ok(out)
    }

    /// The files named by `` `include "..." `` in `sources` and, in turn, in
    /// them: every existing candidate beside the including file, in the
    /// manifest directory and in each include directory.
    fn includes(&self, sources: &[PathBuf]) -> Vec<PathBuf> {
        let dirs = self.manifest.include_dirs();
        let mut seen: std::collections::BTreeSet<PathBuf> = sources.iter().cloned().collect();
        let mut stack = sources.to_vec();
        let mut out = Vec::new();
        while let Some(file) = stack.pop() {
            let Ok(text) = std::fs::read_to_string(&file) else { continue };
            for name in include_names(&text) {
                let mut cands: Vec<PathBuf> = file.parent().map(|d| d.join(&name)).into_iter().collect();
                cands.push(self.root.join(&name));
                cands.extend(dirs.iter().map(|d| d.join(&name)));
                for c in cands {
                    if c.is_file() && seen.insert(c.clone()) {
                        out.push(c.clone());
                        stack.push(c);
                    }
                }
            }
        }
        out
    }

    /// Refuses `out` when it names an input of the project (through a
    /// symbolic or hard link too): the manifest, a source or a file it
    /// includes, a source file the elaboration read (`graph`), a diagram, an
    /// interface file, or one of `extra` (a waveform).
    pub fn guard_output(&self, verb: &str, out: &Path, graph: Option<&ImplGraph>, extra: &[PathBuf]) -> Result<(), String> {
        let mut inputs = self.inputs()?;
        if let Some(g) = graph {
            inputs.extend(g.files.keys().map(|f| self.root.join(f)));
        }
        inputs.extend(extra.iter().cloned());
        match inputs.iter().find(|i| same_file(i, out)) {
            Some(input) => Err(format!(
                "circus {verb}: --out {} is the input {}; inputs are never overwritten, so write the {} elsewhere",
                out.display(),
                input.display(),
                if verb == "view" { "page" } else { "report" }
            )),
            None => Ok(()),
        }
    }

    /// Every diagram page for `check` and `view`. Each `[diagrams] paths`
    /// pattern must match a file, and at least one page must carry Circus
    /// data: a project with no diagram to compare is an error, not a clean
    /// report.
    pub fn intent_diagrams(&self) -> Result<Vec<Page>, String> {
        let globs = &self.manifest.diagrams.paths;
        for g in globs {
            if self.expand(std::slice::from_ref(g))?.is_empty() {
                return Err(format!(
                    "{}: [diagrams] paths: \"{g}\" matches no file under {}",
                    self.manifest.path.display(),
                    self.root.display()
                ));
            }
        }
        let pages = self.diagrams().map_err(|e| e.join("\n"))?;
        if pages.is_empty() {
            let list: Vec<String> = globs.iter().map(|g| format!("\"{g}\"")).collect();
            return Err(format!(
                "{}: no diagram page with Circus data in [diagrams] paths {}; a page needs module and level data",
                self.manifest.path.display(),
                if list.is_empty() { "(none)".to_string() } else { list.join(", ") }
            ));
        }
        Ok(pages)
    }

    /// Loads every diagram page, sorted by file then page.
    pub fn diagrams(&self) -> Result<Vec<Page>, Vec<String>> {
        let files = self.expand(&self.manifest.diagrams.paths).map_err(|e| vec![e])?;
        let mut pages = Vec::new();
        let mut errors = Vec::new();
        for (rel, path) in files {
            match std::fs::read_to_string(&path) {
                Ok(text) => match diagram::load(&rel, &text) {
                    Ok(mut p) => pages.append(&mut p),
                    Err(e) => errors.extend(e.iter().map(|e| e.to_string())),
                },
                Err(e) => errors.push(format!("{rel}: {e}")),
            }
        }
        if errors.is_empty() {
            Ok(pages)
        } else {
            Err(errors)
        }
    }

    /// Reads every interface type file.
    pub fn interfaces(&self) -> Result<InterfaceSet, Vec<String>> {
        let files = self.expand(&self.manifest.interfaces.paths).map_err(|e| vec![e])?;
        let mut texts = Vec::new();
        for (rel, path) in files {
            let text = std::fs::read_to_string(&path).map_err(|e| vec![format!("{rel}: {e}")])?;
            texts.push((rel, text));
        }
        InterfaceSet::parse(texts.iter().map(|(p, t)| (p.as_str(), t.as_str())))
    }
}

/// The names in `` `include "name" `` and `` `include <name> `` directives.
fn include_names(text: &str) -> Vec<String> {
    let mut out = Vec::new();
    for (at, _) in text.match_indices("`include") {
        let rest = text[at + "`include".len()..].trim_start();
        let close = match rest.chars().next() {
            Some('"') => '"',
            Some('<') => '>',
            _ => continue,
        };
        if let Some(end) = rest[1..].find(close) {
            out.push(rest[1..1 + end].to_string());
        }
    }
    out
}

/// True when `a` and `b` name the same existing file, through links too.
pub fn same_file(a: &Path, b: &Path) -> bool {
    let (Ok(ma), Ok(mb)) = (std::fs::metadata(a), std::fs::metadata(b)) else { return false };
    #[cfg(unix)]
    {
        use std::os::unix::fs::MetadataExt;
        ma.dev() == mb.dev() && ma.ino() == mb.ino()
    }
    #[cfg(not(unix))]
    {
        let _ = (ma, mb);
        matches!((a.canonicalize(), b.canonicalize()), (Ok(x), Ok(y)) if x == y)
    }
}

/// Selects pages by name (`--diagram`). With no name, every page.
pub fn select<'a>(pages: &'a [Page], name: Option<&str>) -> Result<Vec<&'a Page>, String> {
    match name {
        None => Ok(pages.iter().collect()),
        Some(n) => {
            let hits: Vec<&Page> = pages.iter().filter(|p| p.page == n || p.key() == n).collect();
            if hits.is_empty() {
                let names: Vec<String> = pages.iter().map(|p| p.key()).collect();
                Err(format!("no diagram named {n}; diagrams: {}", if names.is_empty() { "none".into() } else { names.join(", ") }))
            } else {
                Ok(hits)
            }
        }
    }
}
