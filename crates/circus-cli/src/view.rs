//! `circus view circus.toml [--wave FILE [--scope PATH]] [--diagram NAME] [--out FILE]`
//!
//! Writes one static HTML page: the view bundle (`circus-view/1`: the
//! implementation graph, the diagrams and the check result), the WebAssembly
//! engine and, with `--wave`, one waveform. The page opens from disk with no
//! network (docs/contracts.md, "View bundle").
//!
//! The page is assembled from the files `scripts/build-view.sh` writes to
//! `viewer/dist/`: `template.html`, `circus_wasm_bg.wasm` and `circus_wasm.js`.
//! `CIRCUS_VIEW_DIST` names another directory holding them.
//!
//! Exit status: 0 when the page is written; input errors are returned as `Err`.

use crate::elab_adapter::Project;
use std::path::{Path, PathBuf};

/// The template's placeholders, each present exactly once.
const BUNDLE: &str = "@@CIRCUS_BUNDLE@@";
const WAVE: &str = "@@CIRCUS_WAVE@@";
const WASM: &str = "@@CIRCUS_WASM@@";
const GLUE: &str = "@@CIRCUS_GLUE@@";

#[derive(clap::Args, Debug)]
pub struct Args {
    /// The manifest, circus.toml.
    pub manifest: PathBuf,
    /// Embed this waveform (VCD, FST or GHW) so the page opens it on load.
    #[arg(long)]
    pub wave: Option<PathBuf>,
    /// The waveform scope of the design top, when it cannot be derived.
    #[arg(long, requires = "wave")]
    pub scope: Option<String>,
    /// Show only this page (page name or file#page).
    #[arg(long)]
    pub diagram: Option<String>,
    /// Write the page here instead of standard output.
    #[arg(long)]
    pub out: Option<PathBuf>,
}

/// Runs the verb on the arguments after `view`.
pub fn run(args: Args) -> Result<i32, String> {
    if let Some(out) = &args.out {
        let mut inputs = Project::load(&args.manifest)?.inputs()?;
        inputs.extend(args.wave.iter().cloned());
        if let Some(input) = inputs.iter().find(|i| same_file(i, out)) {
            return Err(format!("circus view: --out {} is the input {}; write the page elsewhere", out.display(), input.display()));
        }
    }
    let dist = dist_dir()?;
    let template = read_text(&dist.join("template.html"))?;
    let wasm = read_bytes(&dist.join("circus_wasm_bg.wasm"))?;
    let glue = read_bytes(&dist.join("circus_wasm.js"))?;

    let mut bundle = bundle(&args.manifest)?;
    if let Some(name) = &args.diagram {
        select_diagram(&mut bundle, name)?;
    }
    let wave = match &args.wave {
        Some(path) => {
            let name = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
            serde_json::json!({ "name": name, "scope": args.scope, "data": base64(&read_bytes(path)?) }).to_string()
        }
        None => String::new(),
    };
    let page = fill(
        &template,
        &[
            (BUNDLE, script_json(&bundle.to_string())),
            (WAVE, script_json(&wave)),
            (WASM, base64(&wasm)),
            (GLUE, base64(&glue)),
        ],
    )?;
    match &args.out {
        Some(out) => std::fs::write(out, page).map_err(|e| format!("{}: {e}", out.display()))?,
        None => {
            use std::io::Write;
            std::io::stdout().write_all(page.as_bytes()).map_err(|e| format!("stdout: {e}"))?;
        }
    }
    Ok(0)
}

/// True when `a` and `b` name the same existing file, through links too.
fn same_file(a: &Path, b: &Path) -> bool {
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

/// The directory holding the built page template and engine.
fn dist_dir() -> Result<PathBuf, String> {
    let dir = match std::env::var_os("CIRCUS_VIEW_DIST") {
        Some(d) => PathBuf::from(d),
        None => Path::new(env!("CARGO_MANIFEST_DIR")).join("../../viewer/dist"),
    };
    if dir.join("template.html").is_file() && dir.join("circus_wasm_bg.wasm").is_file() {
        Ok(dir)
    } else {
        Err(format!(
            "circus view: the viewer is not built in {}; run scripts/build-view.sh, or set CIRCUS_VIEW_DIST to its output directory",
            dir.display()
        ))
    }
}

/// Keeps only the pages named `name`, with their bindings and findings. The
/// check ran on every diagram, so the kept findings equal those of a full run.
pub fn select_diagram(bundle: &mut serde_json::Value, name: &str) -> Result<(), String> {
    let pages = bundle["diagrams"]["pages"].as_array().cloned().unwrap_or_default();
    let key = |p: &serde_json::Value| format!("{}#{}", p["file"].as_str().unwrap_or(""), p["page"].as_str().unwrap_or(""));
    let keep: Vec<serde_json::Value> = pages.iter().filter(|p| p["page"] == name || key(p) == name).cloned().collect();
    if keep.is_empty() {
        let mut names: Vec<String> = pages.iter().map(key).collect();
        names.sort();
        names.dedup();
        return Err(format!("circus view: no diagram named {name}; diagrams: {}", names.join(", ")));
    }
    let keys: Vec<String> = keep.iter().map(key).collect();
    bundle["diagrams"]["pages"] = serde_json::Value::Array(keep);
    let check = &mut bundle["check"];
    if let Some(b) = check["bindings"].as_object_mut() {
        b.retain(|k, _| keys.contains(k));
    }
    for list in ["findings", "not_checked"] {
        if let Some(items) = check[list].as_array_mut() {
            items.retain(|f| f.get("page").is_none() || keys.contains(&key(f)));
        }
    }
    Ok(())
}

/// Replaces each placeholder, which must occur exactly once, in one pass, so a
/// value holding a placeholder's text is never replaced again.
pub fn fill(template: &str, values: &[(&str, String)]) -> Result<String, String> {
    let mut hits: Vec<(usize, usize)> = Vec::new();
    for (i, (marker, _)) in values.iter().enumerate() {
        let found: Vec<usize> = template.match_indices(marker).map(|(at, _)| at).collect();
        if found.len() != 1 {
            return Err(format!("circus view: the page template holds {marker} {} times, not once; rebuild it with scripts/build-view.sh", found.len()));
        }
        hits.push((found[0], i));
    }
    hits.sort();
    let mut out = String::with_capacity(template.len() + values.iter().map(|v| v.1.len()).sum::<usize>());
    let mut from = 0;
    for (at, i) in hits {
        out.push_str(&template[from..at]);
        out.push_str(&values[i].1);
        from = at + values[i].0.len();
    }
    out.push_str(&template[from..]);
    Ok(out)
}

/// JSON text safe inside a `<script>` element: `<` is written as `<`,
/// which is only legal in JSON inside strings, where every `<` of JSON is.
pub fn script_json(json: &str) -> String {
    json.replace('<', "\\u003c")
}

pub fn base64(bytes: &[u8]) -> String {
    const ABC: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut out = String::with_capacity(bytes.len().div_ceil(3) * 4);
    for chunk in bytes.chunks(3) {
        let b = [chunk[0], *chunk.get(1).unwrap_or(&0), *chunk.get(2).unwrap_or(&0)];
        let n = (b[0] as u32) << 16 | (b[1] as u32) << 8 | b[2] as u32;
        for k in 0..4 {
            if k <= chunk.len() {
                out.push(ABC[(n >> (18 - 6 * k) & 63) as usize] as char);
            } else {
                out.push('=');
            }
        }
    }
    out
}

fn read_text(path: &Path) -> Result<String, String> {
    std::fs::read_to_string(path).map_err(|e| format!("{}: {e}", path.display()))
}

fn read_bytes(path: &Path) -> Result<Vec<u8>, String> {
    std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))
}

/// The view bundle (`circus-view/1`): graph, diagrams, check result and manifest.
fn bundle(manifest: &Path) -> Result<serde_json::Value, String> {
    let project = Project::load(manifest)?;
    let pages = project.diagrams().map_err(|e| e.join("\n"))?;
    let ifaces = project.interfaces().map_err(|e| e.join("\n"))?;
    let graph = project.graph()?;
    let check = circus_core::check::check(&pages, &graph, &ifaces);
    let diagrams = circus_core::diagram::Diagrams { pages, ..Default::default() };
    let json = |v: Result<serde_json::Value, serde_json::Error>| v.map_err(|e| e.to_string());
    Ok(serde_json::json!({
        "schema": "circus-view/1",
        "graph": json(serde_json::to_value(&graph))?,
        "diagrams": json(serde_json::to_value(&diagrams))?,
        "check": json(serde_json::to_value(&check))?,
        "manifest": { "top": project.top() },
    }))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn fills_each_placeholder_once_and_literally() {
        let t = "a@@CIRCUS_WAVE@@b@@CIRCUS_BUNDLE@@c";
        let out = fill(t, &[(BUNDLE, "$1 @@CIRCUS_WAVE@@".into()), (WAVE, "w".into())]).unwrap();
        assert_eq!(out, "awb$1 @@CIRCUS_WAVE@@c");
        assert!(fill("@@CIRCUS_WAVE@@@@CIRCUS_WAVE@@", &[(WAVE, String::new())]).is_err());
        assert!(fill("none", &[(WAVE, String::new())]).is_err());
    }

    #[test]
    fn script_json_hides_closing_tags() {
        let j = serde_json::json!({ "text": "x</script><!--" }).to_string();
        let safe = script_json(&j);
        assert!(!safe.contains('<'));
        assert_eq!(serde_json::from_str::<serde_json::Value>(&safe).unwrap()["text"], "x</script><!--");
    }

    #[test]
    fn base64_matches_rfc4648_vectors() {
        for (i, o) in [("", ""), ("f", "Zg=="), ("fo", "Zm8="), ("foo", "Zm9v"), ("foob", "Zm9vYg=="), ("fooba", "Zm9vYmE="), ("foobar", "Zm9vYmFy")] {
            assert_eq!(base64(i.as_bytes()), o);
        }
        assert_eq!(base64(&[0xff, 0xfe, 0x00]), "//4A");
    }

    #[test]
    fn select_diagram_keeps_one_page_and_its_findings() {
        let mut b = serde_json::json!({
            "diagrams": { "pages": [ { "file": "d/soc.drawio", "page": "soc" }, { "file": "d/core.drawio", "page": "fetch" } ] },
            "check": {
                "bindings": { "d/soc.drawio#soc": {}, "d/core.drawio#fetch": {} },
                "findings": [
                    { "file": "d/soc.drawio", "page": "soc", "rule": "crossing" },
                    { "file": "d/core.drawio", "page": "fetch", "rule": "unbound" }
                ],
                "not_checked": [ { "file": "d/soc.drawio", "page": "soc", "rule": "width" } ]
            }
        });
        select_diagram(&mut b, "fetch").unwrap();
        assert_eq!(b["diagrams"]["pages"].as_array().unwrap().len(), 1);
        assert_eq!(b["check"]["bindings"].as_object().unwrap().len(), 1);
        assert_eq!(b["check"]["findings"].as_array().unwrap().len(), 1);
        assert_eq!(b["check"]["not_checked"].as_array().unwrap().len(), 0);
        let e = select_diagram(&mut b, "decode").unwrap_err();
        assert!(e.contains("no diagram named decode") && e.contains("fetch"), "{e}");
    }

    #[test]
    fn select_diagram_by_file_and_page() {
        let bundle = serde_json::json!({
            "diagrams": { "pages": [ { "file": "a.drawio", "page": "main" }, { "file": "b.drawio", "page": "main" } ] },
            "check": {
                "bindings": { "a.drawio#main": {}, "b.drawio#main": {} },
                "findings": [ { "file": "a.drawio", "page": "main" }, { "file": "b.drawio", "page": "main" } ],
                "not_checked": []
            }
        });
        let mut one = bundle.clone();
        select_diagram(&mut one, "b.drawio#main").unwrap();
        assert_eq!(one["diagrams"]["pages"].as_array().unwrap().len(), 1);
        assert_eq!(one["check"]["findings"], serde_json::json!([{ "file": "b.drawio", "page": "main" }]));
        assert!(one["check"]["bindings"].get("a.drawio#main").is_none());
        let mut both = bundle.clone();
        select_diagram(&mut both, "main").unwrap();
        assert_eq!(both["check"]["findings"].as_array().unwrap().len(), 2);
        let err = select_diagram(&mut bundle.clone(), "c.drawio#main").unwrap_err();
        assert!(err.contains("a.drawio#main, b.drawio#main"), "{err}");
    }
}
