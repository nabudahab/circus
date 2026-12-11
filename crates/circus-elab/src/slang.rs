//! Runs the `slang` binary on the manifest's design and returns its
//! elaborated AST as JSON.

use crate::manifest::Manifest;
use crate::Error;
use std::path::Path;
use std::process::Command;

/// The slang executable. It must be on `PATH`.
pub const SLANG: &str = "slang";

/// Elaborates the design with slang and returns the parsed AST JSON. slang
/// runs in the manifest directory with relative paths, so every source file
/// name in the AST is relative to the manifest, like the `files` keys.
pub fn run(manifest: &Manifest, sources: &[String]) -> Result<serde_json::Value, Error> {
    let dir = tempfile::tempdir().map_err(|e| Error::io(std::env::temp_dir(), e))?;
    let out = dir.path().join("ast.json");
    let mut cmd = Command::new(SLANG);
    cmd.current_dir(&manifest.root)
        .arg("--quiet")
        .arg("--ast-json")
        .arg(&out)
        .arg("--ast-json-source-info")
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
        return Err(Error::Slang(format!(
            "slang failed on top `{}` ({}):\n{}",
            manifest.design.top,
            output.status,
            msg.trim_end()
        )));
    }
    let text = std::fs::read_to_string(&out).map_err(|e| Error::io(&out, e))?;
    let mut ast: serde_json::Value =
        serde_json::from_str(&text).map_err(|e| Error::Slang(format!("slang wrote unreadable AST JSON: {e}")))?;
    let root = manifest.root.canonicalize().unwrap_or_else(|_| manifest.root.clone());
    relativize(&mut ast, &root);
    Ok(ast)
}

/// Rewrites every source file name in the AST relative to `root`, with `/`
/// separators, so names match the `files` keys.
fn relativize(v: &mut serde_json::Value, root: &Path) {
    use serde_json::Value as J;
    match v {
        J::Object(o) => {
            for (k, x) in o.iter_mut() {
                if matches!(k.as_str(), "source_file" | "source_file_start" | "source_file_end") {
                    if let J::String(f) = x {
                        *f = relative_name(f, root);
                    }
                } else {
                    relativize(x, root);
                }
            }
        }
        J::Array(a) => a.iter_mut().for_each(|x| relativize(x, root)),
        _ => {}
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
