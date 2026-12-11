//! `circus draft|scaffold|check|view`. Each verb lives in its own module.

mod check;
mod draft;
mod elab_adapter;
mod scaffold;
mod view;

use clap::{Parser, Subcommand};
use std::io::Write;
use std::path::Path;

#[derive(Parser)]
#[command(name = "circus", about = "Compare block diagrams with RTL and trace simulation values on them")]
struct Cli {
    #[command(subcommand)]
    verb: Verb,
}

#[derive(Subcommand)]
enum Verb {
    /// Start a diagram from the RTL: write a new one-page .drawio file.
    Draft(draft::Args),
    /// Start RTL from a system diagram: write new SystemVerilog files and a testbench.
    Scaffold(scaffold::Args),
    /// Compare diagrams with the RTL and report findings.
    Check(check::Args),
    /// Write a static page that plays a run on the diagrams.
    View(view::Args),
}

/// Writes `text` to a file that must not exist yet.
pub(crate) fn write_new(path: &Path, text: &str) -> Result<(), String> {
    let mut f = std::fs::OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(path)
        .map_err(|e| format!("{}: {e}", path.display()))?;
    f.write_all(text.as_bytes()).map_err(|e| format!("{}: {e}", path.display()))
}

fn main() {
    let cli = Cli::parse();
    let result = match cli.verb {
        Verb::Draft(a) => draft::run(a),
        Verb::Scaffold(a) => scaffold::run(a),
        Verb::Check(a) => check::run(a),
        Verb::View(a) => view::run(a),
    };
    match result {
        Ok(code) => std::process::exit(code),
        Err(e) => {
            eprintln!("circus: {e}");
            std::process::exit(2);
        }
    }
}
