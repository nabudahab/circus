//! The design manifest, `circus.toml`. It owns the design: sources, top,
//! include paths, defines, top parameters, and where diagrams and interface
//! files live. Paths and globs are relative to the manifest's directory.

use crate::Error;
use serde::Deserialize;
use std::collections::BTreeMap;
use std::fmt;
use std::path::{Path, PathBuf};

/// Default `[diagrams] paths` (docs/foundation.md section 9).
pub const DEFAULT_DIAGRAM_PATHS: &[&str] = &["diagrams/*.drawio*"];

#[derive(Debug, Clone, PartialEq)]
pub struct Manifest {
    /// The manifest file as given.
    pub path: PathBuf,
    /// The directory holding the manifest. Every relative path resolves here.
    pub root: PathBuf,
    pub design: Design,
    pub diagrams: Diagrams,
    pub interfaces: Interfaces,
    pub run: Run,
}

#[derive(Debug, Clone, PartialEq, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Design {
    /// Globs of SystemVerilog sources.
    pub sources: Vec<String>,
    #[serde(default)]
    pub include_dirs: Vec<String>,
    /// Preprocessor defines (`-D NAME=VALUE`).
    #[serde(default)]
    pub defines: BTreeMap<String, Value>,
    pub top: String,
    /// Top-level parameter overrides (`-G NAME=VALUE`).
    #[serde(default)]
    pub parameters: BTreeMap<String, Value>,
}

#[derive(Debug, Clone, PartialEq, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Diagrams {
    /// Globs of draw.io files.
    pub paths: Vec<String>,
}

impl Default for Diagrams {
    fn default() -> Self {
        Diagrams { paths: DEFAULT_DIAGRAM_PATHS.iter().map(|s| s.to_string()).collect() }
    }
}

#[derive(Debug, Clone, PartialEq, Default, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Interfaces {
    /// Globs of interface type files.
    #[serde(default)]
    pub paths: Vec<String>,
}

/// What `circus run` simulates.
#[derive(Debug, Clone, PartialEq, Default, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Run {
    /// The testbench module. Default: `tb_<top>`.
    #[serde(default)]
    pub bench: Option<String>,
    /// Globs of the files only the testbench needs.
    #[serde(default)]
    pub sources: Vec<String>,
}

/// A define or parameter value. Written to slang as its TOML text, with
/// strings passed through unquoted (`WIDTH = "8"` and `WIDTH = 8` agree).
#[derive(Debug, Clone, PartialEq, Deserialize)]
#[serde(untagged)]
pub enum Value {
    Bool(bool),
    Int(i64),
    Str(String),
}

impl fmt::Display for Value {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Value::Bool(b) => write!(f, "{}", u8::from(*b)),
            Value::Int(i) => write!(f, "{i}"),
            Value::Str(s) => f.write_str(s),
        }
    }
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct File {
    design: Design,
    #[serde(default)]
    diagrams: Diagrams,
    #[serde(default)]
    interfaces: Interfaces,
    #[serde(default)]
    run: Run,
}

/// Reads and validates `circus.toml`. Unknown tables and keys are rejected
/// with their name and the legal keys.
pub fn load_manifest(path: impl AsRef<Path>) -> Result<Manifest, Error> {
    let path = path.as_ref();
    let text = std::fs::read_to_string(path).map_err(|e| Error::io(path, e))?;
    parse_manifest(path, &text)
}

/// Parses manifest text as if read from `path`.
pub fn parse_manifest(path: &Path, text: &str) -> Result<Manifest, Error> {
    let file: File = toml::from_str(text).map_err(|e| Error::Manifest { path: path.to_path_buf(), message: e.to_string() })?;
    let bad = |message: String| Error::Manifest { path: path.to_path_buf(), message };
    if file.design.top.trim().is_empty() {
        return Err(bad("[design] top is empty; name the top module".into()));
    }
    if file.design.sources.is_empty() {
        return Err(bad("[design] sources is empty; list at least one glob such as \"rtl/**/*.sv\"".into()));
    }
    let root = match path.parent() {
        Some(p) if !p.as_os_str().is_empty() => p.to_path_buf(),
        _ => PathBuf::from("."),
    };
    Ok(Manifest {
        path: path.to_path_buf(),
        root,
        design: file.design,
        diagrams: file.diagrams,
        interfaces: file.interfaces,
        run: file.run,
    })
}

impl Manifest {
    /// Source files matched by `[design] sources`, relative to the manifest
    /// directory, sorted and deduplicated. A glob that matches nothing is an
    /// error naming the glob.
    pub fn source_files(&self) -> Result<Vec<String>, Error> {
        expand(&self.path, &self.root, &self.design.sources, "[design] sources")
    }

    /// The files `circus run` compiles: the design, then `[run] sources`, in
    /// the order the globs are listed. Unlike slang, Verilator needs a package
    /// before the files that use it.
    pub fn run_files(&self) -> Result<Vec<String>, Error> {
        let mut out: Vec<String> = Vec::new();
        for (globs, key) in [(&self.design.sources, "[design] sources"), (&self.run.sources, "[run] sources")] {
            for g in globs {
                for f in expand(&self.path, &self.root, std::slice::from_ref(g), key)? {
                    if !out.contains(&f) {
                        out.push(f);
                    }
                }
            }
        }
        Ok(out)
    }

    /// Diagram files matched by `[diagrams] paths`. A glob may match nothing.
    pub fn diagram_files(&self) -> Result<Vec<String>, Error> {
        expand_lenient(&self.path, &self.root, &self.diagrams.paths)
    }

    /// Interface type files matched by `[interfaces] paths`.
    pub fn interface_files(&self) -> Result<Vec<String>, Error> {
        expand(&self.path, &self.root, &self.interfaces.paths, "[interfaces] paths")
    }

    /// Include directories resolved against the manifest directory.
    pub fn include_dirs(&self) -> Vec<PathBuf> {
        self.design.include_dirs.iter().map(|d| self.root.join(d)).collect()
    }
}

fn expand(manifest: &Path, root: &Path, globs: &[String], key: &str) -> Result<Vec<String>, Error> {
    let mut out = Vec::new();
    for g in globs {
        let found = matches(manifest, root, g)?;
        if found.is_empty() {
            return Err(Error::Manifest {
                path: manifest.to_path_buf(),
                message: format!("{key}: \"{g}\" matches no file under {}", root.display()),
            });
        }
        out.extend(found);
    }
    out.sort();
    out.dedup();
    Ok(out)
}

fn expand_lenient(manifest: &Path, root: &Path, globs: &[String]) -> Result<Vec<String>, Error> {
    let mut out = Vec::new();
    for g in globs {
        out.extend(matches(manifest, root, g)?);
    }
    out.sort();
    out.dedup();
    Ok(out)
}

fn matches(manifest: &Path, root: &Path, pattern: &str) -> Result<Vec<String>, Error> {
    let full = root.join(pattern);
    let full = full.to_string_lossy();
    let paths =
        glob::glob(&full).map_err(|e| Error::Manifest { path: manifest.to_path_buf(), message: format!("bad glob \"{pattern}\": {e}") })?;
    let mut out = Vec::new();
    for p in paths {
        let p = p.map_err(|e| Error::io(e.path(), std::io::Error::other(e.to_string())))?;
        if !p.is_file() {
            continue;
        }
        let rel = p.strip_prefix(root).unwrap_or(&p);
        out.push(rel.to_string_lossy().replace('\\', "/"));
    }
    Ok(out)
}
