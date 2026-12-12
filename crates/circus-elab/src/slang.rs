//! Runs the `slang` binary on the manifest's design and returns its
//! elaborated AST as JSON.

use crate::manifest::Manifest;
use crate::Error;
use serde_json::Value as J;
use std::path::{Path, PathBuf};
use std::process::Command;

/// The slang executable. It must be on `PATH`.
pub const SLANG: &str = "slang";

/// Elaborates the design with slang and returns the parsed AST JSON. slang
/// runs in the manifest directory with relative paths, so every source file
/// name in the AST is relative to the manifest, like the `files` keys. Also
/// returns every file slang read while parsing, as it names them itself: the
/// sources and each `include`d file, however the directive names it.
pub fn run(manifest: &Manifest, sources: &[String]) -> Result<(Ast, Vec<PathBuf>), Error> {
    let dir = tempfile::tempdir().map_err(|e| Error::io(std::env::temp_dir(), e))?;
    let out = dir.path().join("ast.json");
    let deps = dir.path().join("files.txt");
    let mut cmd = Command::new(SLANG);
    cmd.current_dir(&manifest.root)
        .arg("--quiet")
        .arg("--ast-json")
        .arg(&out)
        .arg("--ast-json-source-info")
        .arg("--Mall")
        .arg(&deps)
        .arg("--top")
        .arg(&manifest.design.top);
    for d in &manifest.design.include_dirs {
        cmd.arg("-I").arg(d);
    }
    for (name, value) in &manifest.design.defines {
        cmd.arg("-D").arg(format!("{name}={value}"));
    }
    for (name, value) in &manifest.design.parameters {
        cmd.arg("-G").arg(format!("{name}={value}"));
    }
    cmd.args(sources);
    let output = cmd.output().map_err(|e| {
        if e.kind() == std::io::ErrorKind::NotFound {
            Error::Slang(format!(
                "cannot run `{SLANG}`: not found on PATH. Install slang (https://github.com/MikePopoloski/slang) and retry"
            ))
        } else {
            Error::Slang(format!("cannot run `{SLANG}`: {e}"))
        }
    })?;
    if !output.status.success() {
        let mut msg = String::from_utf8_lossy(&output.stderr).into_owned();
        msg.push_str(&String::from_utf8_lossy(&output.stdout));
        return Err(Error::Slang(format!("slang failed on top `{}` ({}):\n{}", manifest.design.top, output.status, msg.trim_end())));
    }
    let text = std::fs::read_to_string(&out).map_err(|e| Error::io(&out, e))?;
    let mut ast = parse(&text).map_err(|e| Error::Slang(format!("slang wrote unreadable AST JSON: {e}")))?;
    let root = manifest.root.canonicalize().unwrap_or_else(|_| manifest.root.clone());
    relativize(&mut ast.0, &root);
    // One path per line, relative to the directory slang ran in.
    let read = std::fs::read_to_string(&deps).map_err(|e| Error::io(&deps, e))?;
    let read = read.lines().filter(|l| !l.is_empty()).map(|l| manifest.root.join(l)).collect();
    Ok((ast, read))
}

/// slang's AST JSON. It nests one level per statement or operator, so a long
/// `else if` chain or operator chain in real RTL goes far deeper than
/// serde_json's default limit of 128. It is parsed without that limit, on a
/// stack that grows on the heap, and dropped without recursion.
pub struct Ast(J);

impl Ast {
    pub fn json(&self) -> &J {
        &self.0
    }
}

impl Drop for Ast {
    fn drop(&mut self) {
        let mut stack = vec![self.0.take()];
        while let Some(v) = stack.pop() {
            match v {
                J::Object(o) => stack.extend(o.into_iter().map(|(_, x)| x)),
                J::Array(a) => stack.extend(a),
                _ => {}
            }
        }
    }
}

/// Parses AST JSON of any nesting depth.
pub(crate) fn parse(text: &str) -> serde_json::Result<Ast> {
    use serde::Deserialize;
    let mut de = serde_json::Deserializer::from_str(text);
    de.disable_recursion_limit();
    let v = J::deserialize(serde_stacker::Deserializer::new(&mut de))?;
    de.end()?;
    Ok(Ast(v))
}

/// Rewrites every source file name in the AST relative to `root`, with `/`
/// separators, so names match the `files` keys.
fn relativize(v: &mut J, root: &Path) {
    let mut stack = vec![v];
    while let Some(v) = stack.pop() {
        match v {
            J::Object(o) => {
                for (k, x) in o.iter_mut() {
                    if matches!(k.as_str(), "source_file" | "source_file_start" | "source_file_end") {
                        if let J::String(f) = x {
                            *f = relative_name(f, root);
                        }
                    } else {
                        stack.push(x);
                    }
                }
            }
            J::Array(a) => stack.extend(a.iter_mut()),
            _ => {}
        }
    }
}

fn relative_name(f: &str, root: &Path) -> String {
    let p = Path::new(f);
    let p = if p.is_absolute() {
        let canon = p.canonicalize().unwrap_or_else(|_| p.to_path_buf());
        match canon.strip_prefix(root) {
            Ok(r) => r.to_path_buf(),
            Err(_) => return f.replace('\\', "/"),
        }
    } else {
        p.to_path_buf()
    };
    let s = p.to_string_lossy().replace('\\', "/");
    s.trim_start_matches("./").to_string()
}
