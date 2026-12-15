//! The one place the CLI meets the elaborator and the manifest.
//!
//! The manifest is read and validated by `circus_elab::load_manifest`.
//! The manifest sections read here are `[diagrams] paths` (default
//! `diagrams/*.drawio*`) and `[interfaces] paths` (default none). Paths are
//! globs relative to the manifest's directory.

use circus_core::bind::iface::{Declarations, InterfaceSet};
use circus_core::bind::sv_iface;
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
        self.graph_and_files().map(|(graph, _)| graph)
    }

    /// Elaborates the design and lists every file the elaborator read: the
    /// sources and each file they `include`.
    pub fn graph_and_files(&self) -> Result<(ImplGraph, Vec<PathBuf>), String> {
        circus_elab::elaborate_with_files(&self.manifest).map_err(|e| e.to_string())
    }

    /// The design top.
    pub fn top(&self) -> &str {
        &self.manifest.design.top
    }

    /// True when `[design] sources` matches at least one file that declares a
    /// `module`. `scaffold` starts a new design without elaborating when the
    /// sources hold no modules yet (for example, only interface files).
    pub fn has_module_sources(&self) -> Result<bool, String> {
        for (rel, path) in self.expand(&self.manifest.design.sources)? {
            let text = std::fs::read_to_string(&path).map_err(|e| format!("{rel}: {e}"))?;
            if sv_iface::has_modules(&text) {
                return Ok(true);
            }
        }
        Ok(false)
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

    /// Every file the manifest names: itself, the sources, the diagrams and
    /// the interface types. The elaborator names the files the sources
    /// `include` ([`Project::graph_and_files`]).
    pub fn inputs(&self) -> Result<Vec<PathBuf>, String> {
        let mut out = vec![self.manifest.path.clone()];
        for globs in [&self.manifest.design.sources, &self.manifest.diagrams.paths, &self.manifest.interfaces.paths] {
            out.extend(self.expand(globs)?.into_iter().map(|(_, p)| p));
        }
        Ok(out)
    }

    /// Refuses `out` when it names an input of the project (through a
    /// symbolic or hard link too): a file the manifest names, or one of
    /// `read`, the other files the run reads (those the elaborator read, a
    /// waveform, the viewer's parts).
    pub fn guard_output(&self, verb: &str, out: &Path, read: &[PathBuf]) -> Result<(), String> {
        let mut inputs = self.inputs()?;
        inputs.extend(read.iter().cloned());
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
                "{}: no diagram page with Circus data in [diagrams] paths {}; a page needs module and level data, or text that declares modules",
                self.manifest.path.display(),
                if list.is_empty() { "(none)".to_string() } else { list.join(", ") }
            ));
        }
        Ok(pages)
    }

    /// Loads every diagram page, sorted by file then page.
    pub fn diagrams(&self) -> Result<Vec<Page>, Vec<String>> {
        self.load_diagrams().map(|(pages, _)| pages)
    }

    /// Every page, and what the text pages declare.
    fn load_diagrams(&self) -> Result<(Vec<Page>, Vec<Declarations>), Vec<String>> {
        let files = self.expand(&self.manifest.diagrams.paths).map_err(|e| vec![e])?;
        let mut pages = Vec::new();
        let mut declared = Vec::new();
        let mut errors = Vec::new();
        for (rel, path) in files {
            match std::fs::read_to_string(&path) {
                Ok(text) => match diagram::load_all(&rel, &text) {
                    Ok((mut p, mut d)) => {
                        pages.append(&mut p);
                        declared.append(&mut d);
                    }
                    Err(e) => errors.extend(e.iter().map(|e| e.to_string())),
                },
                Err(e) => errors.push(format!("{rel}: {e}")),
            }
        }
        if errors.is_empty() {
            Ok((pages, declared))
        } else {
            Err(errors)
        }
    }

    /// Every interface type and port bundle: those of the interface type
    /// files, the design's SystemVerilog sources, and the text pages.
    pub fn interfaces(&self) -> Result<InterfaceSet, Vec<String>> {
        let files = self.expand(&self.manifest.interfaces.paths).map_err(|e| vec![e])?;
        let mut texts = Vec::new();
        for (rel, path) in files {
            let text = std::fs::read_to_string(&path).map_err(|e| vec![format!("{rel}: {e}")])?;
            texts.push((rel, text));
        }
        let mut all = InterfaceSet::read(texts.iter().map(|(p, t)| (p.as_str(), t.as_str())))?;
        let sv_files = self.expand(&self.manifest.design.sources).map_err(|e| vec![e])?;
        for (rel, path) in sv_files {
            let text = std::fs::read_to_string(&path).map_err(|e| vec![format!("{rel}: {e}")])?;
            let found = sv_iface::read(&text);
            if found.is_empty() {
                continue;
            }
            let mut decl = Declarations { origin: rel, from_sv: true, ..Default::default() };
            for item in found {
                match item {
                    Ok(sv) => decl.interfaces.push(sv.iface),
                    Err(err) => decl.unsupported_interfaces.push((err.name, err.message)),
                }
            }
            all.push(decl);
        }
        all.extend(self.load_diagrams()?.1);
        InterfaceSet::build(all)
    }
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
