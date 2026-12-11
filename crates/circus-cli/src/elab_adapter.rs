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

    /// Every file the project reads: the manifest, the sources, the diagrams
    /// and the interface types.
    pub fn inputs(&self) -> Result<Vec<PathBuf>, String> {
        let mut out = vec![self.manifest.path.clone()];
        for globs in [&self.manifest.design.sources, &self.manifest.diagrams.paths, &self.manifest.interfaces.paths] {
            out.extend(self.expand(globs)?.into_iter().map(|(_, p)| p));
        }
        Ok(out)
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
