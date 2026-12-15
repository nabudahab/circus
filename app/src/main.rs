//! Circus desktop: the editor window and the commands it calls.
//!
//! The window draws a system page as boxes and wires (`ui/`). Everything the
//! drawing means is decided here, by the engine: a diagram is read and
//! written as a draw.io text page through `circus_core::diagram::sketch`, an
//! interface type through `circus_core::bind::sv_iface`, so the file on disk
//! is always what `circus check`, `scaffold` and `run` read. Those three run
//! as the `circus` command, unchanged.
#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

use circus_core::bind::iface::InterfaceType;
use circus_core::bind::sv_iface;
use circus_core::diagram::sketch::{self, Sketch};
use circus_elab::manifest::{load_manifest, Manifest};
use serde::{Deserialize, Serialize};
use std::path::{Component, Path, PathBuf};
use std::process::Command;
use std::sync::Mutex;
use tauri::http::Response;
use tauri::{AppHandle, Manager, State, WebviewUrl, WebviewWindowBuilder};
use tauri_plugin_dialog::DialogExt;

type R<T> = Result<T, String>;

/// The open project, the last view page `open_view` showed, and the project
/// named on the command line (`circus-app examples/pipe`).
#[derive(Default)]
struct Session {
    manifest: Mutex<Option<PathBuf>>,
    view: Mutex<Option<PathBuf>>,
    start: Option<String>,
}

#[derive(Serialize)]
struct Project {
    /// The project directory, absolute.
    root: String,
    top: String,
    diagrams: Vec<DiagramFile>,
    interfaces: Vec<IfaceEntry>,
    /// Problems reading the manifest's globs; the project still opens.
    problems: Vec<String>,
}

#[derive(Serialize)]
struct DiagramFile {
    /// Relative to the project directory.
    file: String,
    pages: Vec<String>,
}

/// One `interface ... endinterface` in a design source file.
#[derive(Serialize)]
struct IfaceEntry {
    file: String,
    name: String,
    /// Byte range of the interface in the file.
    start: usize,
    end: usize,
    /// The interface's text, so a save can tell whether the file changed.
    text: String,
    /// The editable model, or why the interface is text only.
    model: Option<IfaceModel>,
    error: Option<String>,
}

#[derive(Serialize, Deserialize, Clone)]
struct IfaceModel {
    iface: InterfaceType,
    modports: [String; 2],
}

#[derive(Serialize)]
struct CmdOut {
    code: i32,
    stdout: String,
    stderr: String,
}

fn manifest(session: &Session) -> R<Manifest> {
    let path = session.manifest.lock().unwrap().clone().ok_or("no project is open")?;
    load_manifest(&path).map_err(|e| e.to_string())
}

/// `rel` under the project directory; rejects absolute paths and `..`.
fn inside(root: &Path, rel: &str) -> R<PathBuf> {
    let p = Path::new(rel);
    if p.components().any(|c| !matches!(c, Component::Normal(_) | Component::CurDir)) {
        return Err(format!("{rel}: give a path inside the project"));
    }
    Ok(root.join(p))
}

fn read(path: &Path) -> R<String> {
    std::fs::read_to_string(path).map_err(|e| format!("{}: {e}", path.display()))
}

fn write_new(path: &Path, text: &str) -> R<()> {
    use std::io::Write;
    if let Some(dir) = path.parent() {
        std::fs::create_dir_all(dir).map_err(|e| format!("{}: {e}", dir.display()))?;
    }
    let mut f = std::fs::OpenOptions::new().write(true).create_new(true).open(path).map_err(|e| format!("{}: {e}", path.display()))?;
    f.write_all(text.as_bytes()).map_err(|e| format!("{}: {e}", path.display()))
}

/// Page names of a draw.io file, in file order.
fn page_names(xml: &str) -> Vec<String> {
    let mut out = Vec::new();
    let mut rest = xml;
    while let Some(i) = rest.find("<diagram") {
        rest = &rest[i + 8..];
        let tag = &rest[..rest.find('>').unwrap_or(rest.len())];
        if let Some(j) = tag.find("name=\"") {
            let v = &tag[j + 6..];
            let v = &v[..v.find('"').unwrap_or(v.len())];
            out.push(v.replace("&quot;", "\"").replace("&lt;", "<").replace("&gt;", ">").replace("&amp;", "&"));
        }
    }
    out
}

fn describe(m: &Manifest) -> Project {
    let root = std::fs::canonicalize(&m.root).unwrap_or_else(|_| m.root.clone());
    let mut problems = Vec::new();
    let mut diagrams = Vec::new();
    match m.diagram_files() {
        Ok(files) => {
            for file in files {
                let pages = read(&m.root.join(&file)).map(|x| page_names(&x)).unwrap_or_default();
                diagrams.push(DiagramFile { file, pages });
            }
        }
        Err(e) => problems.push(e.to_string()),
    }
    let mut interfaces = Vec::new();
    match m.source_files() {
        Ok(files) => {
            for file in files {
                let Ok(text) = read(&m.root.join(&file)) else { continue };
                for r in sv_iface::read(&text) {
                    interfaces.push(match r {
                        Ok(i) => IfaceEntry {
                            file: file.clone(),
                            name: i.iface.name.clone(),
                            start: i.span.start,
                            end: i.span.end,
                            text: text[i.span.clone()].to_string(),
                            model: Some(IfaceModel { iface: i.iface, modports: i.modports }),
                            error: None,
                        },
                        Err(e) => IfaceEntry {
                            file: file.clone(),
                            name: e.name.clone(),
                            start: e.span.start,
                            end: e.span.end,
                            text: text[e.span.clone()].to_string(),
                            model: None,
                            error: Some(e.message),
                        },
                    });
                }
            }
        }
        // A new project has no sources until scaffold writes them.
        Err(e) => problems.push(e.to_string()),
    }
    Project { root: root.display().to_string(), top: m.design.top.clone(), diagrams, interfaces, problems }
}

#[tauri::command]
async fn pick_folder(app: AppHandle) -> Option<String> {
    app.dialog().file().blocking_pick_folder().and_then(|p| p.into_path().ok()).map(|p| p.display().to_string())
}

/// Opens `dir/circus.toml` (or the manifest itself).
#[tauri::command]
fn open_project(dir: String, session: State<Session>) -> R<Project> {
    let p = PathBuf::from(&dir);
    let path = if p.is_dir() { p.join("circus.toml") } else { p };
    let m = load_manifest(&path).map_err(|e| e.to_string())?;
    *session.manifest.lock().unwrap() = Some(path);
    Ok(describe(&m))
}

/// The project named on the command line, opened once at start.
#[tauri::command]
fn start_project(session: State<Session>) -> R<Option<Project>> {
    match session.start.clone() {
        Some(dir) if session.manifest.lock().unwrap().is_none() => open_project(dir, session).map(Some),
        _ => Ok(None),
    }
}

#[tauri::command]
fn refresh(session: State<Session>) -> R<Project> {
    Ok(describe(&manifest(&session)?))
}

/// Starts a project in an empty directory: a manifest and an empty page.
#[tauri::command]
fn new_project(dir: String, top: String, session: State<Session>) -> R<Project> {
    if !top.chars().all(|c| c.is_ascii_alphanumeric() || c == '_') || !top.starts_with(|c: char| c.is_ascii_alphabetic()) {
        return Err(format!("{top}: a module name starts with a letter and uses letters, digits and _"));
    }
    let root = PathBuf::from(&dir);
    let manifest = root.join("circus.toml");
    let text = format!("[design]\nsources = [\"rtl/*.sv\"]\ntop = \"{top}\"\n\n[diagrams]\npaths = [\"diagrams/*.drawio\"]\n\n[run]\nsources = [\"tb/*.sv\"]\n");
    write_new(&manifest, &text)?;
    let page = Sketch { page: top.clone(), blocks: vec![], wires: vec![], notes: vec![] };
    write_new(&root.join("diagrams").join(format!("{top}.drawio")), &sketch::write(&page))?;
    std::fs::create_dir_all(root.join("rtl")).map_err(|e| e.to_string())?;
    open_project(dir, session)
}

#[tauri::command]
fn load_sketch(file: String, page: String, session: State<Session>) -> R<Sketch> {
    let m = manifest(&session)?;
    let xml = read(&inside(&m.root, &file)?)?;
    sketch::read(&xml, &page).map_err(|e| e.iter().map(|e| e.to_string()).collect::<Vec<_>>().join("\n"))
}

/// Writes a one-page diagram file. A file holding other pages, or a page
/// drawn with shape data, stays as it is: those are edited in draw.io.
#[tauri::command]
fn save_sketch(file: String, sketch: Sketch, session: State<Session>) -> R<()> {
    let m = manifest(&session)?;
    let path = inside(&m.root, &file)?;
    if path.exists() {
        let xml = read(&path)?;
        let pages = page_names(&xml);
        if pages.iter().any(|p| *p != sketch.page) {
            return Err(format!("{file} holds other pages ({}); the editor saves files with one page", pages.join(", ")));
        }
        if !pages.is_empty() {
            sketch::read(&xml, &sketch.page).map_err(|e| format!("{file}: {}; edit it in draw.io", e[0].message))?;
        }
    }
    std::fs::write(&path, sketch::write(&sketch)).map_err(|e| format!("{}: {e}", path.display()))
}

/// Loader and grammar errors for a drawing, without saving it.
#[tauri::command]
fn validate_sketch(sketch: Sketch) -> Vec<String> {
    sketch::validate(&sketch)
}

/// The model of the first interface in `text`, for the SystemVerilog pane.
#[tauri::command]
fn parse_interface(text: String) -> R<IfaceModel> {
    match sv_iface::read(&text).into_iter().next() {
        Some(Ok(i)) => Ok(IfaceModel { iface: i.iface, modports: i.modports }),
        Some(Err(e)) => Err(e.message),
        None => Err("no interface ... endinterface found".into()),
    }
}

#[tauri::command]
fn render_interface(model: IfaceModel) -> String {
    sv_iface::write(&model.iface, &model.modports)
}

/// Writes an interface. With `file`, replaces the interface's text in that
/// file, provided it still reads `expect`; without, creates rtl/NAME.sv.
#[tauri::command]
fn save_interface(
    file: Option<String>,
    start: usize,
    end: usize,
    expect: String,
    model: IfaceModel,
    session: State<Session>,
) -> R<Project> {
    let m = manifest(&session)?;
    let body = sv_iface::write(&model.iface, &model.modports);
    match file {
        Some(file) => {
            let path = inside(&m.root, &file)?;
            let text = read(&path)?;
            if text.get(start..end) != Some(expect.as_str()) {
                return Err(format!("{file} changed on disk since it was read; reopen the project"));
            }
            let mut out = String::with_capacity(text.len() + body.len());
            out.push_str(&text[..start]);
            out.push_str(body.trim_end_matches('\n'));
            out.push_str(&text[end..]);
            std::fs::write(&path, out).map_err(|e| format!("{}: {e}", path.display()))?;
        }
        None => {
            let name = &model.iface.name;
            let header = format!("`timescale 1ns/1ps\n// {name}: interface type, drawn and edited in Circus.\n");
            write_new(&inside(&m.root, &format!("rtl/{name}.sv"))?, &(header + &body))?;
        }
    }
    Ok(describe(&m))
}

/// The `circus` command: CIRCUS_BIN, else beside this program, else on PATH.
fn circus_bin() -> PathBuf {
    if let Some(p) = std::env::var_os("CIRCUS_BIN") {
        return p.into();
    }
    let name = if cfg!(windows) { "circus.exe" } else { "circus" };
    if let Some(dir) = std::env::current_exe().ok().and_then(|e| e.parent().map(Path::to_path_buf)) {
        if dir.join(name).is_file() {
            return dir.join(name);
        }
    }
    name.into()
}

/// Runs `circus VERB circus.toml ARGS...` in the project directory.
#[tauri::command]
async fn circus(verb: String, args: Vec<String>, session: State<'_, Session>) -> R<CmdOut> {
    if !["scaffold", "check", "run"].contains(&verb.as_str()) {
        return Err(format!("{verb}: the app runs scaffold, check and run"));
    }
    let path = session.manifest.lock().unwrap().clone().ok_or("no project is open")?;
    let root = path.parent().map(Path::to_path_buf).unwrap_or_default();
    let bin = circus_bin();
    let out = tauri::async_runtime::spawn_blocking(move || {
        Command::new(&bin)
            .arg(&verb)
            .arg("circus.toml")
            .args(&args)
            .current_dir(&root)
            .output()
            .map_err(|e| format!("{}: {e}", bin.display()))
    })
    .await
    .map_err(|e| e.to_string())??;
    Ok(CmdOut {
        code: out.status.code().unwrap_or(-1),
        stdout: String::from_utf8_lossy(&out.stdout).into_owned(),
        stderr: String::from_utf8_lossy(&out.stderr).into_owned(),
    })
}

/// Shows a view page (`circus run` writes build/run/view.html) in its own window.
#[tauri::command]
async fn open_view(file: String, app: AppHandle, session: State<'_, Session>) -> R<()> {
    let m = manifest(&session)?;
    let path = inside(&m.root, &file)?;
    if !path.is_file() {
        return Err(format!("{file} does not exist; run the design first"));
    }
    *session.view.lock().unwrap() = Some(path);
    if let Some(w) = app.get_webview_window("view") {
        w.eval("location.reload()").map_err(|e| e.to_string())?;
        return w.set_focus().map_err(|e| e.to_string());
    }
    let url = if cfg!(any(windows, target_os = "android")) {
        "http://circusview.localhost/view.html"
    } else {
        "circusview://localhost/view.html"
    };
    WebviewWindowBuilder::new(&app, "view", WebviewUrl::CustomProtocol(url.parse().unwrap()))
        .title(format!("Circus — {}", m.design.top))
        .inner_size(1440.0, 900.0)
        .build()
        .map_err(|e| e.to_string())?;
    Ok(())
}

fn main() {
    tauri::Builder::default()
        .plugin(tauri_plugin_dialog::init())
        .manage(Session { start: std::env::args().nth(1), ..Session::default() })
        // The view page is one self-contained file; serve the last one shown.
        .register_uri_scheme_protocol("circusview", |ctx, _req| {
            let session = ctx.app_handle().state::<Session>();
            let path = session.view.lock().unwrap().clone();
            match path.map(std::fs::read) {
                Some(Ok(bytes)) => Response::builder().header("Content-Type", "text/html; charset=utf-8").body(bytes).unwrap(),
                _ => Response::builder().status(404).body(b"no view page".to_vec()).unwrap(),
            }
        })
        .invoke_handler(tauri::generate_handler![
            pick_folder,
            open_project,
            start_project,
            refresh,
            new_project,
            load_sketch,
            save_sketch,
            validate_sketch,
            parse_interface,
            render_interface,
            save_interface,
            circus,
            open_view
        ])
        .run(tauri::generate_context!())
        .expect("the Circus window could not start");
}
