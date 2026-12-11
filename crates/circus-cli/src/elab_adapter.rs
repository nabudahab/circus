//! The one place the CLI meets the elaborator and the manifest.
//!
//! Elaboration goes through `elab::load_manifest` and `elab::elaborate`,
//! which have the signatures of `circus_elab`'s. Until `circus-elab` lands on
//! this branch, `elab` is the stand-in module at the end of this file; to
//! integrate, delete it and write `use circus_elab as elab;`.
//!
//! The manifest sections read here are `[diagrams] paths` (default
//! `diagrams/*.drawio*`) and `[interfaces] paths` (default none). Paths are
//! globs relative to the manifest's directory.

use circus_core::bind::iface::InterfaceSet;
use circus_core::diagram::{self, Page};
use circus_core::graph::ImplGraph;
use std::path::{Path, PathBuf};

pub struct Project {
    pub manifest: PathBuf,
    /// The manifest's directory; every path in the model is relative to it.
    pub root: PathBuf,
    diagram_globs: Vec<String>,
    interface_globs: Vec<String>,
    source_globs: Vec<String>,
}

#[derive(serde::Deserialize, Default)]
struct Paths {
    #[serde(default)]
    paths: Option<Vec<String>>,
}

#[derive(serde::Deserialize, Default)]
struct Design {
    #[serde(default)]
    sources: Vec<String>,
}

#[derive(serde::Deserialize)]
struct ManifestView {
    #[serde(default)]
    design: Design,
    #[serde(default)]
    diagrams: Paths,
    #[serde(default)]
    interfaces: Paths,
}

impl Project {
    pub fn load(manifest: &Path) -> Result<Project, String> {
        let text = std::fs::read_to_string(manifest).map_err(|e| format!("{}: {e}", manifest.display()))?;
        let view: ManifestView = toml::from_str(&text).map_err(|e| format!("{}: {e}", manifest.display()))?;
        let root = manifest.parent().map(Path::to_path_buf).unwrap_or_default();
        let root = if root.as_os_str().is_empty() { PathBuf::from(".") } else { root };
        Ok(Project {
            manifest: manifest.to_path_buf(),
            root,
            diagram_globs: view.diagrams.paths.unwrap_or_else(|| vec!["diagrams/*.drawio*".into()]),
            interface_globs: view.interfaces.paths.unwrap_or_default(),
            source_globs: view.design.sources,
        })
    }

    /// Elaborates the design.
    pub fn graph(&self) -> Result<ImplGraph, String> {
        let manifest = elab::load_manifest(&self.manifest).map_err(|e| e.to_string())?;
        elab::elaborate(&manifest).map_err(|e| e.to_string())
    }

    /// True when `[design] sources` matches at least one file. `scaffold`
    /// starts a new design without elaborating when it matches none.
    pub fn has_sources(&self) -> Result<bool, String> {
        Ok(!self.expand(&self.source_globs)?.is_empty())
    }

    fn expand(&self, globs: &[String]) -> Result<Vec<(String, PathBuf)>, String> {
        let mut out = Vec::new();
        for g in globs {
            let pattern = self.root.join(g);
            let entries = glob::glob(&pattern.to_string_lossy()).map_err(|e| format!("{}: bad path pattern {g}: {e}", self.manifest.display()))?;
            for p in entries.flatten() {
                let rel = p.strip_prefix(&self.root).unwrap_or(&p).to_string_lossy().replace('\\', "/");
                out.push((rel, p));
            }
        }
        out.sort();
        out.dedup();
        Ok(out)
    }

    /// Loads every diagram page, sorted by file then page.
    pub fn diagrams(&self) -> Result<Vec<Page>, Vec<String>> {
        let files = self.expand(&self.diagram_globs).map_err(|e| vec![e])?;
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
        let files = self.expand(&self.interface_globs).map_err(|e| vec![e])?;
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

/// Stand-in for `circus_elab` (same signatures) until it lands on this branch.
/// It reads the implementation graph from the JSON file named by the
/// `CIRCUS_IMPL_GRAPH` environment variable.
mod elab {
    use circus_core::graph::ImplGraph;
    use std::fmt;
    use std::path::{Path, PathBuf};

    pub struct Manifest {
        pub path: PathBuf,
    }

    #[derive(Debug)]
    pub struct Error(String);

    impl fmt::Display for Error {
        fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
            f.write_str(&self.0)
        }
    }

    pub fn load_manifest(path: impl AsRef<Path>) -> Result<Manifest, Error> {
        Ok(Manifest { path: path.as_ref().to_path_buf() })
    }

    pub fn elaborate(manifest: &Manifest) -> Result<ImplGraph, Error> {
        let Some(path) = std::env::var_os("CIRCUS_IMPL_GRAPH").map(PathBuf::from) else {
            return Err(Error(format!(
                "{}: the elaborator is not part of this build; set CIRCUS_IMPL_GRAPH to an implementation graph JSON file",
                manifest.path.display()
            )));
        };
        let text = std::fs::read_to_string(&path).map_err(|e| Error(format!("{}: {e}", path.display())))?;
        serde_json::from_str(&text).map_err(|e| Error(format!("{}: not an implementation graph: {e}", path.display())))
    }
}
