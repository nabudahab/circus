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

use std::path::{Path, PathBuf};

const USAGE: &str = "usage: circus view circus.toml [--wave FILE [--scope PATH]] [--diagram NAME] [--out FILE]";

/// The template's placeholders, each present exactly once.
const BUNDLE: &str = "@@CIRCUS_BUNDLE@@";
const WAVE: &str = "@@CIRCUS_WAVE@@";
const WASM: &str = "@@CIRCUS_WASM@@";
const GLUE: &str = "@@CIRCUS_GLUE@@";

#[derive(Debug, PartialEq)]
pub struct Args {
    pub manifest: PathBuf,
    pub wave: Option<PathBuf>,
    pub scope: Option<String>,
    pub diagram: Option<String>,
    pub out: Option<PathBuf>,
}

/// Runs the verb on the arguments after `view`.
pub fn run(args: Vec<String>) -> Result<i32, String> {
    let args = parse(&args)?;
    let dist = dist_dir()?;
    let template = read_text(&dist.join("template.html"))?;
    let wasm = read_bytes(&dist.join("circus_wasm_bg.wasm"))?;
    let glue = read_bytes(&dist.join("circus_wasm.js"))?;

    let project = adapter::load(&args.manifest)?;
    let mut bundle = project.bundle;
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

pub fn parse(args: &[String]) -> Result<Args, String> {
    let mut manifest = None;
    let (mut wave, mut scope, mut diagram, mut out) = (None, None, None, None);
    let mut it = args.iter();
    while let Some(a) = it.next() {
        let mut value = |flag: &str| it.next().cloned().ok_or_else(|| format!("circus view: {flag} needs a value\n{USAGE}"));
        let slot = match a.as_str() {
            "--wave" => &mut wave,
            "--scope" => &mut scope,
            "--diagram" => &mut diagram,
            "--out" => &mut out,
            "-h" | "--help" => return Err(USAGE.to_string()),
            f if f.starts_with('-') => {
                return Err(format!("circus view: unknown option {f}; options are --wave, --scope, --diagram and --out\n{USAGE}"))
            }
            _ => {
                if manifest.is_some() {
                    return Err(format!("circus view: unexpected argument {a}\n{USAGE}"));
                }
                manifest = Some(PathBuf::from(a));
                continue;
            }
        };
        if slot.is_some() {
            return Err(format!("circus view: {a} given twice"));
        }
        *slot = Some(value(a)?);
    }
    let manifest = manifest.ok_or_else(|| format!("circus view: no manifest given\n{USAGE}"))?;
    if scope.is_some() && wave.is_none() {
        return Err("circus view: --scope needs --wave: a scope belongs to a waveform".to_string());
    }
    Ok(Args { manifest, wave: wave.map(PathBuf::from), scope, diagram, out: out.map(PathBuf::from) })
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
    let mut names: Vec<String> = pages.iter().filter_map(|p| p["page"].as_str().map(String::from)).collect();
    let keep: Vec<serde_json::Value> = pages.into_iter().filter(|p| p["page"] == name).collect();
    if keep.is_empty() {
        names.sort();
        names.dedup();
        return Err(format!("circus view: no diagram named {name}; diagrams: {}", names.join(", ")));
    }
    let keys: Vec<String> = keep
        .iter()
        .map(|p| format!("{}#{}", p["file"].as_str().unwrap_or(""), p["page"].as_str().unwrap_or("")))
        .collect();
    bundle["diagrams"]["pages"] = serde_json::Value::Array(keep);
    let check = &mut bundle["check"];
    if let Some(b) = check["bindings"].as_object_mut() {
        b.retain(|k, _| keys.contains(k));
    }
    for list in ["findings", "not_checked"] {
        if let Some(items) = check[list].as_array_mut() {
            items.retain(|f| f.get("page").map_or(true, |p| p == name));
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

/// The one place `view` meets the elaborator, the diagram loader and the
/// checker. Assumed interfaces:
/// - `circus_elab::load_manifest(path) -> Result<Manifest, Error>`, with
///   `manifest.root`, `manifest.design.top` and `manifest.diagram_files()`
///   (paths relative to `root`);
/// - `circus_elab::elaborate(&Manifest) -> Result<ImplGraph, Error>`;
/// - `circus_core::diagram::load(file, text) -> Result<Vec<Page>, Vec<LoadError>>`;
/// - `circus_core::check::check(&ImplGraph, &Diagrams) -> T: Serialize`
///   (`circus-check/1`).
mod adapter {
    use circus_core::diagram::{self, Diagrams};
    use std::path::Path;

    pub struct Project {
        pub bundle: serde_json::Value,
    }

    pub fn load(manifest_path: &Path) -> Result<Project, String> {
        let manifest = circus_elab::load_manifest(manifest_path).map_err(|e| e.to_string())?;
        let graph = circus_elab::elaborate(&manifest).map_err(|e| e.to_string())?;

        let mut pages = Vec::new();
        let mut errors = Vec::new();
        for file in manifest.diagram_files().map_err(|e| e.to_string())? {
            let path = manifest.root.join(&file);
            let text = std::fs::read_to_string(&path).map_err(|e| format!("{}: {e}", path.display()))?;
            match diagram::load(&file, &text) {
                Ok(p) => pages.extend(p),
                Err(es) => errors.extend(es.iter().map(|e| e.to_string())),
            }
        }
        if !errors.is_empty() {
            return Err(errors.join("\n"));
        }
        let diagrams = Diagrams { pages, ..Diagrams::default() };
        let check = serde_json::to_value(circus_core::check::check(&graph, &diagrams)).map_err(|e| e.to_string())?;
        let bundle = serde_json::json!({
            "schema": "circus-view/1",
            "graph": serde_json::to_value(&graph).map_err(|e| e.to_string())?,
            "diagrams": serde_json::to_value(&diagrams).map_err(|e| e.to_string())?,
            "check": check,
            "manifest": { "top": manifest.design.top },
        });
        Ok(Project { bundle })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn s(v: &[&str]) -> Vec<String> {
        v.iter().map(|x| x.to_string()).collect()
    }

    #[test]
    fn parses_every_flag() {
        let a = parse(&s(&["c.toml", "--wave", "run.fst", "--scope", "TOP.tb.dut", "--diagram", "fetch", "--out", "v.html"])).unwrap();
        assert_eq!(a.manifest, PathBuf::from("c.toml"));
        assert_eq!(a.wave, Some(PathBuf::from("run.fst")));
        assert_eq!(a.scope.as_deref(), Some("TOP.tb.dut"));
        assert_eq!(a.diagram.as_deref(), Some("fetch"));
        assert_eq!(a.out, Some(PathBuf::from("v.html")));
    }

    #[test]
    fn rejects_scope_without_wave() {
        let e = parse(&s(&["c.toml", "--scope", "TOP.tb"])).unwrap_err();
        assert!(e.contains("--scope needs --wave"), "{e}");
    }

    #[test]
    fn rejects_unknown_flags_naming_the_legal_ones() {
        let e = parse(&s(&["c.toml", "--level", "system"])).unwrap_err();
        assert!(e.contains("unknown option --level") && e.contains("--diagram"), "{e}");
        assert!(parse(&s(&["--out", "v.html"])).unwrap_err().contains("no manifest"));
        assert!(parse(&s(&["c.toml", "--wave"])).unwrap_err().contains("needs a value"));
        assert!(parse(&s(&["c.toml", "--out", "a", "--out", "b"])).unwrap_err().contains("twice"));
    }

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
                "findings": [ { "page": "soc", "rule": "crossing" }, { "page": "fetch", "rule": "unbound" } ],
                "not_checked": [ { "page": "soc", "rule": "width" } ]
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
}
