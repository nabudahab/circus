//! Native elaborator: runs slang on the manifest's sources and converts its
//! AST JSON into the implementation graph (`circus_core::graph`).
//!
//! See `convert` for what is recognised and the known limitations.

mod convert;
pub mod manifest;
mod slang;

pub use manifest::{load_manifest, Manifest};

use circus_core::graph::ImplGraph;
use std::fmt;
use std::path::{Path, PathBuf};

#[derive(Debug)]
pub enum Error {
    /// A file could not be read.
    Io { path: PathBuf, source: std::io::Error },
    /// The manifest is malformed: unknown key, missing key, bad glob.
    Manifest { path: PathBuf, message: String },
    /// slang is missing, failed, or wrote unreadable output.
    Slang(String),
    /// slang's AST does not have the shape the converter expects.
    Ast(String),
}

impl Error {
    pub(crate) fn io(path: impl AsRef<Path>, source: std::io::Error) -> Self {
        Error::Io { path: path.as_ref().to_path_buf(), source }
    }
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Io { path, source } => write!(f, "{}: {source}", path.display()),
            Error::Manifest { path, message } => write!(f, "{}: {message}", path.display()),
            Error::Slang(m) => f.write_str(m),
            Error::Ast(m) => write!(f, "unexpected slang AST: {m}"),
        }
    }
}

impl std::error::Error for Error {
    fn source(&self) -> Option<&(dyn std::error::Error + 'static)> {
        match self {
            Error::Io { source, .. } => Some(source),
            _ => None,
        }
    }
}

/// Elaborates the manifest's design with slang and returns the
/// implementation graph (`circus-impl-graph/2`).
pub fn elaborate(manifest: &Manifest) -> Result<ImplGraph, Error> {
    elaborate_with_files(manifest).map(|(graph, _)| graph)
}

/// [`elaborate`], and every file slang read to do it: the sources and the
/// files they `include`, directly or through a macro.
pub fn elaborate_with_files(manifest: &Manifest) -> Result<(ImplGraph, Vec<PathBuf>), Error> {
    let sources = manifest.source_files()?;
    let (ast, read) = slang::run(manifest, &sources)?;
    let mut files = std::collections::BTreeMap::new();
    for f in &sources {
        let path = manifest.root.join(f);
        let text = std::fs::read_to_string(&path).map_err(|e| Error::io(&path, e))?;
        files.insert(f.clone(), text);
    }
    Ok((convert::convert(ast.json(), &manifest.design.top, files, &manifest.root)?, read))
}
