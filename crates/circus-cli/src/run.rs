//! `circus run circus.toml [--bench NAME] [--scope PATH] [--out DIR] [--open]`:
//! build the testbench with Verilator, run it, and write the view of that run.
//!
//! The simulator runs in the manifest's directory, so a path in the testbench
//! (`$readmemh`, `$dumpfile`) is relative to the manifest like every other
//! path. The waveform is the newest one written while the testbench ran.

use crate::elab_adapter::Project;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::SystemTime;

/// The Verilator executable. It must be on `PATH`.
const VERILATOR: &str = "verilator";

#[derive(clap::Args)]
pub struct Args {
    /// The manifest, circus.toml.
    pub manifest: PathBuf,
    /// The testbench module; default: [run] bench, else tb_<top>.
    #[arg(long)]
    pub bench: Option<String>,
    /// The waveform scope of the design top, when it cannot be derived.
    #[arg(long)]
    pub scope: Option<String>,
    /// The directory for the simulator and the page; default: build/run beside the manifest.
    #[arg(long)]
    pub out: Option<PathBuf>,
    /// Open the page in the browser.
    #[arg(long)]
    pub open: bool,
}

pub fn run(args: Args) -> Result<i32, String> {
    let project = Project::load(&args.manifest)?;
    let m = &project.manifest;
    let bench = args.bench.or_else(|| m.run.bench.clone()).unwrap_or_else(|| format!("tb_{}", m.design.top));
    let out = args.out.unwrap_or_else(|| project.root.join("build/run"));
    let page = out.join("view.html");
    let sources = m.run_files().map_err(|e| e.to_string())?;
    std::fs::create_dir_all(&out).map_err(|e| format!("{}: {e}", out.display()))?;
    let out = out.canonicalize().map_err(|e| format!("{}: {e}", out.display()))?;
    let started = SystemTime::now();

    eprintln!("building {bench} with Verilator");
    let mut build = Command::new(VERILATOR);
    // Only the C++ build runs in parallel: `-j` also threads Verilator itself,
    // and 5.020 can abort there after a good build ("locked Thread Pool").
    build
        .current_dir(&project.root)
        .args(["--binary", "--timing", "--trace", "--trace-structs", "--timescale", "1ns/1ps", "-Wno-fatal", "--build-jobs", "0"])
        .args(["--top-module", &bench, "-o", "sim", "-Mdir"])
        .arg(out.join("obj"));
    for d in &m.design.include_dirs {
        build.arg(format!("-I{d}"));
    }
    for (name, value) in &m.design.defines {
        build.arg(format!("-D{name}={value}"));
    }
    build.args(&sources);
    let built = build.output().map_err(|e| match e.kind() {
        std::io::ErrorKind::NotFound => {
            format!("cannot run `{VERILATOR}`: not found on PATH. Install Verilator 5 (https://verilator.org) and retry")
        }
        _ => format!("cannot run `{VERILATOR}`: {e}"),
    })?;
    let log = String::from_utf8_lossy(&built.stderr);
    if !built.status.success() {
        return Err(format!("Verilator could not build testbench {bench}:\n{}", log.trim_end()));
    }
    // Lint warnings do not stop the run, but they are often the bug.
    eprint!("{log}");
    if !m.design.parameters.is_empty() {
        eprintln!("note: [design] parameters apply to the diagrams' check and trace; the testbench sets its own on {}", m.design.top);
    }

    eprintln!("running {bench}");
    let status = Command::new(out.join("obj/sim")).current_dir(&project.root).status().map_err(|e| format!("cannot run {bench}: {e}"))?;
    let mut waves = Vec::new();
    find_waves(&project.root, started, 0, &mut waves);
    if !out.starts_with(project.root.canonicalize().unwrap_or_default()) {
        find_waves(&out, started, 0, &mut waves);
    }
    waves.sort();
    let Some((_, wave)) = waves.pop() else {
        return Err(format!(
            "{bench} wrote no waveform under {}; add `initial begin $dumpfile(\"{bench}.vcd\"); $dumpvars(0, {bench}); end` to it",
            project.root.display()
        ));
    };
    if !waves.is_empty() {
        eprintln!("note: {bench} wrote {} waveforms; showing the newest, {}", waves.len() + 1, wave.display());
    }
    crate::view::run(crate::view::Args {
        manifest: args.manifest,
        wave: Some(wave.clone()),
        scope: args.scope,
        diagram: None,
        out: Some(page.clone()),
    })?;
    println!("waveform: {}\nview: {}", wave.display(), page.display());
    if args.open {
        open(&page)?;
    }
    if !status.success() {
        eprintln!("circus: {bench} ended with {status}");
        return Ok(1);
    }
    Ok(0)
}

/// Waveforms written since `since`, a few directories deep, with their times.
fn find_waves(dir: &Path, since: SystemTime, depth: usize, out: &mut Vec<(SystemTime, PathBuf)>) {
    for e in std::fs::read_dir(dir).into_iter().flatten().flatten() {
        let (path, Ok(meta)) = (e.path(), e.metadata()) else { continue };
        let name = e.file_name().to_string_lossy().into_owned();
        if meta.is_dir() {
            if depth < 4 && !name.starts_with('.') && name != "obj" {
                find_waves(&path, since, depth + 1, out);
            }
        } else if [".vcd", ".fst", ".ghw"].iter().any(|x| name.ends_with(x)) {
            match meta.modified() {
                Ok(t) if t >= since => out.push((t, path)),
                _ => {}
            }
        }
    }
}

fn open(page: &Path) -> Result<(), String> {
    let opener = if cfg!(target_os = "macos") { "open" } else { "xdg-open" };
    Command::new(opener)
        .arg(page)
        .spawn()
        .map(|_| ())
        .map_err(|e| format!("cannot open {} with {opener}: {e}; open it in a browser", page.display()))
}
