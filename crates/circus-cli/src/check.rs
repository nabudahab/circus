//! `circus check circus.toml [--diagram NAME] [--format text|json] [--out FILE]`:
//! compare the diagrams with the RTL. Exit status 1 when there is a finding,
//! 0 when there is none, 2 on input errors. `--out` never overwrites an
//! input of the project.

use crate::elab_adapter::{select, Project};
use std::path::PathBuf;

#[derive(clap::Args)]
pub struct Args {
    /// The manifest, circus.toml.
    pub manifest: PathBuf,
    /// Report only this page: its page name, or FILE#PAGE with FILE relative to the manifest
    /// (diagrams/core.drawio#datapath). Coverage still counts every page.
    #[arg(long)]
    pub diagram: Option<String>,
    /// text, one finding per line; or json, the circus-check/2 document.
    #[arg(long, default_value = "text", value_parser = ["text", "json"])]
    pub format: String,
    /// Write the report here instead of standard output.
    #[arg(long)]
    pub out: Option<PathBuf>,
}

pub fn run(args: Args) -> Result<i32, String> {
    let project = Project::load(&args.manifest)?;
    if let Some(out) = &args.out {
        project.guard_output("check", out, None, &[])?;
    }
    let pages = project.intent_diagrams()?;
    let ifaces = project.interfaces().map_err(|e| e.join("\n"))?;
    let graph = project.graph()?;
    if let Some(out) = &args.out {
        // The elaboration names every file it read, `include`d ones too.
        project.guard_output("check", out, Some(&graph), &[])?;
    }
    let mut report = circus_core::check::check(&pages, &graph, &ifaces);
    if let Some(name) = &args.diagram {
        let keys: Vec<String> = select(&pages, Some(name))?.iter().map(|p| p.key()).collect();
        report.retain_pages(&keys);
    }
    let text = match args.format.as_str() {
        "json" => serde_json::to_string_pretty(&report).map_err(|e| e.to_string())? + "\n",
        _ => report.to_text(),
    };
    match &args.out {
        Some(out) => std::fs::write(out, text).map_err(|e| format!("{}: {e}", out.display()))?,
        None => print!("{text}"),
    }
    Ok(if report.findings.is_empty() { 0 } else { 1 })
}
